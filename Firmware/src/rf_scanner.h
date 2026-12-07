#pragma once

#include <stdint.h>
#include "tl_common.h"

#define RF_MAC_TABLE_SIZE       512
#define RF_PREV_HASH_CAP        256
#define RF_KNOWN_HISTORY_SIZE   96
#define RF_MAX_TRACKER_DEVICES  8
#define RF_MAX_PERSIST_TRACKERS 12
#define RF_MAX_TRUSTED_TRACKERS 4
#define RF_MAX_PLAYDATE_FRIENDS 8
#define RF_DEFAULT_CROWD_LIMIT  30
#define RF_TRACKER_TTL_SEC      180
#define RF_PLAYDATE_TTL_SEC     150
#define RF_PLAYDATE_GREET_CD_SEC 1800
#define RF_PERSIST_THRESHOLD_SEC 600
#define RF_PERSIST_MIN_WINDOWS  8

typedef enum {
    TRACKER_NONE         = 0x00,
    TRACKER_APPLE_FINDMY = 0x01,
    TRACKER_TILE         = 0x02,
    TRACKER_SAMSUNG      = 0x04,
    TRACKER_GOOGLE_FMD   = 0x08,
    TRACKER_DULT         = 0x10,
} tracker_type_t;

typedef enum {
    DEV_BRAND_OTHER   = 0,
    DEV_BRAND_APPLE   = 1,
    DEV_BRAND_SAMSUNG = 2,
    DEV_BRAND_GOOGLE  = 3,
} dev_brand_t;

typedef enum {
    ENV_QUIET    = 0,
    ENV_HOME     = 1,
    ENV_DESK     = 2,
    ENV_TRANSIT  = 3,
    ENV_OUTDOORS = 4,
} env_profile_t;

typedef struct {
    uint8_t  scanning_active;
    uint16_t unique_devices;
    uint16_t last_unique_devices;
    uint16_t packet_count;
    int8_t   avg_rssi;
    int8_t   peak_rssi;
    uint8_t  overcrowded;
    uint8_t  crowd_limit;
    uint8_t  tracker_count;
    uint8_t  tracker_types;
    int8_t   tracker_best_rssi;
    uint8_t  tracker_stalking;      // Count of trackers persistently following (>=10m & >=8 windows) regardless of owner bit
    uint8_t  persist_monitored;     // Count of nearby candidate trackers currently tracked across windows
    uint16_t brand_apple;
    uint16_t brand_samsung;
    uint16_t brand_google;
    uint16_t brand_other;
    uint8_t  env_profile;           // env_profile_t (stabilized with EMA + 2-window hysteresis)
    uint8_t  repeat_pct;            // % of devices seen again from the previous scan window
    uint8_t  playdate_active;       // 1 while another E-Ink Cat tag was spotted within RF_PLAYDATE_TTL_SEC
    uint8_t  playdate_friend_stage; // 0..2 stage advertised by nearby friend cat
    int8_t   playdate_rssi;
    uint8_t  playdate_friend_mac[6];
    uint8_t  trusted_count;         // Number of trusted tracker MACs (0..RF_MAX_TRUSTED_TRACKERS)
    uint32_t last_tracker_seen_sec;
    uint32_t last_playdate_seen_sec;
} rf_scan_stats_t;

void rf_scanner_init(void);
void rf_scanner_start_window(uint32_t now_sec, uint8_t is_connected);
void rf_scanner_stop_window(uint32_t now_sec);
void rf_scanner_tick(uint32_t now_sec, uint8_t is_connected, uint8_t busy_transfer, uint8_t hour);
void rf_scanner_set_crowd_limit(uint8_t limit);

void rf_scanner_on_adv_report(const uint8_t *mac, uint8_t addr_type, uint8_t event_type,
                              const uint8_t *data, uint8_t len, int8_t rssi);

const rf_scan_stats_t *rf_scanner_get_stats(void);
uint8_t rf_scanner_has_tracker_alert(uint32_t now_sec);
uint8_t rf_scanner_consume_new_device(void);
uint8_t rf_scanner_consume_window_done(void);
uint8_t rf_scanner_consume_playdate(void);
uint8_t rf_scanner_consume_env_changed(void);

uint8_t rf_scanner_trust_mac(const uint8_t *mac);
void rf_scanner_clear_trusted(void);
void rf_scanner_load_trusted(const uint8_t macs[][6], uint8_t count);
uint8_t rf_scanner_get_trusted_count(void);
void rf_scanner_copy_trusted(uint8_t macs_out[][6], uint8_t *count_out);
uint8_t rf_scanner_get_primary_tracker(uint8_t *mac_out, uint8_t *type_out, int8_t *rssi_out, uint8_t *flags_out);
