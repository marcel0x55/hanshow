#include "tl_common.h"
#include "pet.h"
#include "drivers.h"
#include "drivers/8258/flash.h"
#include "app_config.h"
#include "led.h"
#include "epd.h"

#define PET_MAGIC_V1    0x43415431 // "CAT1"
#define PET_MAGIC       0x43415432 // "CAT2"
#define PET_V1_LEN      44
#define SLIDESHOW_MAGIC 0x534C4431 // "SLD1"

RAM pet_state_t pet_state;
RAM pet_runtime_t pet_runtime;
RAM slideshow_config_t slideshow_cfg;

static RAM uint8_t half_min_counter = 0;
static RAM uint8_t prev_mood = 0xFF;
static RAM uint8_t prev_tracker_alert = 0;
static RAM uint8_t prev_playdate_active = 0;
static RAM uint16_t save_counter = 0;
static RAM uint8_t pet_save_pending = 0;
static RAM uint32_t last_pet_1s_sec = 0;

static uint8_t xor_crc(const uint8_t *buf, uint16_t len_minus_1)
{
    uint8_t crc = 0x5A;
    for (uint16_t i = 0; i < len_minus_1; i++) {
        crc ^= buf[i];
    }
    return crc;
}

static uint8_t clamp_u8(int16_t v)
{
    if (v < 0) return 0;
    if (v > 100) return 100;
    return (uint8_t)v;
}

static void sanitize_pet_name(void)
{
    uint8_t has_visible = 0;
    pet_state.name[sizeof(pet_state.name) - 1] = '\0';
    for (uint8_t i = 0; i < sizeof(pet_state.name) - 1; i++) {
        uint8_t ch = (uint8_t)pet_state.name[i];
        if (ch == '\0') {
            break;
        }
        if (ch < 32 || ch > 126) {
            pet_state.name[i] = ' ';
        } else if (ch > 32) {
            has_visible = 1;
        }
    }
    if (!has_visible) {
        memcpy(pet_state.name, "MOCHI", 6);
    }
}

void pet_reset(void)
{
    memset(&pet_state, 0, sizeof(pet_state));
    pet_state.magic = PET_MAGIC;
    pet_state.len = sizeof(pet_state_t);
    memcpy(pet_state.name, "MOCHI", 6);
    pet_state.hunger = 80;
    pet_state.happiness = 85;
    pet_state.energy = 90;
    pet_state.stress = 0;
    pet_state.stage = PET_STAGE_KITTEN;
    pet_state.mood = PET_MOOD_HAPPY;
    pet_state.xp = 0;
    pet_state.age_minutes = 0;
    pet_state.total_rf_meals = 0;
    pet_state.nfc_taps = 0;
    pet_state.tracker_alerts_total = 0;
    pet_state.refresh_interval_min = 30;
    pet_state.led_mode = 1;
    pet_state.crowd_limit = RF_DEFAULT_CROWD_LIMIT;
    pet_state.playdates_total = 0;
    pet_state.trusted_count = 0;
    pet_state.crc = xor_crc((const uint8_t *)&pet_state, sizeof(pet_state_t) - 1);
    rf_scanner_clear_trusted();
}

void pet_save_to_flash(void)
{
    pet_save_pending = 0;
    save_counter = 0;
    pet_state.magic = PET_MAGIC;
    pet_state.len = sizeof(pet_state_t);
    pet_state.crc = xor_crc((const uint8_t *)&pet_state, sizeof(pet_state_t) - 1);
    flash_erase_sector(PET_FLASH_ADDR);
    flash_write_page(PET_FLASH_ADDR, sizeof(pet_state_t), (uint8_t *)&pet_state);
}

void pet_flush_pending_save(uint8_t busy)
{
    if (pet_save_pending && !busy) {
        pet_save_to_flash();
    }
}

