#include <stdint.h>
#include "tl_common.h"
#include "etime.h"
#include "main.h"
#include "epd.h"
#include "epd_spi.h"
#include "epd_bw_213.h"
#include "epd_bwr_213.h"
#include "epd_bw_213_ice.h"
#include "epd_bwr_296.h"
#include "drivers.h"
#include "stack/ble/ble.h"

#include "battery.h"
#include "pet.h"
#include "rf_scanner.h"
#include "cat_sprites.h"

#include "OneBitDisplay.h"
#include "TIFF_G4.h"
extern const uint8_t ucMirror[];
#include "font_60.h"
#include "font16.h"
#include "font16zh.h"
#include "font30.h"

RAM uint8_t epd_model = 0; // 0 = Undetected, 1 = BW213, 2 = BWR213, 3 = BWR154, 4 = BW213ICE, 5 = BWR296
const char *epd_model_string[] = {"NC", "BW213", "BWR213", "BWR154", "213ICE", "BWR296"};
RAM uint8_t epd_update_state = 0;

RAM uint8_t epd_scene = 1;
RAM uint8_t epd_wait_update = 0;

RAM uint8_t hour_refresh = 100;
RAM uint8_t minute_refresh = 100;
static RAM uint8_t tama_last_min = 100;
static RAM uint8_t tama_min_elapsed = 0;

const char *BLE_conn_string[] = {"BLE 0", "BLE 1"};
RAM uint8_t epd_temperature_is_read = 0;
RAM uint8_t epd_temperature = 0;

RAM uint8_t epd_buffer[epd_buffer_size];
RAM uint8_t epd_temp[epd_buffer_size];       // OneBitDisplay virtual buffer & BLE red plane upload
uint8_t epd_red_buffer[epd_buffer_size];     // Non-retention .bss RED plane buffer for rendering/slideshows
OBDISP obd;
TIFFIMAGE tiff;

void set_EPD_model(uint8_t model_nr)
{
    epd_model = model_nr;
}

void set_EPD_scene(uint8_t scene)
{
    epd_scene = scene;
    set_EPD_wait_flush();
}

void set_EPD_wait_flush(void)
{
    epd_wait_update = 1;
}

_attribute_ram_code_ void EPD_detect_model(void)
{
    EPD_init();
    EPD_POWER_ON();

    WaitMs(10);
    gpio_write(EPD_RESET, 0);
    WaitMs(10);
    gpio_write(EPD_RESET, 1);
    WaitMs(10);

    if (EPD_BWR_296_detect())
    {
        epd_model = 5;
    }
    else if (EPD_BWR_213_detect())
    {
        epd_model = 2;
    }
    else if (EPD_BW_213_ice_detect())
    {
        epd_model = 4;
    }
    else
    {
        epd_model = 1;
    }
    epd_model = 2; // Force BWR213 for Stellar-M3N (250x122)
    EPD_POWER_OFF();
}

_attribute_ram_code_ uint8_t EPD_read_temp(void)
{
    if (epd_temperature_is_read)
        return epd_temperature;

    if (!epd_model)
        EPD_detect_model();

    EPD_init();
    EPD_POWER_ON();
    WaitMs(5);
    gpio_write(EPD_RESET, 0);
    WaitMs(10);
    gpio_write(EPD_RESET, 1);
    WaitMs(10);

    if (epd_model == 1)
        epd_temperature = EPD_BW_213_read_temp();
    else if (epd_model == 2)
        epd_temperature = EPD_BWR_213_read_temp();
    else if (epd_model == 4 || epd_model == 5)
        epd_temperature = EPD_BW_213_ice_read_temp();

    EPD_POWER_OFF();

    epd_temperature_is_read = 1;

    return epd_temperature;
}

uint8_t EPD_refresh_temp(void)
{
    epd_temperature_is_read = 0;
    return EPD_read_temp();
}

