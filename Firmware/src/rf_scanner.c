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

typedef struct {
    uint8_t  mac[6];
    uint32_t last_greet_sec;
    uint8_t  used;
} rf_playdate_friend_t;

extern uint8_t mac_public[6];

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
    .env_profile = ENV_QUIET,
    .repeat_pct = 100,
    .playdate_active = 0,
    .playdate_friend_stage = 0,
    .playdate_rssi = -100,
    .playdate_friend_mac = {0},
    .trusted_count = 0,
    .last_tracker_seen_sec = 0,
    .last_playdate_seen_sec = 0,
};

static rf_mac_slot_t mac_cache[RF_MAX_TRACKED_MACS];
static RAM uint8_t prev_macs[RF_MAX_TRACKED_MACS][6];
static RAM uint8_t prev_mac_count = 0;

static RAM uint8_t known_macs[RF_KNOWN_HISTORY_SIZE][6];
static RAM uint8_t known_mac_head = 0;
static RAM uint8_t known_mac_count = 0;

static RAM rf_tracker_slot_t tracker_cache[RF_MAX_PERSIST_TRACKERS];
static RAM uint8_t trusted_macs[RF_MAX_TRUSTED_TRACKERS][6];
static RAM uint8_t trusted_head = 0;
static RAM uint8_t trusted_count = 0;

static RAM rf_playdate_friend_t playdate_friends[RF_MAX_PLAYDATE_FRIENDS];
static RAM uint8_t playdate_friend_head = 0;

static int32_t rssi_accum = 0;
static RAM uint32_t scan_window_start_ms = 0;
static RAM uint32_t last_scan_start_sec = 0;
static RAM uint32_t last_scan_now_sec = 0;
static RAM uint32_t last_summary_sec = 0;
static RAM uint32_t last_new_dev_flash_sec = 0;
static RAM uint16_t scan_win_seq = 0;
static RAM uint8_t has_flashed_new_dev = 0;
static RAM uint8_t new_device_pending = 0;
static RAM uint8_t window_done_pending = 0;
static RAM uint8_t playdate_pending = 0;
static RAM uint8_t env_changed_pending = 0;
static RAM uint8_t current_hour = 12;

// Stabilized environment detection state
static RAM uint16_t ema_devs_x4 = 0;
static RAM uint16_t ema_rep_x4 = 400;
static RAM uint8_t env_init_windows = 0;
static RAM uint8_t env_candidate = ENV_QUIET;
static RAM uint8_t env_streak = 0;

static uint8_t is_trusted_mac(const uint8_t *mac)
{
    for (uint8_t i = 0; i < trusted_count && i < RF_MAX_TRUSTED_TRACKERS; i++) {
        if (memcmp(trusted_macs[i], mac, 6) == 0) {
            return 1;
        }
    }
    return 0;
}