void pet_init(void)
{
    flash_read_page(PET_FLASH_ADDR, sizeof(pet_state_t), (uint8_t *)&pet_state);
    if (pet_state.magic == PET_MAGIC &&
        pet_state.len == sizeof(pet_state_t) &&
        pet_state.crc == xor_crc((const uint8_t *)&pet_state, sizeof(pet_state_t) - 1)) {
        // Valid v2 state loaded
    } else if (pet_state.magic == PET_MAGIC_V1 &&
               pet_state.len == PET_V1_LEN &&
               ((const uint8_t *)&pet_state)[PET_V1_LEN - 1] == xor_crc((const uint8_t *)&pet_state, PET_V1_LEN - 1)) {
        // Seamless v1 -> v2 migration: preserve existing XP, age, name & counters
        uint8_t *raw = (uint8_t *)&pet_state;
        memset(raw + (PET_V1_LEN - 1), 0, sizeof(pet_state_t) - (PET_V1_LEN - 1));
        pet_save_to_flash();
    } else {
        pet_reset();
        pet_save_to_flash();
    }

    if (pet_state.refresh_interval_min < 5 || pet_state.refresh_interval_min > 120) {
        pet_state.refresh_interval_min = 30;
    }
    if (pet_state.crowd_limit == 12 || pet_state.crowd_limit == 25 || pet_state.crowd_limit < 3) {
        pet_state.crowd_limit = RF_DEFAULT_CROWD_LIMIT;
        pet_save_to_flash();
    }
    if (pet_state.trusted_count > RF_MAX_TRUSTED_TRACKERS) {
        pet_state.trusted_count = 0;
    }
    sanitize_pet_name();

    rf_scanner_set_crowd_limit(pet_state.crowd_limit);
    rf_scanner_load_trusted(pet_state.trusted_macs, pet_state.trusted_count);

    flash_read_page(SLIDESHOW_FLASH_ADDR, sizeof(slideshow_config_t), (uint8_t *)&slideshow_cfg);
    if (slideshow_cfg.magic != SLIDESHOW_MAGIC ||
        slideshow_cfg.crc != xor_crc((const uint8_t *)&slideshow_cfg, sizeof(slideshow_config_t) - 1)) {
        memset(&slideshow_cfg, 0, sizeof(slideshow_cfg));
        slideshow_cfg.magic = SLIDESHOW_MAGIC;
        slideshow_cfg.count = 0;
    }

    memset(&pet_runtime, 0, sizeof(pet_runtime));
    pet_runtime.display_mode = DISPLAY_MODE_TAMAGOTCHI;
    pet_runtime.last_temp_c = 22;
    pet_runtime.last_batt_mv = 3000;
    pet_runtime.last_batt_pct = 90;
    pet_runtime.need_display_refresh = 1;
    pet_runtime.force_full_refresh = 1;
    prev_mood = pet_state.mood;
    prev_playdate_active = 0;
    last_pet_1s_sec = 0;
}

static void pet_recompute_mood_and_stage(uint32_t now_sec, uint8_t hour, int8_t temp_c, uint8_t batt_pct, uint8_t ble_connected)
{
    if (pet_state.xp >= 500 || pet_state.age_minutes >= (72u * 60u)) {
        pet_state.stage = PET_STAGE_CYBER;
    } else if (pet_state.xp >= 150 || pet_state.age_minutes >= (24u * 60u)) {
        pet_state.stage = PET_STAGE_CAT;
    } else {
        pet_state.stage = PET_STAGE_KITTEN;
    }

    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    uint8_t tracker_alert = rf_scanner_has_tracker_alert(now_sec);

    if (tracker_alert) {
        pet_state.mood = PET_MOOD_ALERT;
    } else if (rf->overcrowded || pet_state.stress >= 60) {
        pet_state.mood = PET_MOOD_STRESSED;
    } else if (pet_state.hunger < 25) {
        pet_state.mood = PET_MOOD_HUNGRY;
    } else if (temp_c < 15) {
        pet_state.mood = PET_MOOD_COLD;
    } else if (temp_c > 30) {
        pet_state.mood = PET_MOOD_HOT;
    } else if (pet_runtime.just_ate) {
        pet_state.mood = PET_MOOD_EATING;
    } else if ((hour >= 23 || hour < 7) && !ble_connected && !pet_runtime.just_petted && !rf->playdate_active) {
        pet_state.mood = PET_MOOD_SLEEPING;
    } else if (batt_pct < 15 || pet_state.energy < 20) {
        pet_state.mood = PET_MOOD_SLEEPING;
    } else {
        pet_state.mood = PET_MOOD_HAPPY;
    }
}

