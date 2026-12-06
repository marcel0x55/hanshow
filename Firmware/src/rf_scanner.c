#include "tl_common.h"
#include "rf_scanner.h"
#include "ble.h"
#include "stack/ble/ble.h"
#include "app_config.h"

typedef struct {
    uint8_t mac[6];
    uint8_t brand;
    uint8_t used;
} rf_mac_slot_t;

typedef struct {
    uint8_t  mac[6];
    uint8_t  type;
    int8_t   rssi;
    uint8_t  separated;      // 1 = packet explicitly indicates separated from owner
    uint8_t  stalking;       // 1 = persistently near me regardless of owner bit
    uint16_t seen_windows;
    uint16_t last_win_id;
    uint32_t first_seen_sec;
    uint32_t last_seen_sec;
    uint8_t  used;
} rf_tracker_slot_t;

RAM rf_scan_stats_t rf_stats = {
    .scanning_active = 0,
    .unique_devices = 0,
    .last_unique_devices = 0,
    .packet_count = 0,
    .avg_rssi = -100,
    .peak_rssi = -100,
    .overcrowded = 0,
    .crowd_limit = RF_DEFAULT_CROWD_LIMIT,
    .tracker_count = 0,
    .tracker_types = TRACKER_NONE,
    .tracker_best_rssi = -100,
    .tracker_stalking = 0,
    .persist_monitored = 0,
    .brand_apple = 0,
    .brand_samsung = 0,
    .brand_google = 0,
    .brand_other = 0,
    .last_tracker_seen_sec = 0,
};

static rf_mac_slot_t mac_cache[RF_MAX_TRACKED_MACS];
static RAM uint8_t known_macs[RF_KNOWN_HISTORY_SIZE][6];
static RAM uint8_t known_mac_head = 0;
static RAM uint8_t known_mac_count = 0;
static RAM rf_tracker_slot_t tracker_cache[RF_MAX_PERSIST_TRACKERS];
static int32_t rssi_accum = 0;
static RAM uint32_t scan_window_start_ms = 0;
static RAM uint32_t last_scan_start_sec = 0;
static RAM uint32_t last_scan_now_sec = 0;
static RAM uint32_t last_new_dev_flash_sec = 0;
static RAM uint16_t scan_win_seq = 0;
static RAM uint8_t has_flashed_new_dev = 0;
static RAM uint8_t new_device_pending = 0;
static RAM uint8_t window_done_pending = 0;