static uint8_t classify_ad_payload(const uint8_t *data, uint8_t len,
                                   uint8_t *out_brand,
                                   uint8_t *out_tracker_type,
                                   uint8_t *out_separated,
                                   uint8_t *out_is_playdate,
                                   uint8_t *out_friend_stage)
{
    uint8_t brand = DEV_BRAND_OTHER;
    uint8_t ttype = TRACKER_NONE;
    uint8_t separated = 0;
    uint8_t is_playdate = 0;
    uint8_t friend_stage = 0;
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
            if (mfg_id == 0x71CA && val_len >= 3) {
                // Fellow E-Ink Cat Companion Tag beacon!
                is_playdate = 1;
                friend_stage = (ad_val[2] <= 2) ? ad_val[2] : 0;
            } else if (mfg_id == 0x004C) {
                brand = DEV_BRAND_APPLE;
                // Apple Find My / Offline Finding (type 0x12)
                if (val_len >= 5 && ad_val[2] == 0x12) {
                    uint8_t fm_len = ad_val[3];
                    if (fm_len >= 0x18 && val_len >= 7) {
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
                        // Short Find My Near-Owner frame: monitor only for persistent following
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
                brand = DEV_BRAND_GOOGLE;
                if (ad_val[2] == 0x41) {
                    ttype |= TRACKER_GOOGLE_FMD;
                    separated = 1;
                } else if (ad_val[2] == 0x40) {
                    ttype |= TRACKER_GOOGLE_FMD;
                }
            } else if (uuid16 == 0xFD5A) {
                brand = DEV_BRAND_SAMSUNG;
                ttype |= TRACKER_SAMSUNG;
                uint8_t tag_state = (ad_val[2] >> 5) & 0x07;
                if (tag_state == 2 || tag_state == 3) {
                    separated = 1;
                }
            } else if (uuid16 == 0xFEED || uuid16 == 0xFEEC) {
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
    *out_is_playdate = is_playdate;
    *out_friend_stage = friend_stage;
    return ttype;
}

static uint8_t check_and_record_known_mac(const uint8_t *mac)
{
    for (uint8_t i = 0; i < known_mac_count; i++) {
        if (memcmp(known_macs[i], mac, 6) == 0) {
            return 0;
        }
    }
    memcpy(known_macs[known_mac_head], mac, 6);
    known_mac_head = (uint8_t)((known_mac_head + 1) % RF_KNOWN_HISTORY_SIZE);
    if (known_mac_count < RF_KNOWN_HISTORY_SIZE) {
        known_mac_count++;
    }
    return 1;
}

static void record_playdate(const uint8_t *mac, uint8_t friend_stage, int8_t rssi, uint32_t now_sec)
{
    if (memcmp(mac, mac_public, 6) == 0 || rssi < -85) {
        return;
    }

    rf_stats.playdate_active = 1;
    rf_stats.playdate_friend_stage = friend_stage;
    rf_stats.playdate_rssi = rssi;
    rf_stats.last_playdate_seen_sec = now_sec;
    memcpy(rf_stats.playdate_friend_mac, mac, 6);

    for (uint8_t i = 0; i < RF_MAX_PLAYDATE_FRIENDS; i++) {
        if (playdate_friends[i].used && memcmp(playdate_friends[i].mac, mac, 6) == 0) {
            if (now_sec < playdate_friends[i].last_greet_sec ||
                (now_sec - playdate_friends[i].last_greet_sec) >= RF_PLAYDATE_GREET_CD_SEC) {
                playdate_friends[i].last_greet_sec = now_sec;
                playdate_pending = 1;
            }
            return;
        }
    }

    uint8_t slot = playdate_friend_head;
    playdate_friend_head = (uint8_t)((playdate_friend_head + 1) % RF_MAX_PLAYDATE_FRIENDS);
    memcpy(playdate_friends[slot].mac, mac, 6);
    playdate_friends[slot].last_greet_sec = now_sec;
    playdate_friends[slot].used = 1;
    playdate_pending = 1;
}

static void refresh_playdate_state(uint32_t now_sec)
{
    if (rf_stats.playdate_active) {
        if (now_sec < rf_stats.last_playdate_seen_sec ||
            (now_sec - rf_stats.last_playdate_seen_sec) > RF_PLAYDATE_TTL_SEC) {
            rf_stats.playdate_active = 0;
        }
    }
}

static void record_tracker(const uint8_t *mac, uint8_t type, uint8_t separated, int8_t rssi, uint32_t now_sec)
{
    if (is_trusted_mac(mac)) {
        return;
    }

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
        if (is_trusted_mac(tracker_cache[i].mac)) {
            tracker_cache[i].used = 0;
            continue;
        }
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
    rf_stats.trusted_count = trusted_count;
    if (latest > 0) {
        rf_stats.last_tracker_seen_sec = latest;
    }
}

static uint8_t prev_window_contains(const uint8_t *mac)
{
    for (uint8_t i = 0; i < prev_mac_count && i < RF_MAX_TRACKED_MACS; i++) {
        if (memcmp(prev_macs[i], mac, 6) == 0) {
            return 1;
        }
    }
    return 0;
}

static void update_environment_profile(uint8_t repeat_pct)
{
    uint16_t cur_devs_x4 = (uint16_t)rf_stats.last_unique_devices << 2;
    uint16_t cur_rep_x4 = (uint16_t)repeat_pct << 2;

    if (env_init_windows == 0) {
        ema_devs_x4 = cur_devs_x4;
        ema_rep_x4 = cur_rep_x4;
    } else {
        ema_devs_x4 = (uint16_t)((ema_devs_x4 * 3u + cur_devs_x4 + 2u) >> 2);
        ema_rep_x4 = (uint16_t)((ema_rep_x4 * 3u + cur_rep_x4 + 2u) >> 2);
    }

    uint8_t avg_devs = (uint8_t)((ema_devs_x4 + 2u) >> 2);
    uint8_t avg_rep = (uint8_t)((ema_rep_x4 + 2u) >> 2);

    uint8_t is_day = (current_hour >= 6 && current_hour < 21) ? 1 : 0;
    uint8_t cand = ENV_HOME;

    if (rf_stats.overcrowded || avg_devs >= 16 || (avg_devs >= 6 && avg_rep < 35)) {
        // High density OR fast churning unfamiliar passersby
        cand = ENV_TRANSIT;
    } else if (avg_devs <= 2) {
        // Very sparse RF field: daytime faint/transient signal -> Outdoors; silent/indoor -> Quiet Room
        if (is_day && avg_devs > 0 && rf_stats.peak_rssi <= -76 && avg_rep < 50) {
            cand = ENV_OUTDOORS;
        } else {
            cand = ENV_QUIET;
        }
    } else if (is_day && avg_devs <= 5 && avg_rep < 48 && rf_stats.peak_rssi <= -72) {
        // Light moving daytime perimeter devices
        cand = ENV_OUTDOORS;
    } else if (avg_devs >= 7) {
        // Steady mid-size cluster of laptops, phones, audio gear -> Cafe / Desk
        cand = ENV_DESK;
    } else {
        // 3..6 steady local household/desk devices
        cand = ENV_HOME;
    }

    // Immediate lock-in during first 2 windows, or urgent overcrowding; otherwise 2-window hysteresis
    if (env_init_windows < 2 || (rf_stats.overcrowded && cand == ENV_TRANSIT)) {
        if (rf_stats.env_profile != cand) {
            rf_stats.env_profile = cand;
            env_changed_pending = 1;
        }
        env_candidate = cand;
        env_streak = 2;
    } else if (cand != rf_stats.env_profile) {
        if (cand == env_candidate) {
            if (env_streak < 10) env_streak++;
            if (env_streak >= 2) {
                rf_stats.env_profile = cand;
                env_changed_pending = 1;
            }
        } else {
            env_candidate = cand;
            env_streak = 1;
        }
    } else {
        env_candidate = cand;
        env_streak = 2;
    }

    if (env_init_windows < 255) {
        env_init_windows++;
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
    uint8_t pkt_playdate = 0;
    uint8_t pkt_friend_stage = 0;
    if (data != NULL && len > 0) {
        classify_ad_payload(data, len, &pkt_brand, &pkt_ttype, &pkt_sep, &pkt_playdate, &pkt_friend_stage);
    }

    if (pkt_playdate) {
        record_playdate(mac, pkt_friend_stage, rssi, last_scan_now_sec);
    }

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
        mac_cache[cache_idx].brand = pkt_brand;
    }

    if (pkt_ttype != TRACKER_NONE) {
        record_tracker(mac, pkt_ttype, pkt_sep, rssi, last_scan_now_sec);
    }
}

void rf_scanner_init(void)
{
    memset(mac_cache, 0, sizeof(mac_cache));
    memset(prev_macs, 0, sizeof(prev_macs));
    prev_mac_count = 0;
    memset(known_macs, 0, sizeof(known_macs));
    known_mac_head = 0;
    known_mac_count = 0;
    memset(tracker_cache, 0, sizeof(tracker_cache));
    memset(playdate_friends, 0, sizeof(playdate_friends));
    playdate_friend_head = 0;
    last_new_dev_flash_sec = 0;
    last_summary_sec = 0;
    has_flashed_new_dev = 0;
    new_device_pending = 0;
    window_done_pending = 0;
    playdate_pending = 0;
    env_changed_pending = 0;
    scan_win_seq = 0;
    ema_devs_x4 = 0;
    ema_rep_x4 = 400;
    env_init_windows = 0;
    env_candidate = ENV_QUIET;
    env_streak = 0;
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

    if (aborted && rf_stats.packet_count == 0) {
        return;
    }

    uint8_t apple = 0, samsung = 0, google = 0, other = 0;
    uint8_t repeat_matches = 0;
    for (uint8_t i = 0; i < rf_stats.unique_devices && i < RF_MAX_TRACKED_MACS; i++) {
        if (!mac_cache[i].used) continue;
        if (prev_mac_count > 0 && prev_window_contains(mac_cache[i].mac)) {
            repeat_matches++;
        }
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

    uint8_t rep_pct = (rf_stats.unique_devices > 0 && prev_mac_count > 0)
                        ? (uint8_t)(((uint16_t)repeat_matches * 100u) / rf_stats.unique_devices)
                        : (rf_stats.unique_devices == 0 ? 100 : 60);
    rf_stats.repeat_pct = rep_pct;

    if (!aborted) {
        prev_mac_count = (rf_stats.unique_devices <= RF_MAX_TRACKED_MACS) ? rf_stats.unique_devices : RF_MAX_TRACKED_MACS;
        for (uint8_t i = 0; i < prev_mac_count; i++) {
            memcpy(prev_macs[i], mac_cache[i].mac, 6);
        }
        update_environment_profile(rep_pct);
    }

    refresh_tracker_summary(now_sec);
    refresh_playdate_state(now_sec);
    window_done_pending = 1;
}

void rf_scanner_stop_window(uint32_t now_sec)
{
    finish_scan_window(now_sec, 1);
}

void rf_scanner_tick(uint32_t now_sec, uint8_t is_connected, uint8_t busy_transfer, uint8_t hour)
{
    last_scan_now_sec = now_sec;
    current_hour = hour;

    if (rf_stats.scanning_active) {
        if (busy_transfer) {
            finish_scan_window(now_sec, 1);
        } else if (clock_time_exceed(scan_window_start_ms, 1650 * 1000)) {
            finish_scan_window(now_sec, 0);
        }
        return;
    }

    if (now_sec != last_summary_sec) {
        last_summary_sec = now_sec;
        refresh_tracker_summary(now_sec);
        refresh_playdate_state(now_sec);
    }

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

uint8_t rf_scanner_consume_playdate(void)
{
    if (playdate_pending) {
        playdate_pending = 0;
        return 1;
    }
    return 0;
}

uint8_t rf_scanner_consume_env_changed(void)
{
    if (env_changed_pending) {
        env_changed_pending = 0;
        return 1;
    }
    return 0;
}

uint8_t rf_scanner_trust_mac(const uint8_t *mac)
{
    if (!mac) return 0;

    if (!is_trusted_mac(mac)) {
        uint8_t slot = trusted_head;
        trusted_head = (uint8_t)((trusted_head + 1) % RF_MAX_TRUSTED_TRACKERS);
        memcpy(trusted_macs[slot], mac, 6);
        if (trusted_count < RF_MAX_TRUSTED_TRACKERS) {
            trusted_count++;
        }
    }

    for (uint8_t i = 0; i < RF_MAX_PERSIST_TRACKERS; i++) {
        if (tracker_cache[i].used && memcmp(tracker_cache[i].mac, mac, 6) == 0) {
            tracker_cache[i].used = 0;
        }
    }
    refresh_tracker_summary(last_scan_now_sec);
    return 1;
}

void rf_scanner_clear_trusted(void)
{
    memset(trusted_macs, 0, sizeof(trusted_macs));
    trusted_head = 0;
    trusted_count = 0;
    refresh_tracker_summary(last_scan_now_sec);
}

void rf_scanner_load_trusted(const uint8_t macs[][6], uint8_t count)
{
    memset(trusted_macs, 0, sizeof(trusted_macs));
    trusted_head = 0;
    trusted_count = (count <= RF_MAX_TRUSTED_TRACKERS) ? count : RF_MAX_TRUSTED_TRACKERS;
    for (uint8_t i = 0; i < trusted_count; i++) {
        memcpy(trusted_macs[i], macs[i], 6);
    }
    trusted_head = (uint8_t)(trusted_count % RF_MAX_TRUSTED_TRACKERS);
    rf_stats.trusted_count = trusted_count;
}

uint8_t rf_scanner_get_trusted_count(void)
{
    return trusted_count;
}

void rf_scanner_copy_trusted(uint8_t macs_out[][6], uint8_t *count_out)
{
    uint8_t n = (trusted_count <= RF_MAX_TRUSTED_TRACKERS) ? trusted_count : RF_MAX_TRUSTED_TRACKERS;
    if (count_out) *count_out = n;
    if (macs_out && n > 0) {
        for (uint8_t i = 0; i < n; i++) {
            memcpy(macs_out[i], trusted_macs[i], 6);
        }
    }
}

uint8_t rf_scanner_get_primary_tracker(uint8_t *mac_out, uint8_t *type_out, int8_t *rssi_out, uint8_t *flags_out)
{
    int8_t best_alert_idx = -1;
    int8_t best_mon_idx = -1;
    int8_t best_alert_rssi = -127;
    int8_t best_mon_rssi = -127;

    for (uint8_t i = 0; i < RF_MAX_PERSIST_TRACKERS; i++) {
        if (!tracker_cache[i].used) continue;
        if (tracker_cache[i].separated || tracker_cache[i].stalking) {
            if (tracker_cache[i].rssi > best_alert_rssi) {
                best_alert_rssi = tracker_cache[i].rssi;
                best_alert_idx = (int8_t)i;
            }
        } else if (tracker_cache[i].rssi > best_mon_rssi) {
            best_mon_rssi = tracker_cache[i].rssi;
            best_mon_idx = (int8_t)i;
        }
    }

    int8_t idx = (best_alert_idx >= 0) ? best_alert_idx : best_mon_idx;
    if (idx < 0) {
        if (mac_out) memset(mac_out, 0, 6);
        if (type_out) *type_out = 0;
        if (rssi_out) *rssi_out = -100;
        if (flags_out) *flags_out = 0;
        return 0;
    }

    if (mac_out) memcpy(mac_out, tracker_cache[idx].mac, 6);
    if (type_out) *type_out = tracker_cache[idx].type;
    if (rssi_out) *rssi_out = tracker_cache[idx].rssi;
    if (flags_out) {
        *flags_out = (tracker_cache[idx].separated ? 0x01 : 0x00) |
                     (tracker_cache[idx].stalking ? 0x02 : 0x00);
    }
    return (best_alert_idx >= 0) ? 1 : 2;
}