void pet_sync_live_mood(uint32_t now_sec, uint8_t hour, int8_t temp_c, uint8_t batt_pct, uint8_t ble_connected)
{
    if (pet_runtime.display_mode != DISPLAY_MODE_TAMAGOTCHI) {
        return;
    }

    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    uint8_t tracker_now = rf_scanner_has_tracker_alert(now_sec);
    if (tracker_now && !prev_tracker_alert) {
        pet_state.tracker_alerts_total++;
    }

    pet_recompute_mood_and_stage(now_sec, hour, temp_c, batt_pct, ble_connected);

    if (pet_state.mood != prev_mood || tracker_now != prev_tracker_alert || rf->playdate_active != prev_playdate_active) {
        pet_runtime.need_display_refresh = 1;
    }

    prev_mood = pet_state.mood;
    prev_tracker_alert = tracker_now;
    prev_playdate_active = rf->playdate_active;
}

void pet_tick_30s(uint32_t now_sec, uint8_t hour, int8_t temp_c, uint16_t batt_mv, uint8_t batt_pct, uint8_t ble_connected)
{
    pet_runtime.last_temp_c = temp_c;
    pet_runtime.last_batt_mv = batt_mv;
    pet_runtime.last_batt_pct = batt_pct;

    half_min_counter++;
    if ((half_min_counter & 1) == 0) {
        pet_state.age_minutes++;
    }

    if ((half_min_counter % 12) == 0) {
        pet_state.hunger = clamp_u8((int16_t)pet_state.hunger - 1);
    }

    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    uint16_t rf_devs = rf->last_unique_devices;

    if (rf->overcrowded) {
        uint16_t excess = (rf_devs > rf->crowd_limit) ? (rf_devs - rf->crowd_limit) : 1;
        if (excess > 15u) excess = 15u;
        pet_state.stress = clamp_u8((int16_t)pet_state.stress + 4 + (int16_t)(excess * 2u));
        pet_state.happiness = clamp_u8((int16_t)pet_state.happiness - 2);
        pet_state.energy = clamp_u8((int16_t)pet_state.energy - 1);
        pet_runtime.just_ate = 0;
    } else if (rf_devs > 0) {
        uint16_t feed_amt = 1u + (rf_devs / 3u);
        if (feed_amt > 4u) feed_amt = 4u;
        uint8_t was_hungry = (pet_state.hunger < 92) ? 1 : 0;
        pet_state.hunger = clamp_u8((int16_t)pet_state.hunger + (int16_t)feed_amt);
        pet_state.stress = clamp_u8((int16_t)pet_state.stress - 5);
        pet_state.xp += 1 + (rf_devs >= 3 ? 1 : 0);
        pet_state.total_rf_meals++;
        if (was_hungry && (half_min_counter % 4 == 0)) {
            pet_runtime.just_ate = 1;
        } else {
            pet_runtime.just_ate = 0;
        }
        if ((half_min_counter & 1) == 0) {
            pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 1);
        }
    } else {
        pet_state.stress = clamp_u8((int16_t)pet_state.stress - 3);
        pet_runtime.just_ate = 0;
    }

    if (rf->playdate_active) {
        pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 1);
        pet_state.stress = clamp_u8((int16_t)pet_state.stress - 2);
    }

    if (temp_c >= 18 && temp_c <= 26) {
        if ((half_min_counter % 4) == 0) {
            pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 1);
        }
    } else if (temp_c < 15 || temp_c > 30) {
        if ((half_min_counter % 3) == 0) {
            pet_state.happiness = clamp_u8((int16_t)pet_state.happiness - 1);
            pet_state.energy = clamp_u8((int16_t)pet_state.energy - 1);
        }
    }

    if ((hour >= 23 || hour < 7) && !rf->overcrowded) {
        pet_state.energy = clamp_u8((int16_t)pet_state.energy + 2);
    } else if (batt_pct < 15) {
        pet_state.energy = clamp_u8((int16_t)pet_state.energy - 1);
    } else if ((half_min_counter % 10) == 0 && pet_state.hunger > 40) {
        pet_state.energy = clamp_u8((int16_t)pet_state.energy + 1);
    }

    uint8_t tracker_now = rf_scanner_has_tracker_alert(now_sec);
    if (tracker_now && !prev_tracker_alert) {
        pet_state.tracker_alerts_total++;
    }

    pet_recompute_mood_and_stage(now_sec, hour, temp_c, batt_pct, ble_connected);

    if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) {
        if (pet_state.mood != prev_mood || tracker_now != prev_tracker_alert ||
            rf->playdate_active != prev_playdate_active ||
            pet_runtime.just_petted || pet_runtime.just_nfc_tapped || pet_runtime.just_playdated) {
            pet_runtime.need_display_refresh = 1;
        }
    }

    prev_mood = pet_state.mood;
    prev_tracker_alert = tracker_now;
    prev_playdate_active = rf->playdate_active;
    pet_runtime.just_petted = 0;
    pet_runtime.just_nfc_tapped = 0;
    pet_runtime.just_playdated = 0;

    save_counter++;
    if (save_counter >= 120) {
        save_counter = 0;
        pet_save_pending = 1;
    }
}