_attribute_ram_code_ void EPD_Display(unsigned char *image, unsigned char *red_image, int size, uint8_t full_or_partial)
{
    if (!epd_model)
        EPD_detect_model();

    EPD_init();
    EPD_POWER_ON();
    WaitMs(5);
    gpio_write(EPD_RESET, 0);
    WaitMs(10);
    gpio_write(EPD_RESET, 1);
    WaitMs(10);

    if (epd_model == 1)
        epd_temperature = EPD_BW_213_Display(image, size, full_or_partial);
    else if (epd_model == 2)
        epd_temperature = EPD_BWR_213_Display(image, red_image, size, full_or_partial);
    else if (epd_model == 4)
        epd_temperature = EPD_BW_213_ice_Display(image, size, full_or_partial);
    else if (epd_model == 5)
        epd_temperature = EPD_BWR_296_Display_BWR(image, red_image, size, full_or_partial);

    epd_temperature_is_read = 1;
    epd_update_state = 1;
}

_attribute_ram_code_ void epd_set_sleep(void)
{
    if (!epd_model)
        EPD_detect_model();

    if (epd_model == 1)
        EPD_BW_213_set_sleep();
    else if (epd_model == 2)
        EPD_BWR_213_set_sleep();
    else if (epd_model == 4 || epd_model == 5)
        EPD_BW_213_ice_set_sleep();

    EPD_POWER_OFF();
    epd_update_state = 0;
}

_attribute_ram_code_ uint8_t epd_state_handler(void)
{
    switch (epd_update_state)
    {
    case 0:
        break;
    case 1:
        if (epd_model == 1)
        {
            if (!EPD_IS_BUSY())
                epd_set_sleep();
        }
        else
        {
            if (EPD_IS_BUSY())
                epd_set_sleep();
        }
        break;
    }
    return epd_update_state;
}

_attribute_ram_code_ void FixBuffer(uint8_t *pSrc, uint8_t *pDst, uint16_t width, uint16_t height)
{
    int x, y;
    uint8_t *s, *d;
    for (y = 0; y < (height / 8); y++)
    {
        d = &pDst[y];
        s = &pSrc[y * width];
        for (x = 0; x < width; x++)
        {
            d[x * (height / 8)] = ~ucMirror[s[width - 1 - x]]; // 1=White, 0=Black
        }
    }
}

_attribute_ram_code_ void FixBufferRed(uint8_t *pSrc, uint8_t *pDst, uint16_t width, uint16_t height)
{
    int x, y;
    uint8_t *s, *d;
    for (y = 0; y < (height / 8); y++)
    {
        d = &pDst[y];
        s = &pSrc[y * width];
        for (x = 0; x < width; x++)
        {
            d[x * (height / 8)] = ucMirror[s[width - 1 - x]]; // 1=Red, 0=Transparent
        }
    }
}

_attribute_ram_code_ void TIFFDraw(TIFFDRAW *pDraw)
{
    uint8_t uc = 0, ucSrcMask, ucDstMask, *s, *d;
    int x, y;

    s = pDraw->pPixels;
    y = pDraw->y;
    d = &epd_buffer[(249 * 16) + (y / 8)];
    ucDstMask = 0x80 >> (y & 7);
    ucSrcMask = 0;
    for (x = 0; x < pDraw->iWidth; x++)
    {
        if (ucSrcMask == 0)
        {
            ucSrcMask = 0x80;
            uc = *s++;
        }
        if (!(uc & ucSrcMask))
        {
            d[-(x * 16)] &= ~ucDstMask;
        }
        ucSrcMask >>= 1;
    }
}

_attribute_ram_code_ void epd_display_tiff(uint8_t *pData, int iSize)
{
    epd_clear();
    TIFF_openRAW(&tiff, 250, 122, BITDIR_MSB_FIRST, pData, iSize, TIFFDraw);
    TIFF_setDrawParameters(&tiff, 65536, TIFF_PIXEL_1BPP, 0, 0, 250, 122, NULL);
    TIFF_decode(&tiff);
    TIFF_close(&tiff);
    EPD_Display(epd_buffer, NULL, epd_buffer_size, 1);
}

