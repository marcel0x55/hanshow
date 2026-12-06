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

static void format_tracker_type_label(char *out, uint8_t tracker_types, uint8_t stalking)
{
    uint8_t multi = (tracker_types & (tracker_types - 1)) ? 1 : 0;
    const char *label = "TRACKER";

    if (stalking && multi)
        label = "FOLLOW!";
    else if (stalking && (tracker_types & TRACKER_APPLE_FINDMY))
        label = "AIRTAG*";
    else if (stalking && (tracker_types & TRACKER_TILE))
        label = "TILE*";
    else if (stalking && (tracker_types & TRACKER_SAMSUNG))
        label = "SMRTAG*";
    else if (multi)
        label = "MULTI";
    else if (tracker_types & TRACKER_APPLE_FINDMY)
        label = "AIRTAG";
    else if (tracker_types & TRACKER_SAMSUNG)
        label = "SMARTAG";
    else if (tracker_types & TRACKER_TILE)
        label = "TILE";
    else if (tracker_types & TRACKER_GOOGLE_FMD)
        label = "G-FMD";
    else if (tracker_types & TRACKER_DULT)
        label = "DULT";

    strcpy(out, label);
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
    obdDrawLine(pOBD, x, y, x + 4, y, 1, 0);
    obdDrawLine(pOBD, x + 4, y, x, y + 4, 1, 0);
    obdDrawLine(pOBD, x, y + 4, x + 4, y + 4, 1, 0);
}

static void draw_music_note(OBDISP *pOBD, int x, int y)
{
    obdRectangle(pOBD, x, y + 4, x + 2, y + 6, 1, 1);
    obdDrawLine(pOBD, x + 2, y, x + 2, y + 5, 1, 0);
    obdDrawLine(pOBD, x + 2, y, x + 5, y + 1, 1, 0);
    obdDrawLine(pOBD, x + 2, y + 1, x + 5, y + 2, 1, 0);
}

static void draw_snowflake(OBDISP *pOBD, int cx, int cy)
{
    obdDrawLine(pOBD, cx - 3, cy, cx + 3, cy, 1, 0);
    obdDrawLine(pOBD, cx, cy - 3, cx, cy + 3, 1, 0);
    obdDrawLine(pOBD, cx - 2, cy - 2, cx + 2, cy + 2, 1, 0);
    obdDrawLine(pOBD, cx - 2, cy + 2, cx + 2, cy - 2, 1, 0);
    obdSetPixel(pOBD, cx, cy, 0, 0);
}

static void draw_sun_prop(OBDISP *pOBD, int cx, int cy, uint8_t frame, int temp_c)
{
    // 5x5 rounded sun core
    obdRectangle(pOBD, cx - 2, cy - 1, cx + 2, cy + 1, 1, 1);
    obdDrawLine(pOBD, cx - 1, cy - 2, cx + 1, cy - 2, 1, 0);
    obdDrawLine(pOBD, cx - 1, cy + 2, cx + 1, cy + 2, 1, 0);
    if ((frame & 1) == 0)
    {
        // Cardinal rays (longer when hot)
        int len = (temp_c > 30 && (frame & 2)) ? 6 : 5;
        obdDrawLine(pOBD, cx, cy - len, cx, cy - 4, 1, 0);
        obdDrawLine(pOBD, cx, cy + 4, cx, cy + len, 1, 0);
        obdDrawLine(pOBD, cx - len, cy, cx - 4, cy, 1, 0);
        obdDrawLine(pOBD, cx + 4, cy, cx + len, cy, 1, 0);
    }
    else
    {
        // Diagonal rays + faint shimmer dots on alternate beat
        obdDrawLine(pOBD, cx - 4, cy - 4, cx - 3, cy - 3, 1, 0);
        obdDrawLine(pOBD, cx + 3, cy - 3, cx + 4, cy - 4, 1, 0);
        obdDrawLine(pOBD, cx - 4, cy + 4, cx - 3, cy + 3, 1, 0);
        obdDrawLine(pOBD, cx + 3, cy + 3, cx + 4, cy + 4, 1, 0);
        if (frame & 2)
        {
            obdSetPixel(pOBD, cx, cy - 5, 1, 0);
            obdSetPixel(pOBD, cx, cy + 5, 1, 0);
        }
    }
}

static void draw_cloud_prop(OBDISP *pOBD, int x, int y)
{
    obdDrawLine(pOBD, x + 2, y + 5, x + 13, y + 5, 1, 0);
    obdDrawLine(pOBD, x + 1, y + 4, x + 14, y + 4, 1, 0);
    obdRectangle(pOBD, x + 2, y + 2, x + 6, y + 4, 1, 1);
    obdRectangle(pOBD, x + 5, y, x + 10, y + 4, 1, 1);
    obdRectangle(pOBD, x + 10, y + 2, x + 13, y + 4, 1, 1);
    // Hollow interior for crisp e-ink silhouette
    obdDrawLine(pOBD, x + 3, y + 4, x + 12, y + 4, 0, 0);
    obdDrawLine(pOBD, x + 6, y + 2, x + 9, y + 2, 0, 0);
    obdDrawLine(pOBD, x + 6, y + 3, x + 10, y + 3, 0, 0);
}

static void draw_moon_prop(OBDISP *pOBD, int cx, int cy, uint8_t frame)
{
    // Crescent moon
    obdRectangle(pOBD, cx - 3, cy - 3, cx + 2, cy + 3, 1, 1);
    obdSetPixel(pOBD, cx - 3, cy - 3, 0, 0);
    obdSetPixel(pOBD, cx - 3, cy + 3, 0, 0);
    obdSetPixel(pOBD, cx + 2, cy - 3, 0, 0);
    obdSetPixel(pOBD, cx + 2, cy + 3, 0, 0);
    // Carve inner shadow on upper-right to form crisp crescent
    obdRectangle(pOBD, cx - 1, cy - 3, cx + 3, cy + 1, 0, 1);
    obdSetPixel(pOBD, cx - 1, cy - 3, 1, 0);
    obdSetPixel(pOBD, cx - 1, cy + 2, 1, 0);

    // 4-phase twinkling stars & occasional shooting star
    uint8_t mph = frame & 3;
    if (mph == 0)
    {
        draw_tiny_sparkle(pOBD, cx - 3, cy + 15);
        obdSetPixel(pOBD, cx + 4, cy + 10, 1, 0);
    }
    else if (mph == 1)
    {
        draw_tiny_sparkle(pOBD, cx + 3, cy + 11);
        obdSetPixel(pOBD, cx - 4, cy + 18, 1, 0);
    }
    else if (mph == 2)
    {
        // Mini shooting star streak
        obdDrawLine(pOBD, cx - 4, cy + 12, cx + 2, cy + 16, 1, 0);
        obdSetPixel(pOBD, cx + 3, cy + 16, 1, 0);
        obdSetPixel(pOBD, cx - 2, cy + 9, 1, 0);
    }
    else
    {
        draw_tiny_sparkle(pOBD, cx + 1, cy + 17);
        obdSetPixel(pOBD, cx - 4, cy + 10, 1, 0);
    }
}