void pet_tick_1s(uint32_t now_sec, uint8_t epd_busy)
{
    uint32_t dt = 1u;
    if (last_pet_1s_sec != 0 && now_sec > last_pet_1s_sec) {
        uint32_t diff = now_sec - last_pet_1s_sec;
        dt = (diff <= 10u) ? diff : 1u;
    }
    last_pet_1s_sec = now_sec;

    if (pet_runtime.display_mode == DISPLAY_MODE_PHOTO) {
        if (pet_runtime.photo_duration_sec > 0 && !epd_busy) {
            pet_runtime.photo_elapsed_sec += dt;
            if (pet_runtime.photo_elapsed_sec >= pet_runtime.photo_duration_sec) {
                pet_stop_to_tamagotchi();
            }
        }
    } else if (pet_runtime.display_mode == DISPLAY_MODE_SLIDESHOW) {
        if (slideshow_cfg.count == 0) {
            pet_stop_to_tamagotchi();
            return;
        }

        if (slideshow_cfg.total_duration_sec > 0) {
            pet_runtime.slideshow_elapsed_sec += dt;
            if (pet_runtime.slideshow_elapsed_sec >= slideshow_cfg.total_duration_sec) {
                pet_stop_to_tamagotchi();
                return;
            }
        }

        if (!epd_busy) {
            pet_runtime.slide_elapsed_sec += dt;
            uint16_t cur_dur = slideshow_cfg.slide_duration_sec[pet_runtime.current_slide_idx];
            if (cur_dur < 5) cur_dur = 5;
            if (pet_runtime.slide_elapsed_sec >= cur_dur) {
                pet_runtime.slide_elapsed_sec = 0;
                if (slideshow_cfg.count > 1) {
                    pet_runtime.current_slide_idx = (uint8_t)((pet_runtime.current_slide_idx + 1) % slideshow_cfg.count);
                    pet_runtime.need_display_refresh = 1;
                }
            }
        }
    }
}

void pet_action_pet(void)
{
    pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 8);
    pet_state.stress = clamp_u8((int16_t)pet_state.stress - 10);
    pet_state.xp += 3;
    pet_runtime.just_petted = 1;
    pet_runtime.need_display_refresh = 1;
}

void pet_action_treat(void)
{
    pet_state.hunger = clamp_u8((int16_t)pet_state.hunger + 15);
    pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 4);
    pet_state.xp += 4;
    pet_runtime.just_ate = 1;
    pet_runtime.need_display_refresh = 1;
}

void pet_action_nfc_tap(void)
{
    pet_state.nfc_taps++;
    pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 5);
    pet_state.stress = clamp_u8((int16_t)pet_state.stress - 6);
    pet_state.xp += 5;
    pet_runtime.just_nfc_tapped = 1;
    if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) {
        pet_runtime.need_display_refresh = 1;
    }
}

void pet_action_playdate(void)
{
    pet_state.playdates_total++;
    pet_state.happiness = clamp_u8((int16_t)pet_state.happiness + 10);
    pet_state.stress = clamp_u8((int16_t)pet_state.stress - 8);
    pet_state.xp += 6;
    pet_runtime.just_playdated = 1;
    if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) {
        pet_runtime.need_display_refresh = 1;
    }
}

void pet_action_trust_tracker(const uint8_t *mac)
{
    if (!mac) return;
    rf_scanner_trust_mac(mac);
    rf_scanner_copy_trusted(pet_state.trusted_macs, &pet_state.trusted_count);
    pet_save_to_flash();
    if (!rf_scanner_has_tracker_alert(get_unix_time()) && pet_state.mood == PET_MOOD_ALERT) {
        pet_state.mood = PET_MOOD_HAPPY;
    }
    if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) {
        pet_runtime.need_display_refresh = 1;
    }
}