static uint8_t classify_ad_payload(const uint8_t *data, uint8_t len,
                                   uint8_t *out_brand,
                                   uint8_t *out_tracker_type,
                                   uint8_t *out_separated)
{
    uint8_t brand = DEV_BRAND_OTHER;
    uint8_t ttype = TRACKER_NONE;
    uint8_t separated = 0;
    uint8_t pos = 0;

    while (pos + 1 < len) {
        uint8_t ad_len = data[pos];
        if (ad_len == 0 || (uint16_t)pos + 1 + ad_len > len) {
            break;
        }
        uint8_t ad_type = data[pos + 1];
        const uint8_t *ad_val = &data[pos + 2];
        uint8_t val_len = ad_len - 1;

        // 0xFF: Manufacturer Specific Data
        if (ad_type == 0xFF && val_len >= 2) {
            uint16_t mfg_id = (uint16_t)ad_val[0] | ((uint16_t)ad_val[1] << 8);
            if (mfg_id == 0x004C) {
                brand = DEV_BRAND_APPLE;
                // Apple Find My / Offline Finding (type 0x12)
                if (val_len >= 5 && ad_val[2] == 0x12) {
                    uint8_t fm_len = ad_val[3];
                    if (fm_len >= 0x18 && val_len >= 7) {
                        // Long Offline Finding frame:
                        // ad_val[4] bits [5:4]: 0x00 = iPhone/iPad/Mac, 0x10 = AirTag, 0x20 = 3rd-party FindMy tag, 0x30 = AirPods
                        // ad_val[4] bit 2 (0x04): maintained / recently seen by owner
                        uint8_t status = ad_val[4];
                        uint8_t dev_kind = status & 0x30;
                        uint8_t maintained = status & 0x04;
                        if (dev_kind == 0x10 || dev_kind == 0x20) {
                            ttype |= TRACKER_APPLE_FINDMY;
                            if (!maintained) {
                                separated = 1;
                            }
                        }
                    } else if (fm_len == 0x02 && val_len >= 6) {
                        // Short Find My Near-Owner frame (owner nearby): monitor only for persistent following
                        ttype |= TRACKER_APPLE_FINDMY;
                    }
                }
            } else if (mfg_id == 0x0075) {
                if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_SAMSUNG;
            } else if (mfg_id == 0x00E0) {
                if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_GOOGLE;
            }
        }
        // 0x16: 16-bit Service Data
        else if (ad_type == 0x16 && val_len >= 3) {
            uint16_t uuid16 = (uint16_t)ad_val[0] | ((uint16_t)ad_val[1] << 8);
            if (uuid16 == 0xFCB2 && val_len >= 4) {
                // IETF DULT: bit 0 of state/last byte = 1 when near owner, 0 when separated
                uint8_t near_owner = (val_len >= 15) ? (ad_val[14] & 0x01) : (ad_val[val_len - 1] & 0x01);
                if (ad_val[2] == 0x01) {
                    brand = DEV_BRAND_APPLE;
                    ttype |= TRACKER_APPLE_FINDMY;
                } else if (ad_val[2] == 0x02) {
                    brand = DEV_BRAND_GOOGLE;
                    ttype |= TRACKER_GOOGLE_FMD;
                } else {
                    ttype |= TRACKER_DULT;
                }
                if (!near_owner) {
                    separated = 1;
                }
            } else if (uuid16 == 0xFEAA && val_len >= 4) {
                // Google FMDN: 0x40 = near owner (monitor only), 0x41 = separated/unwanted tracking
                brand = DEV_BRAND_GOOGLE;
                if (ad_val[2] == 0x41) {
                    ttype |= TRACKER_GOOGLE_FMD;
                    separated = 1;
                } else if (ad_val[2] == 0x40) {
                    ttype |= TRACKER_GOOGLE_FMD;
                }
            } else if (uuid16 == 0xFD5A) {
                // Samsung SmartThings Find / SmartTag: state in bits [7:5]
                // 1 = premature lost (<15m), 2 = lost (>=15m), 3 = overmature lost (>=24h), 4..6 = owner connected
                // Require State 2 or 3 for immediate separated flag; track State 1 & 4..6 via persistence monitor
                brand = DEV_BRAND_SAMSUNG;
                ttype |= TRACKER_SAMSUNG;
                uint8_t tag_state = (ad_val[2] >> 5) & 0x07;
                if (tag_state == 2 || tag_state == 3) {
                    separated = 1;
                }
            } else if (uuid16 == 0xFEED || uuid16 == 0xFEEC) {
                // Tile does not broadcast a hardware near-owner/separated flag: monitor via persistence
                ttype |= TRACKER_TILE;
            } else if (uuid16 == 0xFE9F || uuid16 == 0xFE2C || uuid16 == 0xFD2D) {
                if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_GOOGLE;
            } else if (uuid16 == 0xFE59 || uuid16 == 0xFD69) {
                if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_SAMSUNG;
            }
        }
        // 0x02 / 0x03: 16-bit Service UUID Lists
        else if ((ad_type == 0x02 || ad_type == 0x03) && val_len >= 2) {
            for (uint8_t i = 0; i + 1 < val_len; i += 2) {
                uint16_t uuid16 = (uint16_t)ad_val[i] | ((uint16_t)ad_val[i + 1] << 8);
                if (uuid16 == 0xFEED || uuid16 == 0xFEEC) {
                    ttype |= TRACKER_TILE;
                } else if (uuid16 == 0xFD5A) {
                    if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_SAMSUNG;
                    ttype |= TRACKER_SAMSUNG;
                } else if (uuid16 == 0xFE9F || uuid16 == 0xFE2C || uuid16 == 0xFEAA) {
                    if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_GOOGLE;
                } else if (uuid16 == 0xFE59 || uuid16 == 0xFD69) {
                    if (brand == DEV_BRAND_OTHER) brand = DEV_BRAND_SAMSUNG;
                }
            }
        }

        pos += (uint8_t)(ad_len + 1);
    }

    *out_brand = brand;
    *out_tracker_type = ttype;
    *out_separated = separated;
    return ttype;
}