extern uint8_t mac_public[6];

static uint8_t select_cat_pose(void)
{
    switch (pet_state.mood)
    {
    case PET_MOOD_ALERT:
        return CAT_POSE_ALERT;
    case PET_MOOD_STRESSED:
        return CAT_POSE_STRESSED;
    case PET_MOOD_HUNGRY:
    case PET_MOOD_COLD:
    case PET_MOOD_HOT:
        return CAT_POSE_SAD;
    case PET_MOOD_EATING:
        return CAT_POSE_EATING;
    case PET_MOOD_SLEEPING:
        return CAT_POSE_SLEEPING;
    case PET_MOOD_HAPPY:
    default:
        return (pet_state.stage == PET_STAGE_CYBER) ? CAT_POSE_CYBER : CAT_POSE_HAPPY;
    }
}

static void draw_stat_bar(OBDISP *pOBD, int x, int y, int w, int h, uint8_t pct, uint8_t draw_outline, uint8_t draw_fill)
{
    if (draw_outline)
    {
        obdRectangle(pOBD, x, y, x + w - 1, y + h - 1, 1, 0);
    }
    if (draw_fill && pct > 0)
    {
        int inner_w = w - 4;
        int fill_w = (inner_w * (int)pct) / 100;
        if (fill_w < 1)
            fill_w = 1;
        if (fill_w > inner_w)
            fill_w = inner_w;
        obdRectangle(pOBD, x + 2, y + 2, x + 2 + fill_w - 1, y + h - 3, 1, 1);
    }
}

static void format_tracker_badge(char *out, const rf_scan_stats_t *rf)
{
    const char *tag = "TR";
    if (rf->tracker_types & TRACKER_APPLE_FINDMY)
        tag = "AT";
    else if (rf->tracker_types & TRACKER_TILE)
        tag = "TL";
    else if (rf->tracker_types & TRACKER_SAMSUNG)
        tag = "ST";
    else if (rf->tracker_types & TRACKER_GOOGLE_FMD)
        tag = "GF";

    uint8_t cnt = rf->tracker_count;
    if (cnt > 9)
        cnt = 9;
    int rssi = (int)rf->tracker_best_rssi;
    if (rssi < -99) rssi = -99;
    if (rssi > 0) rssi = 0;
    sprintf(out, "!%s%u %d", tag, (unsigned)cnt, rssi);
}