void pet_action_clear_trusted(void)
{
    rf_scanner_clear_trusted();
    pet_state.trusted_count = 0;
    memset(pet_state.trusted_macs, 0, sizeof(pet_state.trusted_macs));
    pet_save_to_flash();
    if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) {
        pet_runtime.need_display_refresh = 1;
    }
}

void pet_set_name(const char *name, uint8_t len)
{
    if (!name || len == 0) return;
    if (len > 10) len = 10;
    memset(pet_state.name, 0, sizeof(pet_state.name));
    memcpy(pet_state.name, name, len);
    sanitize_pet_name();
    pet_save_to_flash();
    if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) {
        pet_runtime.need_display_refresh = 1;
    }
}

void pet_set_led_mode(uint8_t mode)
{
    pet_state.led_mode = (mode > 2) ? 1 : mode;
}

void pet_set_refresh_interval(uint8_t minutes)
{
    if (minutes < 5) minutes = 5;
    if (minutes > 120) minutes = 120;
    pet_state.refresh_interval_min = minutes;
}

void pet_enter_tamagotchi_mode(void)
{
    pet_runtime.display_mode = DISPLAY_MODE_TAMAGOTCHI;
    pet_runtime.photo_elapsed_sec = 0;
    pet_runtime.need_display_refresh = 1;
    pet_runtime.force_full_refresh = 1;
}

void pet_enter_classic_clock_mode(void)
{
    pet_enter_tamagotchi_mode();
}

void pet_enter_photo_mode(uint32_t duration_sec)
{
    pet_runtime.display_mode = DISPLAY_MODE_PHOTO;
    pet_runtime.photo_duration_sec = duration_sec;
    pet_runtime.photo_elapsed_sec = 0;
}

void pet_set_photo_timeout(uint32_t duration_sec)
{
    pet_runtime.photo_duration_sec = duration_sec;
    pet_runtime.photo_elapsed_sec = 0;
}

bool pet_start_slideshow(const slideshow_config_t *cfg)
{
    if (!cfg || cfg->count == 0 || cfg->count > PHOTO_MAX_SLOTS) {
        return false;
    }
    memcpy(&slideshow_cfg, cfg, sizeof(slideshow_config_t));
    slideshow_cfg.magic = SLIDESHOW_MAGIC;
    slideshow_cfg.crc = xor_crc((const uint8_t *)&slideshow_cfg, sizeof(slideshow_config_t) - 1);

    flash_erase_sector(SLIDESHOW_FLASH_ADDR);
    flash_write_page(SLIDESHOW_FLASH_ADDR, sizeof(slideshow_config_t), (uint8_t *)&slideshow_cfg);

    pet_runtime.display_mode = DISPLAY_MODE_SLIDESHOW;
    pet_runtime.current_slide_idx = 0;
    pet_runtime.slide_elapsed_sec = 0;
    pet_runtime.slideshow_elapsed_sec = 0;
    pet_runtime.need_display_refresh = 1;
    return true;
}

void pet_stop_to_tamagotchi(void)
{
    pet_runtime.display_mode = DISPLAY_MODE_TAMAGOTCHI;
    pet_runtime.photo_duration_sec = 0;
    pet_runtime.photo_elapsed_sec = 0;
    pet_runtime.slide_elapsed_sec = 0;
    pet_runtime.slideshow_elapsed_sec = 0;
    pet_runtime.need_display_refresh = 1;
    pet_runtime.force_full_refresh = 1;
}

void pet_erase_photo_slot(uint8_t slot)
{
    if (slot >= PHOTO_MAX_SLOTS) return;
    uint32_t base = PHOTO_SLOTS_BASE_ADDR + (uint32_t)slot * PHOTO_SLOT_STRIDE;
    flash_erase_sector(base);
    flash_erase_sector(base + 0x1000);
}

bool pet_save_photo_slot(uint8_t slot, const uint8_t *bw_buf, const uint8_t *red_buf)
{
    if (slot >= PHOTO_MAX_SLOTS || !bw_buf) return false;
    uint32_t base = PHOTO_SLOTS_BASE_ADDR + (uint32_t)slot * PHOTO_SLOT_STRIDE;

    pet_erase_photo_slot(slot);

    for (uint32_t off = 0; off < epd_buffer_size; off += 256) {
        uint32_t chunk = (epd_buffer_size - off > 256) ? 256 : (epd_buffer_size - off);
        flash_write_page(base + off, chunk, (uint8_t *)(bw_buf + off));
        wd_clear();
    }
    if (red_buf) {
        for (uint32_t off = 0; off < epd_buffer_size; off += 256) {
            uint32_t chunk = (epd_buffer_size - off > 256) ? 256 : (epd_buffer_size - off);
            flash_write_page(base + 0x1000 + off, chunk, (uint8_t *)(red_buf + off));
            wd_clear();
        }
    }
    return true;
}

