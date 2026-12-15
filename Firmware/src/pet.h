#pragma once

#include <stdint.h>
#include "tl_common.h"
#include "rf_scanner.h"

#define PET_FLASH_ADDR          0x60000
#define SLIDESHOW_FLASH_ADDR    0x62000
#define PHOTO_SLOTS_BASE_ADDR   0x40000
#define PHOTO_SLOT_STRIDE       0x2000   // 8KB (2 x 4KB sectors: BW at +0, RED at +4096)
#define PHOTO_MAX_SLOTS         12

typedef enum {
    DISPLAY_MODE_TAMAGOTCHI    = 0,
    DISPLAY_MODE_CLASSIC_CLOCK = 1,
    DISPLAY_MODE_PHOTO         = 2,
    DISPLAY_MODE_SLIDESHOW     = 3,
} display_mode_t;

typedef enum {
    PET_MOOD_HAPPY = 0,
    PET_MOOD_EATING,
    PET_MOOD_SLEEPING,
    PET_MOOD_STRESSED,
    PET_MOOD_HUNGRY,
    PET_MOOD_COLD,
    PET_MOOD_HOT,
    PET_MOOD_ALERT,
} pet_mood_t;

typedef enum {
    PET_STAGE_KITTEN = 0,
    PET_STAGE_CAT    = 1,
    PET_STAGE_CYBER  = 2,
} pet_stage_t;

typedef struct {
    uint32_t magic;
    uint16_t len;
    char     name[12];
    uint8_t  hunger;        // 0..100 (100 = full)
    uint8_t  happiness;     // 0..100
    uint8_t  energy;        // 0..100
    uint8_t  stress;        // 0..100 (0 = calm)
    uint8_t  stage;         // pet_stage_t
    uint8_t  mood;          // pet_mood_t
    uint32_t xp;
    uint32_t age_minutes;
    uint32_t total_rf_meals;
    uint16_t nfc_taps;
    uint16_t tracker_alerts_total;
    uint8_t  refresh_interval_min;
    uint8_t  led_mode;      // 0 = off, 1 = 30s blink, 2 = 10s blink
    uint8_t  crowd_limit;
    uint16_t playdates_total;
    uint8_t  trusted_count;
    uint8_t  trusted_macs[RF_MAX_TRUSTED_TRACKERS][6];
    uint8_t  crc;
} pet_state_t;

typedef struct {
    uint32_t magic;
    uint8_t  count;                     // 1..PHOTO_MAX_SLOTS
    uint8_t  reserved;
    uint32_t total_duration_sec;        // 0 = loop forever
    uint16_t slide_duration_sec[PHOTO_MAX_SLOTS];
    uint8_t  crc;
} slideshow_config_t;

typedef struct {
    uint8_t  display_mode;              // display_mode_t
    uint32_t photo_duration_sec;        // 0 = permanent photo mode
    uint32_t photo_elapsed_sec;
    uint8_t  current_slide_idx;
    uint32_t slide_elapsed_sec;
    uint32_t slideshow_elapsed_sec;
    uint8_t  need_display_refresh;
    uint8_t  rf_update_pending;
    uint8_t  force_full_refresh;
    uint8_t  just_ate;
    uint8_t  just_petted;
    uint8_t  just_nfc_tapped;
    uint8_t  just_playdated;
    int8_t   last_temp_c;
    uint16_t last_batt_mv;
    uint8_t  last_batt_pct;
} pet_runtime_t;

void pet_init(void);
void pet_reset(void);
void pet_save_to_flash(void);
void pet_flush_pending_save(uint8_t busy);

void pet_tick_1s(uint32_t now_sec, uint8_t epd_busy);
void pet_sync_live_mood(uint32_t now_sec, uint8_t hour, int8_t temp_c, uint8_t batt_pct, uint8_t ble_connected);
void pet_tick_30s(uint32_t now_sec, uint8_t hour, int8_t temp_c, uint16_t batt_mv, uint8_t batt_pct, uint8_t ble_connected);

void pet_action_pet(void);
void pet_action_treat(void);
void pet_action_nfc_tap(void);
void pet_action_playdate(void);
void pet_action_trust_tracker(const uint8_t *mac);
void pet_action_clear_trusted(void);
void pet_set_name(const char *name, uint8_t len);
void pet_set_led_mode(uint8_t mode);
void pet_set_refresh_interval(uint8_t minutes);

void pet_enter_tamagotchi_mode(void);
void pet_enter_classic_clock_mode(void);
void pet_enter_photo_mode(uint32_t duration_sec);
void pet_set_photo_timeout(uint32_t duration_sec);
bool pet_start_slideshow(const slideshow_config_t *cfg);
void pet_stop_to_tamagotchi(void);

bool pet_save_photo_slot(uint8_t slot, const uint8_t *bw_buf, const uint8_t *red_buf);
bool pet_load_photo_slot(uint8_t slot, uint8_t *bw_buf, uint8_t *red_buf);
void pet_erase_photo_slot(uint8_t slot);

uint8_t pet_get_status_led_color(uint32_t now_sec, uint8_t ble_connected);
const char *pet_get_mood_caption_for(uint8_t stage, uint8_t mood, uint8_t playdate_active, uint8_t tracker_types, uint8_t tracker_stalking);
const char *pet_get_mood_caption(void);
const char *pet_get_env_label(uint8_t env_profile);
uint8_t pet_pack_telemetry(uint8_t *out20, uint32_t now_sec);
uint8_t pet_pack_extended_telemetry(uint8_t *out20, uint32_t now_sec);
uint8_t pet_pack_name_telemetry(uint8_t *out20);
uint8_t pet_pack_radar_telemetry(uint8_t *out20);

extern pet_state_t pet_state;
extern pet_runtime_t pet_runtime;
extern slideshow_config_t slideshow_cfg;