static uint8_t check_and_record_known_mac(const uint8_t *mac)
{
    for (uint8_t i = 0; i < known_mac_count; i++) {
        if (memcmp(known_macs[i], mac, 6) == 0) {
            return 0; // Already known
        }
    }
    memcpy(known_macs[known_mac_head], mac, 6);
    known_mac_head = (uint8_t)((known_mac_head + 1) % RF_KNOWN_HISTORY_SIZE);
    if (known_mac_count < RF_KNOWN_HISTORY_SIZE) {
        known_mac_count++;
    }
    return 1; // Newly discovered device
}

static void record_tracker(const uint8_t *mac, uint8_t type, uint8_t separated, int8_t rssi, uint32_t now_sec)
{
    int8_t empty_idx = -1;
    int8_t evict_idx = 0;
    uint32_t oldest_time = 0xFFFFFFFF;

    for (uint8_t i = 0; i < RF_MAX_PERSIST_TRACKERS; i++) {
        if (tracker_cache[i].used) {
            if (memcmp(tracker_cache[i].mac, mac, 6) == 0) {
                tracker_cache[i].type |= type;
                if (separated) {
                    tracker_cache[i].separated = 1;
                }
                tracker_cache[i].rssi = rssi;
                tracker_cache[i].last_seen_sec = now_sec;
                if (tracker_cache[i].last_win_id != scan_win_seq) {
                    tracker_cache[i].last_win_id = scan_win_seq;
                    if (tracker_cache[i].seen_windows < 0xFFFF) {
                        tracker_cache[i].seen_windows++;
                    }
                }
                if (!tracker_cache[i].stalking &&
                    tracker_cache[i].seen_windows >= RF_PERSIST_MIN_WINDOWS &&
                    now_sec >= tracker_cache[i].first_seen_sec &&
                    (now_sec - tracker_cache[i].first_seen_sec) >= RF_PERSIST_THRESHOLD_SEC &&
                    rssi >= -88) {
                    tracker_cache[i].stalking = 1;
                }
                return;
            }
            // Prefer evicting non-alerting / non-stalking oldest entry first
            uint32_t score = tracker_cache[i].last_seen_sec;
            if (!tracker_cache[i].separated && !tracker_cache[i].stalking) {
                score = (score > 120) ? (score - 120) : 0;
            }
            if (score < oldest_time) {
                oldest_time = score;
                evict_idx = (int8_t)i;
            }
        } else if (empty_idx < 0) {
            empty_idx = (int8_t)i;
        }
    }

    uint8_t target = (empty_idx >= 0) ? (uint8_t)empty_idx : (uint8_t)evict_idx;
    memcpy(tracker_cache[target].mac, mac, 6);
    tracker_cache[target].type = type;
    tracker_cache[target].rssi = rssi;
    tracker_cache[target].separated = separated ? 1 : 0;
    tracker_cache[target].stalking = 0;
    tracker_cache[target].seen_windows = 1;
    tracker_cache[target].last_win_id = scan_win_seq;
    tracker_cache[target].first_seen_sec = now_sec;
    tracker_cache[target].last_seen_sec = now_sec;
    tracker_cache[target].used = 1;
}

static void refresh_tracker_summary(uint32_t now_sec)
{
    uint8_t alert_count = 0;
    uint8_t stalk_count = 0;
    uint8_t persist_count = 0;
    uint8_t types = 0;
    int8_t best_rssi = -100;
    uint32_t latest = 0;

    for (uint8_t i = 0; i < RF_MAX_PERSIST_TRACKERS; i++) {
        if (!tracker_cache[i].used) continue;
        if (now_sec >= tracker_cache[i].last_seen_sec &&
            (now_sec - tracker_cache[i].last_seen_sec) > RF_TRACKER_TTL_SEC) {
            tracker_cache[i].used = 0;
            continue;
        }
        persist_count++;
        if (tracker_cache[i].separated || tracker_cache[i].stalking) {
            alert_count++;
            types |= tracker_cache[i].type;
            if (tracker_cache[i].rssi > best_rssi) {
                best_rssi = tracker_cache[i].rssi;
            }
            if (tracker_cache[i].last_seen_sec > latest) {
                latest = tracker_cache[i].last_seen_sec;
            }
            if (tracker_cache[i].stalking) {
                stalk_count++;
            }
        }
    }

    rf_stats.tracker_count = alert_count;
    rf_stats.tracker_stalking = stalk_count;
    rf_stats.persist_monitored = persist_count;
    rf_stats.tracker_types = types;
    rf_stats.tracker_best_rssi = best_rssi;
    if (latest > 0) {
        rf_stats.last_tracker_seen_sec = latest;
    }
}