void epd_display_tamagotchi(struct date_time _time, uint16_t battery_mv, int16_t temperature, uint8_t full_or_partial)
{
    if (epd_update_state)
        return;

    if (!epd_model)
        EPD_detect_model();

    uint32_t now_sec = get_unix_time();
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    uint8_t tracker_alert = rf_scanner_has_tracker_alert(now_sec);
    uint8_t batt_pct = get_battery_level(battery_mv);
    int disp_temp = (int)pet_runtime.last_temp_c;
    if (temperature != 0 && pet_runtime.last_temp_c == 22)
    {
        disp_temp = (int)(int8_t)EPD_read_temp();
    }

    uint8_t pose = select_cat_pose();
    const int cat_x = 21;
    const int cat_y = 30;
    const char *stage_str = (pet_state.stage == PET_STAGE_CYBER) ? "CYBER"
                          : (pet_state.stage == PET_STAGE_CAT)   ? "CAT"
                                                                 : "KITTEN";

    char line_buf[48];

    // =========================================================================
    // PASS 1: Black/White plane -> epd_buffer
    // =========================================================================
    memset(epd_buffer, 0x00, epd_buffer_size);
    memset(epd_red_buffer, 0x00, epd_buffer_size);
    obdCreateVirtualDisplay(&obd, epd_width, epd_height, epd_temp);
    obdFill(&obd, 0, 0);

    // Top bar: Time, Temp, Battery, BLE indicator
    sprintf(line_buf, "%02d:%02d %dC %u%%", _time.tm_hour, _time.tm_min, disp_temp, (unsigned)batt_pct);
    obdWriteString(&obd, 0, 2, 0, line_buf, FONT_6x8, 0, 0);

    if (ble_get_connected())
    {
        obdWriteString(&obd, 0, 108, 0, "*BLE", FONT_6x8, 0, 0);
    }

    if (!tracker_alert)
    {
        sprintf(line_buf, "S24_%02X%02X", mac_public[1], mac_public[0]);
        obdWriteString(&obd, 0, 198, 0, line_buf, FONT_6x8, 0, 0);
    }

    // Header divider + center vertical divider
    obdDrawLine(&obd, 0, 11, 249, 11, 1, 0);
    obdDrawLine(&obd, 99, 11, 99, 121, 1, 0);

    // Left panel: Stage label + Black Cat body + clear Red Scarf bits + Ground + Caption
    obdWriteString(&obd, 0, 4, 2, (char *)stage_str, FONT_6x8, 0, 0);

    if (pet_state.mood == PET_MOOD_EATING)
    {
        obdDrawSprite(&obd, (uint8_t *)icon_rf_10x8, 10, 8, 2, 82, 16, 1);
    }
    else if (pet_state.mood == PET_MOOD_SLEEPING)
    {
        obdDrawSprite(&obd, (uint8_t *)icon_zzz_8x10, 8, 10, 1, 84, 15, 1);
    }

    obdDrawSprite(&obd, (uint8_t *)cat_bw_sprites[pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 1);
    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 0);

    obdDrawLine(&obd, 6, 85, 92, 85, 1, 0);
    obdWriteString(&obd, 0, 4, 12, (char *)pet_get_mood_caption(), FONT_6x8, 0, 0);
    sprintf(line_buf, "RF:%u NFC:%u", (unsigned)pet_state.total_rf_meals, (unsigned)pet_state.nfc_taps);
    obdWriteString(&obd, 0, 4, 14, line_buf, FONT_6x8, 0, 0);

    // Right panel: Pet name, age, stat bars, RF crowd & temp summary
    uint32_t mins = pet_state.age_minutes;
    if (mins < 60)
    {
        sprintf(line_buf, "AGE:%um", (unsigned)mins);
    }
    else if (mins < 1440)
    {
        sprintf(line_buf, "AGE:%uh%um", (unsigned)(mins / 60), (unsigned)(mins % 60));
    }
    else
    {
        sprintf(line_buf, "AGE:%ud%uh", (unsigned)(mins / 1440), (unsigned)((mins % 1440) / 60));
    }
    obdWriteString(&obd, 0, 105, 2, (char *)pet_state.name, FONT_6x8, 0, 0);
    obdWriteString(&obd, 0, 178, 2, line_buf, FONT_6x8, 0, 0);
    obdDrawLine(&obd, 103, 26, 247, 26, 1, 0);

    // Stat bars (outline always in BW; low hunger/happiness bars fill in RED instead)
    obdWriteString(&obd, 0, 105, 4, "FOOD", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 136, 32, 82, 8, pet_state.hunger, 1, (pet_state.hunger >= 25) ? 1 : 0);
    sprintf(line_buf, "%3u%%", (unsigned)pet_state.hunger);
    obdWriteString(&obd, 0, 222, 4, line_buf, FONT_6x8, 0, 0);

    obdWriteString(&obd, 0, 105, 6, "JOY ", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 136, 48, 82, 8, pet_state.happiness, 1, (pet_state.happiness >= 25) ? 1 : 0);
    sprintf(line_buf, "%3u%%", (unsigned)pet_state.happiness);
    obdWriteString(&obd, 0, 222, 6, line_buf, FONT_6x8, 0, 0);

    obdWriteString(&obd, 0, 105, 8, "ENGY", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 136, 64, 82, 8, pet_state.energy, 1, (pet_state.energy >= 20) ? 1 : 0);
    sprintf(line_buf, "%3u%%", (unsigned)pet_state.energy);
    obdWriteString(&obd, 0, 222, 8, line_buf, FONT_6x8, 0, 0);

    obdDrawLine(&obd, 103, 76, 247, 76, 1, 0);

    sprintf(line_buf, "DEV:%u/%u", (unsigned)rf->last_unique_devices, (unsigned)rf->crowd_limit);
    obdWriteString(&obd, 0, 105, 10, line_buf, FONT_6x8, 0, 0);
    if (!rf->overcrowded)
    {
        sprintf(line_buf, "STRS:%u%%", (unsigned)pet_state.stress);
        obdWriteString(&obd, 0, 182, 10, line_buf, FONT_6x8, 0, 0);
    }

    const char *temp_zone = (disp_temp < 15) ? "CHILLY"
                          : (disp_temp > 30) ? "WARM"
                                             : "COZY";
    sprintf(line_buf, "TEMP:%dC %s", disp_temp, temp_zone);
    obdWriteString(&obd, 0, 105, 12, line_buf, FONT_6x8, 0, 0);

    sprintf(line_buf, "XP:%u  RSSI:%d", (unsigned)pet_state.xp, (int)rf->peak_rssi);
    obdWriteString(&obd, 0, 105, 14, line_buf, FONT_6x8, 0, 0);

    FixBuffer(epd_temp, epd_buffer, epd_width, epd_height);

    // =========================================================================
    // PASS 2: RED plane -> epd_red_buffer
    // =========================================================================
    obdFill(&obd, 0, 0);

    // Red Scarf & cyber collar accents
    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 1);

    // Mood status icons in RED
    if (pet_state.mood == PET_MOOD_HAPPY)
    {
        obdDrawSprite(&obd, (uint8_t *)icon_heart_8x8, 8, 8, 1, 84, 16, 1);
    }
    else if (pet_state.mood == PET_MOOD_STRESSED || pet_state.mood == PET_MOOD_ALERT)
    {
        obdDrawSprite(&obd, (uint8_t *)icon_stress_8x8, 8, 8, 1, 84, 16, 1);
    }

    // Critical stat bars filled in RED
    if (pet_state.hunger < 25)
    {
        draw_stat_bar(&obd, 136, 32, 82, 8, pet_state.hunger, 0, 1);
    }
    if (pet_state.happiness < 25)
    {
        draw_stat_bar(&obd, 136, 48, 82, 8, pet_state.happiness, 0, 1);
    }
    if (pet_state.energy < 20)
    {
        draw_stat_bar(&obd, 136, 64, 82, 8, pet_state.energy, 0, 1);
    }

    // Overcrowded RF red badge
    if (rf->overcrowded)
    {
        obdWriteString(&obd, 0, 186, 10, "CROWD!", FONT_6x8, 1, 0);
    }

    // Small, unobtrusive RED tracker warning badge in top-right (~62x9px)
    if (tracker_alert)
    {
        char tbadge[16];
        format_tracker_badge(tbadge, rf);
        obdDrawSprite(&obd, (uint8_t *)icon_tracker_9x9, 9, 9, 2, 184, 0, 1);
        obdWriteString(&obd, 0, 195, 0, tbadge, FONT_6x8, 1, 0);
    }

    FixBufferRed(epd_temp, epd_red_buffer, epd_width, epd_height);

    EPD_Display(epd_buffer, epd_red_buffer, epd_buffer_size, full_or_partial);
}