static void draw_scene_and_weather_props(OBDISP *pOBD, uint8_t hour, int temp_c, uint8_t mood, uint8_t frame)
{
    uint8_t is_night = (hour >= 21 || hour < 6) ? 1 : 0;

    // 1. Left Sky Column (x = 4..18, y = 29..58)
    if (is_night)
    {
        draw_moon_prop(pOBD, 10, 35, frame);
    }
    else
    {
        draw_sun_prop(pOBD, 11, 36, frame, temp_c);
    }

    // 2. Top-Mid Sky Slot (x = 42..76, y = 13..26 - strictly clear of stage label & mood icon)
    if (mood == PET_MOOD_EATING)
    {
        int rf_y = (frame & 1) ? 14 : 17;
        obdDrawSprite(pOBD, (uint8_t *)icon_rf_10x8, 10, 8, 2, 56, rf_y, 1);
        if (frame & 1)
        {
            draw_tiny_sparkle(pOBD, 48, 21);
            draw_tiny_sparkle(pOBD, 71, 17);
        }
        else
        {
            obdDrawLine(pOBD, 49, 17, 49, 20, 1, 0);
            obdDrawLine(pOBD, 70, 18, 70, 21, 1, 0);
        }
    }
    else if (mood == PET_MOOD_SLEEPING)
    {
        uint8_t zph = frame & 3;
        if (zph == 0 || zph == 2)
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_zzz_8x10, 8, 10, 1, 63, 13, 1);
            draw_tiny_z(pOBD, 50, 20);
        }
        else if (zph == 1)
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_zzz_8x10, 8, 10, 1, 56, 15, 1);
            draw_tiny_z(pOBD, 68, 14);
        }
        else
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_zzz_8x10, 8, 10, 1, 51, 13, 1);
            draw_tiny_z(pOBD, 64, 19);
        }
    }
    else if (mood == PET_MOOD_ALERT)
    {
        // Pulsing radar / warning arcs above cat
        int cx = 60, cy = 19;
        obdDrawLine(pOBD, cx, cy - 4, cx, cy + 1, 1, 0);
        obdSetPixel(pOBD, cx, cy + 3, 1, 0);
        if (frame & 1)
        {
            obdDrawLine(pOBD, cx - 5, cy - 3, cx - 5, cy + 2, 1, 0);
            obdDrawLine(pOBD, cx + 5, cy - 3, cx + 5, cy + 2, 1, 0);
            obdDrawLine(pOBD, cx - 9, cy - 4, cx - 9, cy + 3, 1, 0);
            obdDrawLine(pOBD, cx + 9, cy - 4, cx + 9, cy + 3, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, cx - 3, cy - 2, cx - 3, cy + 1, 1, 0);
            obdDrawLine(pOBD, cx + 3, cy - 2, cx + 3, cy + 1, 1, 0);
        }
    }
    else if (mood == PET_MOOD_STRESSED)
    {
        // Jittering stress shock lines
        int off = (frame & 1) ? 2 : 0;
        obdDrawLine(pOBD, 48 + off, 15, 52 + off, 19, 1, 0);
        obdDrawLine(pOBD, 52 + off, 19, 49 + off, 23, 1, 0);
        obdDrawLine(pOBD, 69 - off, 15, 65 - off, 19, 1, 0);
        obdDrawLine(pOBD, 65 - off, 19, 68 - off, 23, 1, 0);
        if (frame & 2)
        {
            draw_tiny_sparkle(pOBD, 59, 17);
        }
    }
    else if (is_night)
    {
        uint8_t sph = frame & 3;
        if (sph == 0)
        {
            draw_tiny_sparkle(pOBD, 50, 18);
            draw_tiny_sparkle(pOBD, 68, 16);
        }
        else if (sph == 1)
        {
            draw_tiny_sparkle(pOBD, 58, 15);
            obdSetPixel(pOBD, 48, 21, 1, 0);
            obdSetPixel(pOBD, 70, 20, 1, 0);
        }
        else if (sph == 2)
        {
            draw_tiny_sparkle(pOBD, 65, 19);
            obdSetPixel(pOBD, 52, 16, 1, 0);
            obdSetPixel(pOBD, 74, 15, 1, 0);
        }
        else
        {
            draw_tiny_sparkle(pOBD, 48, 15);
            draw_tiny_sparkle(pOBD, 62, 21);
        }
        // Drifting firefly in warm/cozy nights or frost crystal when cold
        if (temp_c < 15)
        {
            obdSetPixel(pOBD, 54 + (sph * 3), 23, 1, 0);
            obdSetPixel(pOBD, 72 - (sph * 2), 24, 1, 0);
        }
        else
        {
            int ffx = 55 + ((sph & 1) ? 4 : -2);
            int ffy = 22 + ((sph & 2) ? 0 : 2);
            obdRectangle(pOBD, ffx, ffy, ffx + 1, ffy + 1, 1, 1);
        }
    }
    else if (temp_c < 15)
    {
        // Chilly daytime: drifting snow cloud + falling snow flurries above cat
        static const int8_t snow_cx[4] = {46, 51, 56, 51};
        int cx = snow_cx[frame & 3];
        draw_cloud_prop(pOBD, cx, 14);
        if (frame & 1)
        {
            obdSetPixel(pOBD, cx + 3, 22, 1, 0);
            obdSetPixel(pOBD, cx + 9, 24, 1, 0);
            obdSetPixel(pOBD, cx + 13, 21, 1, 0);
        }
        else
        {
            obdSetPixel(pOBD, cx + 5, 24, 1, 0);
            obdSetPixel(pOBD, cx + 11, 22, 1, 0);
            obdSetPixel(pOBD, cx + 2, 25, 1, 0);
        }
    }
    else if (temp_c > 30)
    {
        // Hot daytime: shimmering heat mirage waves across sky
        int hph = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 46, 17 + hph, 51, 17 - hph, 1, 0);
        obdDrawLine(pOBD, 51, 17 - hph, 56, 17 + hph, 1, 0);
        obdDrawLine(pOBD, 61, 21 - hph, 66, 21 + hph, 1, 0);
        obdDrawLine(pOBD, 66, 21 + hph, 71, 21 - hph, 1, 0);
        if (frame & 2)
        {
            draw_tiny_sparkle(pOBD, 59, 15);
        }
    }
    else
    {
        static const int8_t cloud_xs[4] = {45, 50, 56, 50};
        draw_cloud_prop(pOBD, cloud_xs[frame & 3], 15);
        // Fluttering tiny bird / butterfly in cozy daytime
        int bx = (frame & 1) ? 72 : 42;
        int by = (frame & 2) ? 16 : 19;
        if (frame & 1)
        {
            obdDrawLine(pOBD, bx - 2, by - 1, bx, by + 1, 1, 0);
            obdDrawLine(pOBD, bx, by + 1, bx + 2, by - 1, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, bx - 2, by + 1, bx, by, 1, 0);
            obdDrawLine(pOBD, bx, by, bx + 2, by + 1, 1, 0);
        }
    }

    // 3. Right Temperature / Weather Props (x = 77..95, y = 30..84, safely below mood icon at y=15..23)
    if (temp_c < 15)
    {
        // Chilly: falling snowflakes + cute animated waving mini snowman on floor y=84
        uint8_t sph = frame & 3;
        draw_snowflake(pOBD, (sph & 1) ? 84 : 89, 32 + (sph * 3));
        draw_snowflake(pOBD, (sph & 2) ? 81 : 88, 48 + ((sph & 1) ? 4 : 0));

        // Mini snowman (x=83..91, y=67..84)
        int sx = 87;
        // Snowman body + head
        obdRectangle(pOBD, sx - 3, 77, sx + 3, 83, 1, 1);
        obdDrawLine(pOBD, sx - 2, 76, sx + 2, 76, 1, 0);
        obdRectangle(pOBD, sx - 2, 71, sx + 2, 75, 1, 1);
        // White belly/face highlights + eyes
        obdRectangle(pOBD, sx - 2, 78, sx + 2, 82, 0, 1);
        obdRectangle(pOBD, sx - 1, 72, sx + 1, 74, 0, 1);
        obdSetPixel(pOBD, sx - 1, 72, 1, 0);
        obdSetPixel(pOBD, sx + 1, 72, 1, 0);
        obdSetPixel(pOBD, sx, 74, 1, 0);
        // Tiny top hat
        obdDrawLine(pOBD, sx - 3, 70, sx + 3, 70, 1, 0);
        obdRectangle(pOBD, sx - 2, 67, sx + 2, 69, 1, 1);
        // Waving stick arms
        if (frame & 1)
        {
            obdDrawLine(pOBD, sx - 6, 74, sx - 3, 77, 1, 0);
            obdDrawLine(pOBD, sx + 3, 77, sx + 6, 74, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, sx - 6, 78, sx - 3, 77, 1, 0);
            obdDrawLine(pOBD, sx + 3, 77, sx + 6, 78, 1, 0);
        }
    }
    else if (temp_c > 30)
    {
        // Warm/Hot: rising heat waves + spinning desk fan + cooling breeze lines blowing left
        int woff = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 82 + woff, 34, 84 - woff, 37, 1, 0);
        obdDrawLine(pOBD, 84 - woff, 37, 82 + woff, 40, 1, 0);
        obdDrawLine(pOBD, 89 - woff, 36, 91 + woff, 39, 1, 0);
        obdDrawLine(pOBD, 91 + woff, 39, 89 - woff, 42, 1, 0);

        // Mini desk fan
        int fx = 87, fy = 71;
        obdDrawLine(pOBD, fx, fy + 4, fx, 83, 1, 0);
        obdDrawLine(pOBD, fx - 3, 84, fx + 3, 84, 1, 0);
        obdRectangle(pOBD, fx - 1, fy - 1, fx + 1, fy + 1, 1, 1);
        if (frame & 1)
        {
            obdDrawLine(pOBD, fx - 5, fy, fx + 5, fy, 1, 0);
            obdDrawLine(pOBD, fx, fy - 5, fx, fy + 5, 1, 0);
            // Animated cooling wind streaks toward cat
            obdDrawLine(pOBD, 75, 67, 79, 67, 1, 0);
            obdDrawLine(pOBD, 73, 71, 78, 71, 1, 0);
            obdDrawLine(pOBD, 76, 75, 79, 75, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, fx - 4, fy - 4, fx + 4, fy + 4, 1, 0);
            obdDrawLine(pOBD, fx - 4, fy + 4, fx + 4, fy - 4, 1, 0);
            obdDrawLine(pOBD, 72, 69, 77, 69, 1, 0);
            obdDrawLine(pOBD, 74, 73, 79, 73, 1, 0);
        }
    }
    else
    {
        // Cozy: floating sparkle/music note + tiny swaying sprout + steaming mug on ground y=85
        if (mood == PET_MOOD_HAPPY || mood == PET_MOOD_EATING)
        {
            if (frame & 1)
                draw_music_note(pOBD, 83, 35);
            else
                draw_tiny_sparkle(pOBD, 86, 39);
        }
        else
        {
            draw_tiny_sparkle(pOBD, 85, (frame & 1) ? 36 : 41);
        }

        // Tiny swaying sprout beside the mug
        int lean = (frame & 1) ? 1 : -1;
        obdDrawLine(pOBD, 77, 84, 77 + lean, 79, 1, 0);
        obdSetPixel(pOBD, 76 + lean, 79, 1, 0);
        obdSetPixel(pOBD, 78 + lean, 78, 1, 0);

        // Steaming mug sitting cleanly on floor y=85
        obdRectangle(pOBD, 82, 75, 90, 83, 1, 1);
        obdDrawLine(pOBD, 83, 75, 89, 75, 0, 0); // Rim highlight
        obdDrawLine(pOBD, 91, 77, 93, 77, 1, 0); // Handle top
        obdDrawLine(pOBD, 93, 77, 93, 81, 1, 0); // Handle outer
        obdDrawLine(pOBD, 91, 81, 93, 81, 1, 0); // Handle bottom
        // Rising 4-step animated steam wisps
        int sx = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 84 + sx, 66, 84 + sx, 69, 1, 0);
        obdDrawLine(pOBD, 85 - sx, 70, 85 - sx, 72, 1, 0);
        obdDrawLine(pOBD, 88 - sx, 65, 88 - sx, 67, 1, 0);
        obdDrawLine(pOBD, 87 + sx, 68, 87 + sx, 71, 1, 0);
    }

    // 4. Mid-Left Ambient Layer (x = 5..18, y = 49..63 — between sun/moon and floor prop)
    uint8_t amph = frame & 3;
    if (temp_c < 15)
    {
        obdSetPixel(pOBD, 7 + (amph * 2), 51 + (amph & 1) * 3, 1, 0);
        obdSetPixel(pOBD, 15 - (amph * 2), 58 - (amph & 1) * 2, 1, 0);
    }
    else if (is_night)
    {
        static const int8_t fx[4] = {7, 12, 15, 10};
        static const int8_t fy[4] = {54, 58, 53, 60};
        obdRectangle(pOBD, fx[amph], fy[amph], fx[amph] + 1, fy[amph] + 1, 1, 1);
        obdSetPixel(pOBD, 16 - fx[amph] + 6, 51 + (amph & 1) * 5, 1, 0);
    }
    else if (temp_c > 30)
    {
        int dy = (amph & 1) ? 1 : 0;
        obdDrawLine(pOBD, 7, 56 + dy, 9, 54 + dy, 1, 0);
        obdDrawLine(pOBD, 12, 52 - dy, 14, 50 - dy, 1, 0);
    }
    else
    {
        // Gentle fluttering mini butterfly on left breeze
        static const int8_t bfx[4] = {8, 12, 14, 10};
        static const int8_t bfy[4] = {53, 56, 54, 59};
        int bx = bfx[amph], by = bfy[amph];
        if (amph & 1)
        {
            obdDrawLine(pOBD, bx - 2, by - 1, bx, by + 1, 1, 0);
            obdDrawLine(pOBD, bx, by + 1, bx + 2, by - 1, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, bx - 2, by + 1, bx, by, 1, 0);
            obdDrawLine(pOBD, bx, by, bx + 2, by + 1, 1, 0);
        }
    }
}