void rf_scanner_on_adv_report(const uint8_t *mac, uint8_t addr_type, uint8_t event_type,
                              const uint8_t *data, uint8_t len, int8_t rssi)
{
    (void)addr_type;
    (void)event_type;

    if (!rf_stats.scanning_active || !mac) return;

    rf_stats.packet_count++;
    rssi_accum += rssi;
    if (rssi > rf_stats.peak_rssi) {
        rf_stats.peak_rssi = rssi;
    }

    uint8_t pkt_brand = DEV_BRAND_OTHER;
    uint8_t pkt_ttype = TRACKER_NONE;
    uint8_t pkt_sep = 0;
    if (data != NULL && len > 0) {
        classify_ad_payload(data, len, &pkt_brand, &pkt_ttype, &pkt_sep);
    }

    // Track unique MACs & per-MAC brand in current window
    int8_t cache_idx = -1;
    for (uint8_t i = 0; i < rf_stats.unique_devices && i < RF_MAX_TRACKED_MACS; i++) {
        if (mac_cache[i].used && memcmp(mac_cache[i].mac, mac, 6) == 0) {
            cache_idx = (int8_t)i;
            break;
        }
    }
    if (cache_idx < 0) {
        if (rf_stats.unique_devices < RF_MAX_TRACKED_MACS) {
            uint8_t idx = rf_stats.unique_devices++;
            memcpy(mac_cache[idx].mac, mac, 6);
            mac_cache[idx].brand = pkt_brand;
            mac_cache[idx].used = 1;
        }
        if (check_and_record_known_mac(mac)) {
            if (!has_flashed_new_dev ||
                last_scan_now_sec < last_new_dev_flash_sec ||
                (last_scan_now_sec - last_new_dev_flash_sec) >= 10) {
                has_flashed_new_dev = 1;
                last_new_dev_flash_sec = last_scan_now_sec;
                new_device_pending = 1;
            }
        }
    } else if (mac_cache[cache_idx].brand == DEV_BRAND_OTHER && pkt_brand != DEV_BRAND_OTHER) {
        // Upgrade brand if scan response reveals Apple/Samsung/Google ID
        mac_cache[cache_idx].brand = pkt_brand;
    }

    // Track both separated and candidate near-owner trackers (for persistent stalking alert)
    if (pkt_ttype != TRACKER_NONE) {
        record_tracker(mac, pkt_ttype, pkt_sep, rssi, last_scan_now_sec);
        refresh_tracker_summary(last_scan_now_sec);
    }
}

void rf_scanner_init(void)
{
    memset(mac_cache, 0, sizeof(mac_cache));
    memset(known_macs, 0, sizeof(known_macs));
    known_mac_head = 0;
    known_mac_count = 0;
    memset(tracker_cache, 0, sizeof(tracker_cache));
    last_new_dev_flash_sec = 0;
    has_flashed_new_dev = 0;
    new_device_pending = 0;
    window_done_pending = 0;
    scan_win_seq = 0;
    if (rf_stats.crowd_limit == 0) {
        rf_stats.crowd_limit = RF_DEFAULT_CROWD_LIMIT;
    }
}

void rf_scanner_set_crowd_limit(uint8_t limit)
{
    rf_stats.crowd_limit = (limit < 3) ? 3 : limit;
}

void rf_scanner_start_window(uint32_t now_sec, uint8_t is_connected)
{
    if (rf_stats.scanning_active) return;

    ble_ensure_scan_ready();

    memset(mac_cache, 0, sizeof(mac_cache));
    rf_stats.unique_devices = 0;
    rf_stats.packet_count = 0;
    rf_stats.peak_rssi = -100;
    rssi_accum = 0;
    scan_win_seq++;
    if (scan_win_seq == 0) scan_win_seq = 1;
    last_scan_now_sec = now_sec;
    last_scan_start_sec = now_sec;
    scan_window_start_ms = clock_time();
    rf_stats.scanning_active = 1;

    blc_ll_setScanEnable(BLC_SCAN_DISABLE, DUP_FILTER_DISABLE);
    blc_ll_removeScanningFromAdvState();
    blc_ll_removeScanningFromConnSLaveRole();

    blc_ll_setScanParameter(SCAN_TYPE_PASSIVE, SCAN_INTERVAL_50MS, SCAN_INTERVAL_50MS,
                            OWN_ADDRESS_PUBLIC, SCAN_FP_ALLOW_ADV_ANY);
    if (is_connected) {
        blc_ll_addScanningInConnSlaveRole();
    } else {
        blc_ll_addScanningInAdvState();
    }
    blc_ll_setScanEnable(BLC_SCAN_ENABLE, DUP_FILTER_DISABLE);
}

