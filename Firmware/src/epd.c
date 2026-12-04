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

RAM uint8_t epd_model = 0; // 0 = Undetected, 1 = BW213, 2 = BWR213, 3 = BWR154, 4 = BW213ICE, 5 = BWR296
RAM uint8_t epd_update_state = 0;
RAM uint8_t epd_wait_update = 0;

static RAM uint32_t last_full_refresh_sec = 0;
static RAM uint32_t last_partial_refresh_sec = 0;
static RAM uint32_t last_red_hash = 0;
static RAM uint8_t has_drawn_once = 0;
static RAM uint8_t last_drawn_min = 100;
static RAM uint8_t last_rf_devs_drawn = 0xFF;
static RAM uint8_t anim_frame = 0;

RAM uint8_t epd_temperature_is_read = 0;
RAM uint8_t epd_temperature = 0;

uint8_t epd_buffer[epd_buffer_size];
uint8_t epd_temp[epd_buffer_size];            // OneBitDisplay virtual buffer & BLE red plane upload
uint8_t epd_red_buffer[epd_buffer_size];     // Non-retention .bss RED plane buffer for rendering/slideshows
OBDISP obd;
TIFFIMAGE tiff;

void set_EPD_model(uint8_t model_nr)
{
    epd_model = model_nr;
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

void FixBuffer(uint8_t *pSrc, uint8_t *pDst, uint16_t width, uint16_t height)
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

void FixBufferRed(uint8_t *pSrc, uint8_t *pDst, uint16_t width, uint16_t height)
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

void TIFFDraw(TIFFDRAW *pDraw)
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

void epd_display_tiff(uint8_t *pData, int iSize)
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

static uint32_t fnv1a_32(const uint8_t *buf, uint32_t len)
{
    uint32_t hash = 2166136261u;
    for (uint32_t i = 0; i < len; i++)
    {
        hash ^= buf[i];
        hash *= 16777619u;
    }
    return hash;
}

static void draw_tiny_sparkle(OBDISP *pOBD, int x, int y)
{
    obdDrawLine(pOBD, x - 2, y, x + 2, y, 1, 0);
    obdDrawLine(pOBD, x, y - 2, x, y + 2, 1, 0);
}

static void draw_tiny_z(OBDISP *pOBD, int x, int y)
{
    obdDrawLine(pOBD, x, y, x + 3, y, 1, 0);
    obdDrawLine(pOBD, x + 3, y, x, y + 3, 1, 0);
    obdDrawLine(pOBD, x, y + 3, x + 3, y + 3, 1, 0);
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
    int disp_temp = (int)(int8_t)temperature;
    if (disp_temp == 0 && pet_runtime.last_temp_c != 22)
    {
        disp_temp = (int)pet_runtime.last_temp_c;
    }

    uint8_t pose = select_cat_pose();
    uint8_t frame = anim_frame;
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

    // Left panel: Stage label + Animated Ambient Icons + Cat Sprite + Ground + Caption
    obdWriteString(&obd, 0, 4, 2, (char *)stage_str, FONT_6x8, 0, 0);

    if (pet_state.mood == PET_MOOD_EATING)
    {
        obdDrawSprite(&obd, (uint8_t *)icon_rf_10x8, 10, 8, 2, 82, (frame & 1) ? 14 : 17, 1);
        if (frame & 1)
        {
            draw_tiny_sparkle(&obd, 11, 44);
        }
    }
    else if (pet_state.mood == PET_MOOD_SLEEPING)
    {
        if (frame & 1)
        {
            obdDrawSprite(&obd, (uint8_t *)icon_zzz_8x10, 8, 10, 1, 79, 13, 1);
            draw_tiny_z(&obd, 11, 42);
        }
        else
        {
            obdDrawSprite(&obd, (uint8_t *)icon_zzz_8x10, 8, 10, 1, 84, 15, 1);
        }
    }
    else if (pet_state.mood == PET_MOOD_HAPPY)
    {
        // Keep clear of the RED heart at (84, 16) and cat sprite/scarf
        if (frame & 1)
        {
            draw_tiny_sparkle(&obd, 82, 36);
            obdSetPixel(&obd, 12, 48, 1, 0);
        }
        else
        {
            draw_tiny_sparkle(&obd, 12, 36);
            obdSetPixel(&obd, 82, 44, 1, 0);
        }
    }

    obdDrawSprite(&obd, (uint8_t *)cat_bw_sprites[pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 1);
    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 0);

    // Dynamic eye blink on frame 1 of 4
    if ((pose == CAT_POSE_HAPPY || pose == CAT_POSE_CYBER) && ((frame & 3) == 1))
    {
        obdRectangle(&obd, cat_x + 16, cat_y + 13, cat_x + 20, cat_y + 18, 1, 1);
        obdRectangle(&obd, cat_x + 30, cat_y + 13, cat_x + 34, cat_y + 18, 1, 1);
        obdSetPixel(&obd, cat_x + 16, cat_y + 17, 0, 0);
        obdSetPixel(&obd, cat_x + 17, cat_y + 16, 0, 0);
        obdSetPixel(&obd, cat_x + 18, cat_y + 15, 0, 0);
        obdSetPixel(&obd, cat_x + 19, cat_y + 16, 0, 0);
        obdSetPixel(&obd, cat_x + 20, cat_y + 17, 0, 0);
        obdSetPixel(&obd, cat_x + 30, cat_y + 17, 0, 0);
        obdSetPixel(&obd, cat_x + 31, cat_y + 16, 0, 0);
        obdSetPixel(&obd, cat_x + 32, cat_y + 15, 0, 0);
        obdSetPixel(&obd, cat_x + 33, cat_y + 16, 0, 0);
        obdSetPixel(&obd, cat_x + 34, cat_y + 17, 0, 0);
    }

    // Dynamic tail wag on frame 2 of 4 (strictly outside RED scarf area)
    if ((pose == CAT_POSE_HAPPY || pose == CAT_POSE_EATING || pose == CAT_POSE_CYBER) && ((frame & 3) == 2))
    {
        obdRectangle(&obd, cat_x + 42, cat_y + 26, cat_x + 47, cat_y + 39, 0, 1);
        obdDrawLine(&obd, cat_x + 43, cat_y + 39, cat_x + 48, cat_y + 27, 1, 0);
        obdDrawLine(&obd, cat_x + 44, cat_y + 39, cat_x + 49, cat_y + 27, 1, 0);
        obdDrawLine(&obd, cat_x + 45, cat_y + 39, cat_x + 50, cat_y + 28, 1, 0);
        obdRectangle(&obd, cat_x + 48, cat_y + 26, cat_x + 50, cat_y + 27, 1, 1);
    }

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

    // Automatically promote partial -> full if first draw or any RED pixel changed
    uint32_t red_hash = fnv1a_32(epd_red_buffer, epd_buffer_size);
    uint8_t use_full = (full_or_partial || !has_drawn_once || (red_hash != last_red_hash)) ? 1 : 0;

    EPD_Display(epd_buffer, epd_red_buffer, epd_buffer_size, use_full);

    has_drawn_once = 1;
    last_red_hash = red_hash;
    last_partial_refresh_sec = now_sec;
    if (use_full)
    {
        last_full_refresh_sec = now_sec;
    }
    last_drawn_min = (uint8_t)_time.tm_min;
    last_rf_devs_drawn = rf->last_unique_devices;
    anim_frame++;
}

void epd_display_char(uint8_t data)
{
    int i;
    for (i = 0; i < epd_buffer_size; i++)
    {
        epd_buffer[i] = data;
    }
    EPD_Display(epd_buffer, NULL, epd_buffer_size, 1);
}

void epd_clear(void)
{
    memset(epd_buffer, 0x00, epd_buffer_size);
    memset(epd_temp, 0x00, epd_buffer_size);
    memset(epd_red_buffer, 0x00, epd_buffer_size);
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

    case DISPLAY_MODE_TAMAGOTCHI:
    default:
    {
        uint32_t now_sec = get_unix_time();
        if (now_sec < last_full_refresh_sec)
            last_full_refresh_sec = now_sec;
        if (now_sec < last_partial_refresh_sec)
            last_partial_refresh_sec = now_sec;

        uint32_t full_interval_sec = (uint32_t)pet_state.refresh_interval_min * 60u;
        if (full_interval_sec < 300u)
            full_interval_sec = 300u;

        uint8_t do_full = (!has_drawn_once ||
                           pet_runtime.force_full_refresh ||
                           epd_wait_update ||
                           (now_sec - last_full_refresh_sec) >= full_interval_sec) ? 1 : 0;

        const rf_scan_stats_t *rf = rf_scanner_get_stats();
        uint8_t rf_changed = (rf->last_unique_devices != last_rf_devs_drawn) ? 1 : 0;
        uint8_t activity = (pet_runtime.need_display_refresh ||
                            rf->last_unique_devices > 0 ||
                            rf_changed ||
                            ble_get_connected() ||
                            rf_scanner_has_tracker_alert(now_sec) ||
                            pet_state.mood != PET_MOOD_SLEEPING) ? 1 : 0;

        uint8_t minute_changed = ((uint8_t)_time.tm_min != last_drawn_min) ? 1 : 0;
        uint8_t partial_due = (((now_sec - last_partial_refresh_sec) >= 30u && activity) ||
                               (rf_changed && (now_sec - last_partial_refresh_sec) >= 8u)) ? 1 : 0;

        if (do_full || pet_runtime.need_display_refresh || partial_due || minute_changed)
        {
            pet_runtime.need_display_refresh = 0;
            pet_runtime.rf_update_pending = 0;
            pet_runtime.force_full_refresh = 0;
            epd_wait_update = 0;
            epd_display_tamagotchi(_time, battery_mv, temperature, do_full);
        }
        else if (pet_runtime.rf_update_pending)
        {
            pet_runtime.rf_update_pending = 0;
        }
        break;
    }
    }
}