static void draw_mood_icon_bw(OBDISP *pOBD, uint8_t mood, uint8_t frame)
{
    const int ix = 84, iy = 15;
    if (mood == PET_MOOD_HAPPY || mood == PET_MOOD_EATING)
    {
        if ((frame & 1) == 0)
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_heart_8x8, 8, 8, 1, ix, iy, 1);
        }
        else
        {
            // Smaller pulsing heart beat
            obdDrawLine(pOBD, ix + 1, iy + 2, ix + 2, iy + 2, 1, 0);
            obdDrawLine(pOBD, ix + 5, iy + 2, ix + 6, iy + 2, 1, 0);
            obdRectangle(pOBD, ix + 1, iy + 3, ix + 6, iy + 4, 1, 1);
            obdDrawLine(pOBD, ix + 2, iy + 5, ix + 5, iy + 5, 1, 0);
            obdDrawLine(pOBD, ix + 3, iy + 6, ix + 4, iy + 6, 1, 0);
        }
    }
    else if (mood == PET_MOOD_STRESSED || mood == PET_MOOD_ALERT)
    {
        if ((frame & 1) == 0)
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_stress_8x8, 8, 8, 1, ix, iy, 1);
        }
        else
        {
            // Bold exclamation box
            obdRectangle(pOBD, ix + 2, iy, ix + 5, iy + 7, 1, 1);
            obdDrawLine(pOBD, ix + 3, iy + 1, ix + 3, iy + 4, 0, 0);
            obdDrawLine(pOBD, ix + 4, iy + 1, ix + 4, iy + 4, 0, 0);
            obdSetPixel(pOBD, ix + 3, iy + 6, 0, 0);
            obdSetPixel(pOBD, ix + 4, iy + 6, 0, 0);
        }
    }
    else if (mood == PET_MOOD_HUNGRY)
    {
        // Blinking empty food bowl
        obdDrawLine(pOBD, ix + 1, iy + 6, ix + 6, iy + 6, 1, 0);
        obdDrawLine(pOBD, ix, iy + 4, ix + 7, iy + 4, 1, 0);
        obdDrawLine(pOBD, ix, iy + 5, ix + 7, iy + 5, 1, 0);
        if (frame & 1)
        {
            obdSetPixel(pOBD, ix + 3, iy + 1, 1, 0);
            obdSetPixel(pOBD, ix + 4, iy + 2, 1, 0);
        }
    }
    else if (mood == PET_MOOD_COLD)
    {
        draw_snowflake(pOBD, ix + 4, iy + 4);
    }
    else if (mood == PET_MOOD_HOT)
    {
        int s = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, ix + 2 + s, iy + 1, ix + 3 - s, iy + 4, 1, 0);
        obdDrawLine(pOBD, ix + 3 - s, iy + 4, ix + 2 + s, iy + 7, 1, 0);
        obdDrawLine(pOBD, ix + 6 - s, iy + 1, ix + 5 + s, iy + 4, 1, 0);
        obdDrawLine(pOBD, ix + 5 + s, iy + 4, ix + 6 - s, iy + 7, 1, 0);
    }
    else if (mood == PET_MOOD_SLEEPING)
    {
        if (frame & 1)
            draw_tiny_z(pOBD, ix + 2, iy + 2);
        else
            draw_tiny_sparkle(pOBD, ix + 4, iy + 4);
    }
}