bool pet_load_photo_slot(uint8_t slot, uint8_t *bw_buf, uint8_t *red_buf)
{
    if (slot >= PHOTO_MAX_SLOTS || !bw_buf) return false;
    uint32_t base = PHOTO_SLOTS_BASE_ADDR + (uint32_t)slot * PHOTO_SLOT_STRIDE;
    flash_read_page(base, epd_buffer_size, bw_buf);
    if (red_buf) {
        flash_read_page(base + 0x1000, epd_buffer_size, red_buf);
    }
    wd_clear();
    return true;
}

uint8_t pet_get_status_led_color(uint32_t now_sec, uint8_t ble_connected)
{
    if (rf_scanner_has_tracker_alert(now_sec) || pet_state.hunger < 15 || pet_runtime.last_batt_pct < 15) {
        return LED_COLOR_RED;
    }
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    if (rf->overcrowded || pet_state.stress >= 60 || pet_runtime.last_temp_c < 15 || pet_runtime.last_temp_c > 30) {
        return LED_COLOR_YELLOW;
    }
    if (rf->playdate_active) {
        return LED_COLOR_MAGENTA;
    }
    if (ble_connected) {
        return LED_COLOR_CYAN;
    }
    if (pet_runtime.display_mode == DISPLAY_MODE_PHOTO || pet_runtime.display_mode == DISPLAY_MODE_SLIDESHOW) {
        return LED_COLOR_BLUE;
    }
    return LED_COLOR_GREEN;
}

const char *pet_get_mood_caption_for(uint8_t stage, uint8_t mood, uint8_t playdate_active, uint8_t tracker_types, uint8_t tracker_stalking)
{
    if (playdate_active && mood != PET_MOOD_ALERT) {
        return "Playdate! +XP";
    }
    switch (mood) {
    case PET_MOOD_EATING:   return "Sniffing RF!";
    case PET_MOOD_SLEEPING: return "Zzz... Cozy";
    case PET_MOOD_STRESSED: return "Too Crowded!";
    case PET_MOOD_HUNGRY:   return "Feed me RF..";
    case PET_MOOD_COLD:     return "Brrr! Chilly";
    case PET_MOOD_HOT:      return "Too Warm! :P";
    case PET_MOOD_ALERT: {
        if (tracker_stalking > 0) {
            if (tracker_types == TRACKER_APPLE_FINDMY) return "Tag Follows!";
            if (tracker_types == TRACKER_TILE)         return "Tile Follows!";
            return "Tag Follows!";
        }
        if (tracker_types == TRACKER_APPLE_FINDMY) return "AirTag Near!";
        if (tracker_types == TRACKER_SAMSUNG)      return "SmartTag!";
        if (tracker_types == TRACKER_TILE)         return "Tile Near!";
        if (tracker_types == TRACKER_GOOGLE_FMD)   return "FMD Tag Near!";
        if (tracker_types == TRACKER_DULT)         return "DULT Tag!";
        return "Trackers Near!";
    }
    case PET_MOOD_HAPPY:
    default:
        return (stage == PET_STAGE_CYBER) ? "Cyber Purr~" : "Purring~";
    }
}

const char *pet_get_mood_caption(void)
{
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    return pet_get_mood_caption_for(pet_state.stage, pet_state.mood, rf->playdate_active, rf->tracker_types, rf->tracker_stalking);
}

const char *pet_get_env_label(uint8_t env_profile)
{
    switch (env_profile) {
    case ENV_HOME:     return "ENV:COZY HOME";
    case ENV_DESK:     return "ENV:CAFE/DESK";
    case ENV_TRANSIT:  return "ENV:CITY RUSH";
    case ENV_OUTDOORS: return "ENV:OUTDOORS";
    case ENV_QUIET:
    default:           return "ENV:QUIET RM";
    }
}