_attribute_ram_code_ void epd_display(struct date_time _time, uint16_t battery_mv, int16_t temperature, uint8_t full_or_partial)
{
    uint8_t battery_level;

    if (epd_update_state)
        return;

    if (!epd_model)
    {
        EPD_detect_model();
    }
    uint16_t resolution_w = 250;
    uint16_t resolution_h = 128;
    if (epd_model == 3)
    {
        resolution_w = 200;
        resolution_h = 200;
    }
    else if (epd_model == 4)
    {
        resolution_w = 212;
        resolution_h = 104;
    }
    else if (epd_model == 5)
    {
        resolution_w = 296;
        resolution_h = 128;
    }

    epd_clear();

    obdCreateVirtualDisplay(&obd, resolution_w, resolution_h, epd_temp);
    obdFill(&obd, 0, 0);

    char buff[100];
    battery_level = get_battery_level(battery_mv);
    sprintf(buff, "S24_%02X%02X%02X %s", mac_public[2], mac_public[1], mac_public[0], epd_model_string[epd_model]);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 2, 16, (char *)buff, 1);
    sprintf(buff, "%s", BLE_conn_string[ble_get_connected()]);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 200, 16, (char *)buff, 1);
    sprintf(buff, "%02d:%02d", _time.tm_hour, _time.tm_min);
    obdWriteStringCustom(&obd, (GFXfont *)&DSEG14_Classic_Mini_Regular_40, 52, 63, (char *)buff, 1);
    sprintf(buff, "---%d'C---", (int)(int8_t)EPD_read_temp());
    obdWriteStringCustom(&obd, (GFXfont *)&Special_Elite_Regular_30, 25, 94, (char *)buff, 1);
    sprintf(buff, "Battery %dmV  %d%%", battery_mv, battery_level);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 10, 117, (char *)buff, 1);
    FixBuffer(epd_temp, epd_buffer, resolution_w, resolution_h);
    EPD_Display(epd_buffer, NULL, resolution_w * resolution_h / 8, full_or_partial);
}