static void draw_floor_prop_bw(OBDISP *pOBD, uint8_t mood, uint8_t stage, int temp_c, uint8_t frame)
{
    // Left floor corner (x = 5..19, y = 68..84), safely below sun/moon and clear of cat
    if (mood == PET_MOOD_EATING)
    {
        // Cute RF food bowl on the floor
        obdRectangle(pOBD, 7, 79, 17, 83, 1, 1);
        obdDrawLine(pOBD, 8, 79, 16, 79, 0, 0);
        obdDrawLine(pOBD, 8, 84, 16, 84, 1, 0);
        if (frame & 1)
        {
            obdSetPixel(pOBD, 10, 77, 1, 0);
            obdSetPixel(pOBD, 12, 76, 1, 0);
            obdSetPixel(pOBD, 14, 77, 1, 0);
            obdSetPixel(pOBD, 11, 73, 1, 0);
        }
        else
        {
            obdSetPixel(pOBD, 9, 75, 1, 0);
            obdSetPixel(pOBD, 13, 74, 1, 0);
            obdSetPixel(pOBD, 15, 76, 1, 0);
        }
    }
    else if (mood == PET_MOOD_SLEEPING)
    {
        // Cozy floor night-candle with flickering flame
        obdRectangle(pOBD, 10, 77, 14, 83, 1, 0);
        obdDrawLine(pOBD, 8, 84, 16, 84, 1, 0);
        obdDrawLine(pOBD, 12, 75, 12, 76, 1, 0);
        if (frame & 1)
        {
            obdRectangle(pOBD, 11, 72, 13, 74, 1, 1);
            obdSetPixel(pOBD, 12, 71, 1, 0);
        }
        else
        {
            obdSetPixel(pOBD, 12, 72, 1, 0);
            obdDrawLine(pOBD, 11, 73, 12, 74, 1, 0);
            obdSetPixel(pOBD, 13, 73, 1, 0);
        }
    }
    else if (temp_c < 15)
    {
        // Warm crackling mini campfire when chilly
        obdDrawLine(pOBD, 7, 83, 16, 81, 1, 0);
        obdDrawLine(pOBD, 7, 81, 16, 83, 1, 0);
        obdDrawLine(pOBD, 8, 84, 15, 84, 1, 0);
        uint8_t fph = frame & 3;
        if (fph == 0 || fph == 2)
        {
            obdRectangle(pOBD, 10, 77, 13, 80, 1, 1);
            obdDrawLine(pOBD, 11, 75, 12, 75, 1, 0);
            obdSetPixel(pOBD, 12, 73, 1, 0);
        }
        else if (fph == 1)
        {
            obdRectangle(pOBD, 10, 78, 13, 80, 1, 1);
            obdSetPixel(pOBD, 10, 76, 1, 0);
            obdSetPixel(pOBD, 12, 75, 1, 0);
            obdSetPixel(pOBD, 14, 73, 1, 0);
        }
        else
        {
            obdRectangle(pOBD, 10, 78, 13, 80, 1, 1);
            obdSetPixel(pOBD, 13, 76, 1, 0);
            obdSetPixel(pOBD, 11, 74, 1, 0);
            obdSetPixel(pOBD, 9, 72, 1, 0);
        }
    }
    else if (temp_c > 30)
    {
        // Chilled iced drink glass with straw and rising fizz bubbles when hot
        obdRectangle(pOBD, 9, 76, 15, 84, 1, 0);
        obdDrawLine(pOBD, 10, 80, 14, 80, 1, 0); // Liquid level
        obdDrawLine(pOBD, 12, 72, 15, 75, 1, 0); // Straw
        obdDrawLine(pOBD, 15, 75, 13, 79, 1, 0);
        if (frame & 1)
        {
            obdSetPixel(pOBD, 11, 78, 1, 0);
            obdSetPixel(pOBD, 14, 73, 1, 0);
        }
        else
        {
            obdSetPixel(pOBD, 13, 77, 1, 0);
            obdSetPixel(pOBD, 10, 74, 1, 0);
        }
    }
    else if (stage == PET_STAGE_CYBER)
    {
        // Spinning mini cyber-beacon / cube
        obdDrawLine(pOBD, 8, 84, 16, 84, 1, 0);
        if (frame & 1)
        {
            obdRectangle(pOBD, 9, 76, 15, 82, 1, 0);
            obdSetPixel(pOBD, 12, 79, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, 12, 75, 16, 79, 1, 0);
            obdDrawLine(pOBD, 16, 79, 12, 83, 1, 0);
            obdDrawLine(pOBD, 12, 83, 8, 79, 1, 0);
            obdDrawLine(pOBD, 8, 79, 12, 75, 1, 0);
            obdRectangle(pOBD, 11, 78, 13, 80, 1, 1);
        }
    }
    else
    {
        // Rolling / bouncing yarn ball with loose trailing thread
        static const int8_t bx[4] = {9, 12, 15, 12};
        static const int8_t by[4] = {80, 77, 80, 81};
        int cx = bx[frame & 3];
        int cy = by[frame & 3];
        obdRectangle(pOBD, cx - 2, cy - 2, cx + 2, cy + 2, 1, 1);
        obdSetPixel(pOBD, cx - 2, cy - 2, 0, 0);
        obdSetPixel(pOBD, cx + 2, cy - 2, 0, 0);
        obdSetPixel(pOBD, cx - 2, cy + 2, 0, 0);
        obdSetPixel(pOBD, cx + 2, cy + 2, 0, 0);
        // Yarn cross-thread highlight
        if (frame & 1)
            obdDrawLine(pOBD, cx - 1, cy - 1, cx + 1, cy + 1, 0, 0);
        else
            obdDrawLine(pOBD, cx - 1, cy + 1, cx + 1, cy - 1, 0, 0);
        // Trailing thread along floor
        obdDrawLine(pOBD, 6, 84, cx - 1, 83, 1, 0);
    }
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
    // Fixed RED scarf across ALL poses so pose/mood/sleep transitions stay partial
    const uint8_t red_pose = CAT_POSE_HAPPY;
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

    // Top bar: Time, Short DOW, dd-mm-yyyy Date, Battery%, BLE indicator, MAC/Tracker badge
    static const char *const dow_names[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    int widx = _time.tm_week % 7;
    if (widx < 0) widx += 7;
    int yr = _time.tm_year;
    if (yr < 2000 || yr > 2099) yr = 2026;
    int mo = (_time.tm_month >= 1 && _time.tm_month <= 12) ? _time.tm_month : 1;
    int dy = (_time.tm_day >= 1 && _time.tm_day <= 31) ? _time.tm_day : 1;

    sprintf(line_buf, "%02d:%02d %s %02d-%02d-%04d %u%%",
            _time.tm_hour, _time.tm_min, dow_names[widx], dy, mo, yr, (unsigned)batt_pct);
    obdWriteString(&obd, 0, 2, 0, line_buf, FONT_6x8, 0, 0);

    if (ble_get_connected())
    {
        obdWriteString(&obd, 0, 154, 0, (frame & 1) ? "+BLE" : "*BLE", FONT_6x8, 0, 0);
    }

    if (!tracker_alert)
    {
        sprintf(line_buf, "S24_%02X%02X", mac_public[1], mac_public[0]);
        obdWriteString(&obd, 0, 198, 0, line_buf, FONT_6x8, 0, 0);
    }

    // Header divider + center vertical divider
    obdDrawLine(&obd, 0, 11, 249, 11, 1, 0);
    obdDrawLine(&obd, 99, 11, 99, 121, 1, 0);

    // Left panel: Stage label + Sky/Weather Props + Mood Icon + Floor Prop + Animated Cat + Ground + Caption
    obdWriteString(&obd, 0, 4, 2, (char *)stage_str, FONT_6x8, 0, 0);
    draw_scene_and_weather_props(&obd, (uint8_t)_time.tm_hour, disp_temp, pet_state.mood, frame);
    draw_mood_icon_bw(&obd, pet_state.mood, frame);
    draw_floor_prop_bw(&obd, pet_state.mood, pet_state.stage, disp_temp, frame);

    obdDrawSprite(&obd, (uint8_t *)cat_bw_sprites[pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 1);
    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[red_pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 0);

    // Chilly weather reaction: cozy knit pom-pom beanie between ears + frosty breath / shivers (strictly clear of RED scarf)
    if (disp_temp < 15)
    {
        // Knit winter beanie nestled between the pointed cat ears (cols 16..32, rows 1..6)
        obdRectangle(&obd, cat_x + 17, cat_y + 2, cat_x + 31, cat_y + 6, 1, 1);
        obdDrawLine(&obd, cat_x + 18, cat_y + 1, cat_x + 30, cat_y + 1, 1, 0);
        // White ribbed cuff & alternating knit stripes so it pops crisply on the black silhouette
        obdDrawLine(&obd, cat_x + 17, cat_y + 5, cat_x + 31, cat_y + 5, 0, 0);
        obdSetPixel(&obd, cat_x + 20, cat_y + 3, 0, 0);
        obdSetPixel(&obd, cat_x + 24, cat_y + 3, 0, 0);
        obdSetPixel(&obd, cat_x + 28, cat_y + 3, 0, 0);
        // Bobbing pom-pom right on crown
        int px = cat_x + ((frame & 1) ? 24 : 23);
        obdRectangle(&obd, px, cat_y - 1, px + 2, cat_y + 0, 1, 1);

        // Frosty breath puff drifting right of cheek (open air)
        if (frame & 1)
        {
            obdRectangle(&obd, cat_x + 41, cat_y + 19, cat_x + 43, cat_y + 21, 1, 0);
            obdSetPixel(&obd, cat_x + 45, cat_y + 17, 1, 0);
        }
        else
        {
            obdSetPixel(&obd, cat_x + 40, cat_y + 20, 1, 0);
            obdRectangle(&obd, cat_x + 43, cat_y + 17, cat_x + 45, cat_y + 19, 1, 0);
        }

        // Gentle shiver lines beside cheeks when awake
        if (pose != CAT_POSE_SLEEPING && (frame & 1))
        {
            obdDrawLine(&obd, cat_x + 6, cat_y + 13, cat_x + 6, cat_y + 16, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 13, cat_x + 42, cat_y + 16, 1, 0);
        }
    }
    else if (disp_temp > 30 && pose != CAT_POSE_SLEEPING)
    {
        // Hot weather reaction: animated sweat drop in open air beside right temple + panting tongue
        int dy_sweat = (frame & 1) ? 13 : 10;
        obdSetPixel(&obd, cat_x + 42, cat_y + dy_sweat, 1, 0);
        obdRectangle(&obd, cat_x + 41, cat_y + dy_sweat + 1, cat_x + 43, cat_y + dy_sweat + 2, 1, 1);
        obdSetPixel(&obd, cat_x + 42, cat_y + dy_sweat + 1, 0, 0);
        if (frame & 1)
        {
            // Little open panting mouth (strictly above RED scarf y=55 and below RED nose y=50)
            obdRectangle(&obd, cat_x + 23, cat_y + 22, cat_x + 25, cat_y + 23, 0, 1);
            obdSetPixel(&obd, cat_x + 24, cat_y + 23, 1, 0);
        }
    }
    else if (disp_temp >= 15 && disp_temp <= 30 && (pose == CAT_POSE_HAPPY || pose == CAT_POSE_CYBER))
    {
        // Cozy weather reaction: playful purr-sparkle in open air beside head
        if ((frame & 3) == 2)
        {
            draw_tiny_sparkle(&obd, cat_x + 44, cat_y + 12);
        }
    }

    // Cyber stage ear-antenna pulse & sleek visor glint
    if (pose == CAT_POSE_CYBER)
    {
        if (frame & 1)
        {
            draw_tiny_sparkle(&obd, cat_x + 39, cat_y + 0);
        }
        if ((frame & 3) == 0 || (frame & 3) == 2)
        {
            obdDrawLine(&obd, cat_x + 14, cat_y + 12, cat_x + 22, cat_y + 12, 0, 0);
            obdDrawLine(&obd, cat_x + 28, cat_y + 12, cat_x + 36, cat_y + 12, 0, 0);
        }
    }

    // Dynamic 4-frame face & ear animations strictly in BW
    // Left eye sclera in sprite spans cols 16..20, rows 13..19; Right eye sclera spans cols 28..32, rows 13..19
    if (pose == CAT_POSE_HAPPY || pose == CAT_POSE_CYBER || pose == CAT_POSE_EATING)
    {
        uint8_t sub = frame & 3;
        if (sub == 1 || sub == 2)
        {
            // Cleanly cover FULL left eye sclera (cols 15..21, rows 13..19) then draw crisp centered ^ arc
            obdRectangle(&obd, cat_x + 15, cat_y + 13, cat_x + 21, cat_y + 19, 1, 1);
            obdSetPixel(&obd, cat_x + 16, cat_y + 17, 0, 0);
            obdSetPixel(&obd, cat_x + 17, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 18, cat_y + 15, 0, 0);
            obdSetPixel(&obd, cat_x + 19, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 20, cat_y + 17, 0, 0);
            if (sub == 1)
            {
                // Cleanly cover FULL right eye sclera (cols 27..33, rows 13..19) -> zero half-open artifact
                obdRectangle(&obd, cat_x + 27, cat_y + 13, cat_x + 33, cat_y + 19, 1, 1);
                obdSetPixel(&obd, cat_x + 28, cat_y + 17, 0, 0);
                obdSetPixel(&obd, cat_x + 29, cat_y + 16, 0, 0);
                obdSetPixel(&obd, cat_x + 30, cat_y + 15, 0, 0);
                obdSetPixel(&obd, cat_x + 31, cat_y + 16, 0, 0);
                obdSetPixel(&obd, cat_x + 32, cat_y + 17, 0, 0);
            }
        }
        else if (sub == 3)
        {
            // Playful whisker wiggle & ear perk
            obdDrawLine(&obd, cat_x + 5, cat_y + 18, cat_x + 8, cat_y + 19, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 19, cat_x + 45, cat_y + 18, 1, 0);
            obdSetPixel(&obd, cat_x + 38, cat_y + 0, 1, 0);
        }

        // Eating chew animation
        if (pose == CAT_POSE_EATING && (frame & 1))
        {
            obdRectangle(&obd, cat_x + 23, cat_y + 21, cat_x + 27, cat_y + 23, 0, 1);
        }
    }
    else if (pose == CAT_POSE_SLEEPING)
    {
        // Floating dream puffs in open white air beside the sleeping cat
        if (frame & 1)
        {
            obdRectangle(&obd, cat_x + 41, cat_y + 14, cat_x + 45, cat_y + 18, 1, 0);
            obdSetPixel(&obd, cat_x + 39, cat_y + 18, 1, 0);
        }
        else
        {
            obdRectangle(&obd, cat_x + 40, cat_y + 16, cat_x + 42, cat_y + 18, 1, 0);
            obdSetPixel(&obd, cat_x + 45, cat_y + 13, 1, 0);
        }
        if (frame & 2)
        {
            obdSetPixel(&obd, cat_x + 49, cat_y + 47, 1, 0);
            obdSetPixel(&obd, cat_x + 49, cat_y + 48, 1, 0);
        }
    }
    else if (pose == CAT_POSE_STRESSED)
    {
        // Animated sweat drop beside right cheek + jitter whiskers
        int dy_sweat = (frame & 1) ? 13 : 9;
        obdSetPixel(&obd, cat_x + 43, cat_y + dy_sweat, 1, 0);
        obdRectangle(&obd, cat_x + 42, cat_y + dy_sweat + 1, cat_x + 44, cat_y + dy_sweat + 2, 1, 1);
        obdSetPixel(&obd, cat_x + 43, cat_y + dy_sweat + 1, 0, 0);
        if (frame & 1)
        {
            obdDrawLine(&obd, cat_x + 4, cat_y + 18, cat_x + 6, cat_y + 18, 1, 0);
            obdDrawLine(&obd, cat_x + 43, cat_y + 20, cat_x + 45, cat_y + 20, 1, 0);
        }
    }
    else if (pose == CAT_POSE_ALERT)
    {
        // Scanning pupils shifting cleanly inside ALERT white eye boxes (cols 15..18 and 27..30)
        int px = (frame & 1) ? 2 : 0;
        obdRectangle(&obd, cat_x + 15 + px, cat_y + 15, cat_x + 16 + px, cat_y + 17, 1, 1);
        obdRectangle(&obd, cat_x + 27 + px, cat_y + 15, cat_x + 28 + px, cat_y + 17, 1, 1);
    }

    // 4-frame tail wag sweep for sitting poses
    if (pose == CAT_POSE_HAPPY || pose == CAT_POSE_EATING || pose == CAT_POSE_CYBER || pose == CAT_POSE_SAD)
    {
        uint8_t tph = frame & 3;
        if (tph == 1)
        {
            obdRectangle(&obd, cat_x + 42, cat_y + 26, cat_x + 48, cat_y + 39, 0, 1);
            obdDrawLine(&obd, cat_x + 43, cat_y + 39, cat_x + 49, cat_y + 26, 1, 0);
            obdDrawLine(&obd, cat_x + 44, cat_y + 39, cat_x + 50, cat_y + 26, 1, 0);
            obdDrawLine(&obd, cat_x + 45, cat_y + 39, cat_x + 51, cat_y + 27, 1, 0);
            obdRectangle(&obd, cat_x + 48, cat_y + 25, cat_x + 51, cat_y + 27, 1, 1);
        }
        else if (tph == 3)
        {
            obdRectangle(&obd, cat_x + 42, cat_y + 26, cat_x + 48, cat_y + 39, 0, 1);
            obdDrawLine(&obd, cat_x + 42, cat_y + 39, cat_x + 42, cat_y + 27, 1, 0);
            obdDrawLine(&obd, cat_x + 43, cat_y + 39, cat_x + 43, cat_y + 27, 1, 0);
            obdDrawLine(&obd, cat_x + 44, cat_y + 39, cat_x + 44, cat_y + 28, 1, 0);
            obdRectangle(&obd, cat_x + 40, cat_y + 26, cat_x + 43, cat_y + 28, 1, 1);
        }
    }

    // Ground horizon + subtle swaying grass / tiny wandering bug / snow drifts (clear of cat paws 35..61)
    obdDrawLine(&obd, 6, 85, 92, 85, 1, 0);
    if (disp_temp < 15)
    {
        obdDrawLine(&obd, 22, 84, 26, 84, 1, 0);
        obdDrawLine(&obd, 23, 83, 25, 83, 1, 0);
        obdDrawLine(&obd, 70, 84, 74, 84, 1, 0);
    }
    else
    {
        int gx = (frame & 1) ? 1 : -1;
        obdDrawLine(&obd, 25, 84, 25 + gx, 82, 1, 0);
        obdDrawLine(&obd, 27, 84, 27 + gx, 83, 1, 0);
        // Tiny pixel ladybug / pebble hopping gently on right horizon
        int lbx = 68 + (int)(frame & 3);
        obdRectangle(&obd, lbx, 83, lbx + 1, 84, 1, 1);
        obdSetPixel(&obd, lbx + 3, 84, 1, 0);
    }

    obdWriteString(&obd, 0, 4, 12, (char *)pet_get_mood_caption(), FONT_6x8, 0, 0);
    sprintf(line_buf, "RF:%u NFC:%u", (unsigned)pet_state.total_rf_meals, (unsigned)pet_state.nfc_taps);
    obdWriteString(&obd, 0, 4, 14, line_buf, FONT_6x8, 0, 0);

    // Right panel: Pet name, age, slim stat bars, RF crowd, per-brand counts, temp & XP/RSSI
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

    // Slim 6px stat bars on rows 4, 5, 6 (clean 2px vertical air gap between each)
    obdWriteString(&obd, 0, 105, 4, (pet_state.hunger < 25 && (frame & 1)) ? "!FOD" : "FOOD", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 135, 32, 82, 6, pet_state.hunger, 1, 1);
    sprintf(line_buf, "%3u%%", (unsigned)pet_state.hunger);
    obdWriteString(&obd, 0, 221, 4, line_buf, FONT_6x8, 0, 0);

    obdWriteString(&obd, 0, 105, 5, (pet_state.happiness < 25 && (frame & 1)) ? "!JOY" : "JOY ", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 135, 40, 82, 6, pet_state.happiness, 1, 1);
    sprintf(line_buf, "%3u%%", (unsigned)pet_state.happiness);
    obdWriteString(&obd, 0, 221, 5, line_buf, FONT_6x8, 0, 0);

    obdWriteString(&obd, 0, 105, 6, (pet_state.energy < 20 && (frame & 1)) ? "!ENG" : "ENGY", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 135, 48, 82, 6, pet_state.energy, 1, 1);
    sprintf(line_buf, "%3u%%", (unsigned)pet_state.energy);
    obdWriteString(&obd, 0, 221, 6, line_buf, FONT_6x8, 0, 0);

    obdDrawLine(&obd, 103, 58, 247, 58, 1, 0);

    sprintf(line_buf, "DEV:%u/%u", (unsigned)rf->last_unique_devices, (unsigned)rf->crowd_limit);
    obdWriteString(&obd, 0, 105, 8, line_buf, FONT_6x8, 0, 0);
    if (rf->overcrowded)
    {
        if ((frame & 1) == 0)
        {
            obdRectangle(&obd, 184, 63, 223, 72, 1, 1);
            obdWriteString(&obd, 0, 186, 8, "CROWD!", FONT_6x8, 1, 0);
        }
        else
        {
            obdRectangle(&obd, 184, 63, 223, 72, 1, 0);
            obdWriteString(&obd, 0, 186, 8, "!CROWD", FONT_6x8, 0, 0);
        }
    }
    else
    {
        sprintf(line_buf, "STRS:%u%%", (unsigned)pet_state.stress);
        obdWriteString(&obd, 0, 182, 8, line_buf, FONT_6x8, 0, 0);
    }

    // Per-brand unique BLE device counters row (Apple, Samsung, Google, Other)
    sprintf(line_buf, "AP:%u SM:%u GG:%u OT:%u",
            (unsigned)rf->brand_apple, (unsigned)rf->brand_samsung,
            (unsigned)rf->brand_google, (unsigned)rf->brand_other);
    obdWriteString(&obd, 0, 105, 10, line_buf, FONT_6x8, 0, 0);

    obdDrawLine(&obd, 103, 91, 247, 91, 1, 0);

    const char *temp_zone = (disp_temp < 15) ? "CHILLY"
                          : (disp_temp > 30) ? "WARM"
                                             : "COZY";
    sprintf(line_buf, "TEMP:%dC %s", disp_temp, temp_zone);
    obdWriteString(&obd, 0, 105, 12, line_buf, FONT_6x8, 0, 0);

    if (tracker_alert)
    {
        int trssi = (int)rf->tracker_best_rssi;
        if (trssi < -99) trssi = -99;
        if (trssi > 0) trssi = 0;
        sprintf(line_buf, "TRK:%u %ddB XP:%u", (unsigned)rf->tracker_count, trssi, (unsigned)pet_state.xp);
    }
    else
    {
        sprintf(line_buf, "XP:%u  RSSI:%d", (unsigned)pet_state.xp, (int)rf->peak_rssi);
    }
    obdWriteString(&obd, 0, 105, 14, line_buf, FONT_6x8, 0, 0);

    FixBuffer(epd_temp, epd_buffer, epd_width, epd_height);

    // =========================================================================
    // PASS 2: RED plane -> epd_red_buffer
    // Keep strictly constant except for real separated/persistent tracker alerts so partial updates stay flicker-free!
    // =========================================================================
    obdFill(&obd, 0, 0);

    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[red_pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 1);

    // Static RED tracker badge in top-right; live count/RSSI updates in BW partial plane
    if (tracker_alert)
    {
        char tbadge[16];
        format_tracker_type_label(tbadge, rf->tracker_types, rf->tracker_stalking);
        obdDrawSprite(&obd, (uint8_t *)icon_tracker_9x9, 9, 9, 2, 184, 0, 1);
        obdWriteString(&obd, 0, 195, 0, tbadge, FONT_6x8, 1, 0);
    }

    FixBufferRed(epd_temp, epd_red_buffer, epd_width, epd_height);

    // Promote partial -> full ONLY on first draw, explicit full refresh, or actual RED pixel change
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
        const rf_scan_stats_t *rf = rf_scanner_get_stats();
        // Wait for active BLE scan window (~1.65s) to finish before starting an EPD refresh so scans aren't aborted early
        if (rf->scanning_active)
            break;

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

        uint8_t rf_changed = (rf->last_unique_devices != last_rf_devs_drawn) ? 1 : 0;
        uint8_t activity = (pet_runtime.need_display_refresh ||
                            rf->last_unique_devices > 0 ||
                            rf_changed ||
                            ble_get_connected() ||
                            rf_scanner_has_tracker_alert(now_sec) ||
                            pet_state.mood != PET_MOOD_SLEEPING) ? 1 : 0;

        uint8_t minute_changed = ((uint8_t)_time.tm_min != last_drawn_min) ? 1 : 0;
        uint8_t partial_due = (((now_sec - last_partial_refresh_sec) >= 10u && activity)) ? 1 : 0;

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