uint8_t pet_pack_telemetry(uint8_t *out20, uint32_t now_sec)
{
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    out20[0] = 0xC6;
    out20[1] = pet_runtime.display_mode;
    out20[2] = pet_state.stage;
    out20[3] = pet_state.mood;
    out20[4] = pet_state.hunger;
    out20[5] = pet_state.happiness;
    out20[6] = pet_state.energy;
    out20[7] = pet_state.stress;
    out20[8] = (uint8_t)pet_runtime.last_temp_c;
    out20[9] = pet_runtime.last_batt_pct;
    out20[10] = (rf->last_unique_devices > 255u) ? 255u : (uint8_t)rf->last_unique_devices;
    out20[11] = rf->overcrowded;
    out20[12] = rf_scanner_has_tracker_alert(now_sec) ? rf->tracker_count : 0;
    out20[13] = rf->tracker_types;
    out20[14] = (uint8_t)rf->tracker_best_rssi;
    out20[15] = (uint8_t)(pet_state.age_minutes >> 8);
    out20[16] = (uint8_t)(pet_state.age_minutes & 0xFF);
    out20[17] = (uint8_t)(pet_state.xp >> 8);
    out20[18] = (uint8_t)(pet_state.xp & 0xFF);
    out20[19] = pet_runtime.current_slide_idx;
    return 20;
}

uint8_t pet_pack_extended_telemetry(uint8_t *out20, uint32_t now_sec)
{
    (void)now_sec;
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    out20[0] = 0xC9;
    out20[1] = (rf->brand_apple > 255u) ? 255u : (uint8_t)rf->brand_apple;
    out20[2] = (rf->brand_samsung > 255u) ? 255u : (uint8_t)rf->brand_samsung;
    out20[3] = (rf->brand_google > 255u) ? 255u : (uint8_t)rf->brand_google;
    out20[4] = (rf->brand_other > 255u) ? 255u : (uint8_t)rf->brand_other;
    out20[5] = rf->crowd_limit;
    out20[6] = pet_state.refresh_interval_min;
    out20[7] = pet_state.led_mode;
    out20[8] = rf->tracker_stalking;
    out20[9] = rf->persist_monitored;
    out20[10] = (uint8_t)rf->peak_rssi;
    out20[11] = (uint8_t)(pet_state.total_rf_meals >> 8);
    out20[12] = (uint8_t)(pet_state.total_rf_meals & 0xFF);
    out20[13] = (uint8_t)(pet_state.nfc_taps >> 8);
    out20[14] = (uint8_t)(pet_state.nfc_taps & 0xFF);
    out20[15] = (uint8_t)(pet_state.tracker_alerts_total >> 8);
    out20[16] = (uint8_t)(pet_state.tracker_alerts_total & 0xFF);
    out20[17] = (uint8_t)(pet_runtime.last_batt_mv >> 8);
    out20[18] = (uint8_t)(pet_runtime.last_batt_mv & 0xFF);
    out20[19] = slideshow_cfg.count;
    return 20;
}

uint8_t pet_pack_name_telemetry(uint8_t *out20)
{
    memset(out20, 0, 20);
    out20[0] = 0xCA;
    uint8_t nlen = 0;
    while (nlen < 11 && pet_state.name[nlen] != '\0') {
        out20[1 + nlen] = (uint8_t)pet_state.name[nlen];
        nlen++;
    }
    return (uint8_t)(1 + nlen);
}

uint8_t pet_pack_radar_telemetry(uint8_t *out20)
{
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    uint8_t mac[6];
    uint8_t ttype = 0, tflags = 0;
    int8_t trssi = -100;
    uint8_t active = rf_scanner_get_primary_tracker(mac, &ttype, &trssi, &tflags);

    out20[0] = 0xCB;
    out20[1] = active;
    out20[2] = ttype;
    out20[3] = (uint8_t)trssi;
    out20[4] = tflags;
    memcpy(&out20[5], mac, 6);
    out20[11] = rf->env_profile;
    out20[12] = rf->repeat_pct;
    out20[13] = rf->playdate_active;
    out20[14] = rf->playdate_friend_stage;
    out20[15] = (uint8_t)rf->playdate_rssi;
    out20[16] = (uint8_t)(pet_state.playdates_total >> 8);
    out20[17] = (uint8_t)(pet_state.playdates_total & 0xFF);
    out20[18] = rf_scanner_get_trusted_count();
    out20[19] = rf->playdate_active ? rf->playdate_friend_mac[0] : 0;
    return 20;
}