_attribute_ram_code_ void epd_display_char(uint8_t data)
{
    int i;
    for (i = 0; i < epd_buffer_size; i++)
    {
        epd_buffer[i] = data;
    }
    EPD_Display(epd_buffer, NULL, epd_buffer_size, 1);
}

_attribute_ram_code_ void epd_clear(void)
{
    memset(epd_buffer, 0x00, epd_buffer_size);
    memset(epd_temp, 0x00, epd_buffer_size);
    memset(epd_red_buffer, 0x00, epd_buffer_size);
}

void update_time_scene(struct date_time _time, uint16_t battery_mv, int16_t temperature, void (*scene)(struct date_time, uint16_t, int16_t, uint8_t))
{
    if (epd_update_state)
        return;

    if (!epd_model)
    {
        EPD_detect_model();
    }

    if (epd_wait_update)
    {
        scene(_time, battery_mv, temperature, 1);
        epd_wait_update = 0;
    }
    else if (_time.tm_min != minute_refresh)
    {
        minute_refresh = _time.tm_min;
        if (_time.tm_hour != hour_refresh)
        {
            hour_refresh = _time.tm_hour;
            scene(_time, battery_mv, temperature, 1);
        }
        else
        {
            scene(_time, battery_mv, temperature, 0);
        }
    }
}