static void finish_scan_window(uint32_t now_sec, uint8_t aborted)
{
    if (!rf_stats.scanning_active) return;

    blc_ll_setScanEnable(BLC_SCAN_DISABLE, DUP_FILTER_DISABLE);
    blc_ll_removeScanningFromAdvState();
    blc_ll_removeScanningFromConnSLaveRole();

    rf_stats.scanning_active = 0;

    // If aborted early (e.g. BLE transfer or connect) before any ADV cycle completed, keep previous valid reading
    if (aborted && rf_stats.packet_count == 0) {
        return;
    }

    uint8_t apple = 0, samsung = 0, google = 0, other = 0;
    for (uint8_t i = 0; i < rf_stats.unique_devices && i < RF_MAX_TRACKED_MACS; i++) {
        if (!mac_cache[i].used) continue;
        switch (mac_cache[i].brand) {
        case DEV_BRAND_APPLE:   apple++;   break;
        case DEV_BRAND_SAMSUNG: samsung++; break;
        case DEV_BRAND_GOOGLE:  google++;  break;
        default:                other++;   break;
        }
    }
    rf_stats.brand_apple = apple;
    rf_stats.brand_samsung = samsung;
    rf_stats.brand_google = google;
    rf_stats.brand_other = other;

    rf_stats.last_unique_devices = rf_stats.unique_devices;
    if (rf_stats.packet_count > 0) {
        rf_stats.avg_rssi = (int8_t)(rssi_accum / (int32_t)rf_stats.packet_count);
    } else {
        rf_stats.avg_rssi = -100;
        rf_stats.peak_rssi = -100;
    }
    rf_stats.overcrowded = (rf_stats.last_unique_devices > rf_stats.crowd_limit) ? 1 : 0;
    refresh_tracker_summary(now_sec);
    window_done_pending = 1;
}

void rf_scanner_stop_window(uint32_t now_sec)
{
    finish_scan_window(now_sec, 1);
}

void rf_scanner_tick(uint32_t now_sec, uint8_t is_connected, uint8_t busy_transfer)
{
    last_scan_now_sec = now_sec;

    if (rf_stats.scanning_active) {
        // ADVERTISING_INTERVAL=1600 (~1000-1041ms). Run 1650ms so at least 1 ADV event + >=600ms multi-channel RX finishes.
        if (busy_transfer) {
            finish_scan_window(now_sec, 1);
        } else if (clock_time_exceed(scan_window_start_ms, 1650 * 1000)) {
            finish_scan_window(now_sec, 0);
        }
        return;
    }

    // Expire old tracker alerts even between scans
    refresh_tracker_summary(now_sec);

    // Defer first scan ~5s after boot, then scan every 30s (skip during transfer/EPD refresh)
    if (last_scan_start_sec == 0 || now_sec < last_scan_start_sec) {
        last_scan_start_sec = (now_sec >= 25) ? (now_sec - 25) : 1;
    }
    if (!busy_transfer && (now_sec - last_scan_start_sec) >= 30) {
        rf_scanner_start_window(now_sec, is_connected);
    }
}

const rf_scan_stats_t *rf_scanner_get_stats(void)
{
    return &rf_stats;
}

uint8_t rf_scanner_has_tracker_alert(uint32_t now_sec)
{
    refresh_tracker_summary(now_sec);
    return (rf_stats.tracker_count > 0) ? 1 : 0;
}

uint8_t rf_scanner_consume_new_device(void)
{
    if (new_device_pending) {
        new_device_pending = 0;
        return 1;
    }
    return 0;
}

uint8_t rf_scanner_consume_window_done(void)
{
    if (window_done_pending) {
        window_done_pending = 0;
        return 1;
    }
    return 0;
}