void epd_update(struct date_time _time, uint16_t battery_mv, int16_t temperature)
{
    if (epd_update_state)
        return;

    switch (pet_runtime.display_mode)
    {
    case DISPLAY_MODE_PHOTO:
        // Stay on uploaded photo until timer expires or manual return
        break;

    case DISPLAY_MODE_SLIDESHOW:
        if (pet_runtime.need_display_refresh)
        {
            pet_runtime.need_display_refresh = 0;
            if (pet_load_photo_slot(pet_runtime.current_slide_idx, epd_buffer, epd_red_buffer))
            {
                EPD_Display(epd_buffer, epd_red_buffer, epd_buffer_size, 1);
            }
        }
        break;

    case DISPLAY_MODE_CLASSIC_CLOCK:
        if (pet_runtime.need_display_refresh)
        {
            pet_runtime.need_display_refresh = 0;
            epd_wait_update = 1;
        }
        if (epd_scene == 2)
        {
            update_time_scene(_time, battery_mv, temperature, epd_display_time_with_date);
        }
        else
        {
            update_time_scene(_time, battery_mv, temperature, epd_display);
        }
        break;

    case DISPLAY_MODE_TAMAGOTCHI:
    default:
        if (pet_runtime.need_display_refresh || epd_wait_update)
        {
            pet_runtime.need_display_refresh = 0;
            epd_wait_update = 0;
            tama_last_min = (uint8_t)_time.tm_min;
            tama_min_elapsed = 0;
            epd_display_tamagotchi(_time, battery_mv, temperature, 1);
        }
        else if ((uint8_t)_time.tm_min != tama_last_min)
        {
            tama_last_min = (uint8_t)_time.tm_min;
            tama_min_elapsed++;
            if (tama_min_elapsed >= pet_state.refresh_interval_min)
            {
                tama_min_elapsed = 0;
                epd_display_tamagotchi(_time, battery_mv, temperature, 1);
            }
        }
        break;
    }
}

void epd_display_time_with_date(struct date_time _time, uint16_t battery_mv, int16_t temperature, uint8_t full_or_partial)
{
    uint16_t battery_level;

    epd_clear();

    obdCreateVirtualDisplay(&obd, epd_width, epd_height, epd_temp);
    obdFill(&obd, 0, 0);

    char buff[100];
    battery_level = get_battery_level(battery_mv);

    sprintf(buff, "S24_%02X%02X%02X", mac_public[2], mac_public[1], mac_public[0]);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 2, 17, (char *)buff, 1);

    if (ble_get_connected())
    {
        sprintf(buff, "78%s", "234");
    }
    else
    {
        sprintf(buff, "78%s", "56");
    }

    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16_zh, 110, 20, (char *)buff, 1);

    obdRectangle(&obd, 206, 9, 209, 13, 1, 1);
    obdRectangle(&obd, 209, 2, 248, 21, 1, 1);

    sprintf(buff, "%d", battery_level);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 213, 17, (char *)buff, 0);

    obdRectangle(&obd, 0, 24, 249, 26, 1, 1);

    sprintf(buff, "%02d:%02d", _time.tm_hour, _time.tm_min);
    obdWriteStringCustom(&obd, (GFXfont *)&DSEG14_Classic_Mini_Regular_40, 12, 82, (char *)buff, 1);

    sprintf(buff, "%d'C", (int)(int8_t)EPD_read_temp());
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 182, 50, (char *)buff, 1);

    obdRectangle(&obd, 174, 60, 249, 62, 1, 1);

    sprintf(buff, "%dmV", battery_mv);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 178, 84, (char *)buff, 1);

    obdRectangle(&obd, 172, 26, 174, 96, 1, 1);
    obdRectangle(&obd, 0, 95, 249, 97, 1, 1);

    sprintf(buff, "%d-%02d-%02d", _time.tm_year, _time.tm_month, _time.tm_day);
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16, 4, 117, (char *)buff, 1);

    if (_time.tm_week == 7)
    {
        sprintf(buff, "9:%c", _time.tm_week + 0x20 + 6);
    }
    else
    {
        sprintf(buff, "9:%c", _time.tm_week + 0x20);
    }
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16_zh, 104, 118, (char *)buff, 1);

    if (_time.tm_hour > 7 && _time.tm_hour < 20)
    {
        sprintf(buff, "%s", "EFGH");
    }
    else
    {
        sprintf(buff, "%s", "ABCD");
    }
    obdWriteStringCustom(&obd, (GFXfont *)&Dialog_plain_16_zh, 176, 118, (char *)buff, 1);

    FixBuffer(epd_temp, epd_buffer, epd_width, epd_height);

    EPD_Display(epd_buffer, NULL, epd_width * epd_height / 8, full_or_partial);
}
