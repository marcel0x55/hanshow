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
#include "epd_ble_service.h"
#include "cat_sprites.h"

#include "OneBitDisplay.h"
#include "TIFF_G4.h"
extern const uint8_t ucMirror[];
extern const uint8_t ucSmallFont[];

RAM uint8_t epd_model = 0; // 0 = Undetected, 1 = BW213, 2 = BWR213, 3 = BWR154, 4 = BW213ICE, 5 = BWR296
RAM uint8_t epd_update_state = 0;
RAM uint8_t epd_wait_update = 0;

typedef struct {
    uint16_t tm_year;
    uint8_t  tm_month;
    uint8_t  tm_day;
    uint8_t  tm_week;
    uint8_t  tm_hour;
    uint8_t  tm_min;
    uint8_t  batt_pct;
    uint8_t  ble_connected;
    uint8_t  tracker_alert;
    uint8_t  pose;
    uint8_t  frame;
    int8_t   disp_temp;
    uint8_t  stage;
    uint8_t  mood;
    char     name[12];
    uint8_t  hunger;
    uint8_t  happiness;
    uint8_t  energy;
    uint8_t  stress;
    uint32_t age_minutes;
    uint32_t xp;
    uint32_t total_rf_meals;
    uint16_t nfc_taps;
    uint8_t  env_profile;
    uint8_t  playdate_active;
    uint8_t  playdate_friend_stage;
    uint16_t last_unique_devices;
    uint8_t  crowd_limit;
    uint8_t  overcrowded;
    uint16_t brand_apple;
    uint16_t brand_samsung;
    uint16_t brand_google;
    uint16_t brand_other;
    uint8_t  tracker_count;
    uint8_t  tracker_types;
    uint8_t  tracker_stalking;
    int8_t   tracker_best_rssi;
    int8_t   peak_rssi;
} tamagotchi_view_t;

static RAM uint32_t last_full_refresh_sec = 0;
static RAM uint32_t last_partial_refresh_sec = 0;
static RAM uint32_t last_red_hash = 0;
static RAM uint8_t has_drawn_once = 0;
static RAM uint8_t has_prev_view = 0;
static RAM tamagotchi_view_t prev_view;
static RAM uint8_t last_drawn_min = 100;
static RAM uint16_t last_rf_devs_drawn = 0xFFFF;
static RAM uint8_t anim_frame = 0;
static RAM uint16_t partial_updates_since_full = 0;

RAM uint8_t epd_temperature_is_read = 0;
RAM uint8_t epd_temperature = 0;
static RAM uint32_t last_temp_sample_sec = 0;
static RAM uint32_t epd_busy_start_tick = 0;
static RAM uint32_t epd_idle_confirm_tick = 0;
static RAM uint8_t epd_idle_confirming = 0;

void epd_invalidate_partial_cache(void)
{
    has_drawn_once = 0;
    has_prev_view = 0;
    partial_updates_since_full = 0;
}

uint8_t epd_buffer[epd_buffer_size];
uint8_t epd_temp[epd_buffer_size];            // OneBitDisplay virtual buffer & BLE red plane upload
uint8_t epd_red_buffer[epd_buffer_size];     // Non-retention .bss RED plane buffer for rendering/slideshows
OBDISP obd;
TIFFIMAGE tiff;

void set_EPD_model(uint8_t model_nr)
{
    epd_model = model_nr;
}

uint8_t epd_get_model(void)
{
    return epd_model;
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

    wd_clear();
    if (epd_model == 1)
        epd_temperature = EPD_BW_213_read_temp();
    else if (epd_model == 2)
        epd_temperature = EPD_BWR_213_read_temp();
    else if (epd_model == 4 || epd_model == 5)
        epd_temperature = EPD_BW_213_ice_read_temp();
    wd_clear();

    EPD_POWER_OFF();

    epd_temperature_is_read = 1;
    last_temp_sample_sec = get_unix_time();

    return epd_temperature;
}

uint8_t EPD_refresh_temp(void)
{
    epd_temperature_is_read = 0;
    return EPD_read_temp();
}

uint8_t EPD_refresh_temp_if_stale(uint32_t now_sec, uint32_t max_age_sec)
{
    if (!epd_temperature_is_read ||
        now_sec < last_temp_sample_sec ||
        (now_sec - last_temp_sample_sec) >= max_age_sec)
    {
        return EPD_refresh_temp();
    }
    return epd_temperature;
}

_attribute_ram_code_ void EPD_Display(unsigned char *image, unsigned char *red_image, int size, uint8_t full_or_partial)
{
    if (!epd_model)
        EPD_detect_model();

    if (epd_update_state == 1)
    {
        uint32_t wait_t0 = clock_time();
        if (epd_model == 1)
        {
            while (EPD_IS_BUSY() && !clock_time_exceed(wait_t0, 35000u * 1000u))
            {
                wd_clear();
            }
        }
        else
        {
            while (!EPD_IS_BUSY() && !clock_time_exceed(wait_t0, 35000u * 1000u))
            {
                wd_clear();
            }
        }
        epd_set_sleep();
    }

    EPD_init();
    EPD_POWER_ON();
    WaitMs(5);
    gpio_write(EPD_RESET, 0);
    WaitMs(10);
    gpio_write(EPD_RESET, 1);
    WaitMs(10);

    wd_clear();
    if (epd_model == 1)
        epd_temperature = EPD_BW_213_Display(image, size, full_or_partial);
    else if (epd_model == 2)
    {
        uint8_t sampled_temp = EPD_BWR_213_Display(image, red_image, size, full_or_partial);
        if (full_or_partial)
            epd_temperature = sampled_temp;
    }
    else if (epd_model == 4)
        epd_temperature = EPD_BW_213_ice_Display(image, size, full_or_partial);
    else if (epd_model == 5)
        epd_temperature = EPD_BWR_296_Display_BWR(image, red_image, size, full_or_partial);
    wd_clear();

    if (full_or_partial || epd_model != 2)
    {
        epd_temperature_is_read = 1;
        last_temp_sample_sec = get_unix_time();
    }
    epd_busy_start_tick = clock_time();
    epd_idle_confirm_tick = 0;
    epd_idle_confirming = 0;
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
    epd_idle_confirming = 0;
    epd_update_state = 0;
}

_attribute_ram_code_ uint8_t epd_state_handler(void)
{
    switch (epd_update_state)
    {
    case 0:
        break;
    case 1:
    {
        uint8_t timed_out = clock_time_exceed(epd_busy_start_tick, 45u * 1000u * 1000u) ? 1 : 0;
        uint8_t is_idle = (epd_model == 1) ? (!EPD_IS_BUSY() ? 1 : 0) : (EPD_IS_BUSY() ? 1 : 0);
        if (timed_out)
        {
            epd_set_sleep();
        }
        else if (is_idle && clock_time_exceed(epd_busy_start_tick, 100u * 1000u))
        {
            if (!epd_idle_confirming)
            {
                epd_idle_confirming = 1;
                epd_idle_confirm_tick = clock_time();
            }
            else if (clock_time_exceed(epd_idle_confirm_tick, 5u * 1000u))
            {
                epd_set_sleep();
            }
        }
        else
        {
            epd_idle_confirming = 0;
        }
        break;
    }
    }
    return epd_update_state;
}

_attribute_ram_code_ uint16_t epd_get_busy_poll_ms(void)
{
    if (epd_update_state == 0)
        return 0;
    if (epd_idle_confirming)
        return 10u;
    if (!clock_time_exceed(epd_busy_start_tick, 800u * 1000u))
        return 250u;
    if (!clock_time_exceed(epd_busy_start_tick, 2000u * 1000u))
        return 120u;
    return 350u;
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
    int x, y, max_x;

    if (!pDraw || !pDraw->pPixels || pDraw->y < 0 || pDraw->y >= 122 || pDraw->y >= epd_height || pDraw->iWidth <= 0)
        return;

    s = pDraw->pPixels;
    y = pDraw->y;
    d = &epd_buffer[(249 * 16) + (y / 8)];
    ucDstMask = 0x80 >> (y & 7);
    ucSrcMask = 0;
    int cap_w = (epd_width < 250) ? epd_width : 250;
    max_x = (pDraw->iWidth > cap_w) ? cap_w : pDraw->iWidth;
    for (x = 0; x < max_x; x++)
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
    if (!pData || iSize <= 0)
        return;
    epd_invalidate_partial_cache();
    if (pData == epd_buffer && iSize <= epd_buffer_size)
    {
        memcpy(epd_red_buffer, epd_buffer, (unsigned int)iSize);
        pData = epd_red_buffer;
    }
    memset(epd_buffer, 0xFF, epd_buffer_size);
    memset(epd_temp, 0x00, epd_buffer_size);
    if (TIFF_openRAW(&tiff, 250, 122, BITDIR_MSB_FIRST, pData, iSize, TIFFDraw))
    {
        TIFF_setDrawParameters(&tiff, 65536, TIFF_PIXEL_1BPP, 0, 0, 250, 122, NULL);
        TIFF_decode(&tiff);
        TIFF_close(&tiff);
    }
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

static void draw_tiny_heart(OBDISP *pOBD, int cx, int cy)
{
    obdSetPixel(pOBD, cx - 1, cy - 1, 1, 0);
    obdSetPixel(pOBD, cx + 1, cy - 1, 1, 0);
    obdDrawLine(pOBD, cx - 2, cy, cx + 2, cy, 1, 0);
    obdDrawLine(pOBD, cx - 1, cy + 1, cx + 1, cy + 1, 1, 0);
    obdSetPixel(pOBD, cx, cy + 2, 1, 0);
}

static void draw_friend_cat_bw(OBDISP *pOBD, int fx, int fy, uint8_t friend_stage, uint8_t frame)
{
    // Adorable 14x16 sitting friend cat facing LEFT toward Mochi (anchor fx=80, fy=69 -> x=80..93, y=69..84)
    // Ears
    obdDrawLine(pOBD, fx + 2, fy + 2, fx + 2, fy + 3, 1, 0);
    obdSetPixel(pOBD, fx + 3, fy + 2, 1, 0);
    obdDrawLine(pOBD, fx + 8, fy + 2, fx + 8, fy + 3, 1, 0);
    obdSetPixel(pOBD, fx + 7, fy + 2, 1, 0);
    if (friend_stage == PET_STAGE_CYBER && (frame & 1))
    {
        obdDrawLine(pOBD, fx + 8, fy, fx + 8, fy + 1, 1, 0);
        obdSetPixel(pOBD, fx + 9, fy, 1, 0);
    }

    // Head block (x+1..x+10, y+3..y+9)
    obdRectangle(pOBD, fx + 1, fy + 3, fx + 10, fy + 9, 1, 1);
    // White eye patches facing left
    obdRectangle(pOBD, fx + 2, fy + 5, fx + 3, fy + 6, 0, 1);
    obdRectangle(pOBD, fx + 6, fy + 5, fx + 7, fy + 6, 0, 1);
    // Pupils look fondly toward Mochi (blink on every 4th beat)
    if ((frame & 3) != 2)
    {
        obdSetPixel(pOBD, fx + 2, fy + 6, 1, 0);
        obdSetPixel(pOBD, fx + 6, fy + 6, 1, 0);
    }
    // Whisker hints
    obdSetPixel(pOBD, fx, fy + 7, 1, 0);

    // Compact body resting on floor y=84
    obdRectangle(pOBD, fx + 2, fy + 10, fx + 11, fy + 15, 1, 1);
    obdDrawLine(pOBD, fx + 3, fy + 15, fx + 9, fy + 15, 1, 0);
    // Tiny front paw separation
    obdSetPixel(pOBD, fx + 4, fy + 15, 0, 0);

    // Animated tail wagging on right (x+12..x+14)
    int tx = (frame & 1) ? 1 : 0;
    obdDrawLine(pOBD, fx + 11, fy + 14, fx + 13 + tx, fy + 11, 1, 0);
    obdDrawLine(pOBD, fx + 13 + tx, fy + 11, fx + 12 + tx, fy + 7, 1, 0);
}

static void draw_scene_and_weather_props(OBDISP *pOBD, uint8_t hour, int temp_c, uint8_t mood, uint8_t env_profile, uint8_t playdate_active, uint8_t friend_stage, uint8_t frame)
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
        static const int8_t cloud_xs[4] = {44, 49, 55, 49};
        draw_cloud_prop(pOBD, cloud_xs[frame & 3], 15);
        // Smooth 4-step gliding & wing-flapping tiny bird across open sky
        static const int8_t bird_xs[4] = {42, 51, 61, 71};
        static const int8_t bird_ys[4] = {20, 17, 15, 18};
        uint8_t bph = frame & 3;
        int bx = bird_xs[bph];
        int by = bird_ys[bph];
        if (bph & 1)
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

    // 3. Right Column: Playdate Friend Cat OR Temperature / Environment Props (x = 77..95, y = 28..84)
    if (playdate_active && mood != PET_MOOD_ALERT)
    {
        // Floating hearts gently bouncing above Mochi & friend cat
        if (frame & 1)
        {
            draw_tiny_heart(pOBD, 77, 56);
            draw_tiny_heart(pOBD, 86, 36);
        }
        else
        {
            draw_tiny_heart(pOBD, 77, 60);
            draw_tiny_sparkle(pOBD, 86, 38);
        }
        draw_friend_cat_bw(pOBD, 80, 69, friend_stage, frame);
    }
    else if (temp_c < 15)
    {
        // Chilly: falling snowflakes + animated waving mini snowman on floor y=84
        uint8_t sph = frame & 3;
        draw_snowflake(pOBD, (sph & 1) ? 84 : 89, 32 + (sph * 3));
        draw_snowflake(pOBD, (sph & 2) ? 81 : 88, 48 + ((sph & 1) ? 4 : 0));

        int sx = 87;
        obdRectangle(pOBD, sx - 3, 77, sx + 3, 83, 1, 1);
        obdDrawLine(pOBD, sx - 2, 76, sx + 2, 76, 1, 0);
        obdRectangle(pOBD, sx - 2, 71, sx + 2, 75, 1, 1);
        obdRectangle(pOBD, sx - 2, 78, sx + 2, 82, 0, 1);
        obdRectangle(pOBD, sx - 1, 72, sx + 1, 74, 0, 1);
        obdSetPixel(pOBD, sx - 1, 72, 1, 0);
        obdSetPixel(pOBD, sx + 1, 72, 1, 0);
        obdSetPixel(pOBD, sx, 74, 1, 0);
        obdDrawLine(pOBD, sx - 3, 70, sx + 3, 70, 1, 0);
        obdRectangle(pOBD, sx - 2, 67, sx + 2, 69, 1, 1);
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
        // Hot: rising heat waves + spinning desk fan + cooling breeze streaks
        int woff = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 82 + woff, 34, 84 - woff, 37, 1, 0);
        obdDrawLine(pOBD, 84 - woff, 37, 82 + woff, 40, 1, 0);
        obdDrawLine(pOBD, 89 - woff, 36, 91 + woff, 39, 1, 0);
        obdDrawLine(pOBD, 91 + woff, 39, 89 - woff, 42, 1, 0);

        int fx = 87, fy = 71;
        obdDrawLine(pOBD, fx, fy + 4, fx, 83, 1, 0);
        obdDrawLine(pOBD, fx - 3, 84, fx + 3, 84, 1, 0);
        obdRectangle(pOBD, fx - 1, fy - 1, fx + 1, fy + 1, 1, 1);
        if (frame & 1)
        {
            obdDrawLine(pOBD, fx - 5, fy, fx + 5, fy, 1, 0);
            obdDrawLine(pOBD, fx, fy - 5, fx, fy + 5, 1, 0);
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
    else if (env_profile == ENV_DESK)
    {
        // Cafe / Desk: hanging warm pendant lamp above mini coffee cup
        obdDrawLine(pOBD, 87, 27, 87, 31, 1, 0);
        obdDrawLine(pOBD, 84, 32, 90, 32, 1, 0);
        obdDrawLine(pOBD, 83, 33, 91, 33, 1, 0);
        obdDrawLine(pOBD, 82, 34, 92, 34, 1, 0);
        obdSetPixel(pOBD, 87, 36, 1, 0);
        if (frame & 1)
        {
            obdSetPixel(pOBD, 84, 38, 1, 0);
            obdSetPixel(pOBD, 90, 38, 1, 0);
        }
        // Steaming coffee cup on right corner
        obdRectangle(pOBD, 82, 76, 89, 83, 1, 1);
        obdDrawLine(pOBD, 83, 76, 88, 76, 0, 0);
        obdDrawLine(pOBD, 90, 78, 92, 78, 1, 0);
        obdDrawLine(pOBD, 92, 78, 92, 81, 1, 0);
        obdDrawLine(pOBD, 90, 81, 92, 81, 1, 0);
        int sx = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 84 + sx, 69, 84 + sx, 72, 1, 0);
        obdDrawLine(pOBD, 87 - sx, 68, 87 - sx, 71, 1, 0);
    }
    else if (env_profile == ENV_TRANSIT)
    {
        // City Rush: crisp distant skyline blocks on right edge + moving wind streaks
        int wx = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 80 + wx, 34, 88 + wx, 34, 1, 0);
        obdDrawLine(pOBD, 84 - wx, 39, 93 - wx, 39, 1, 0);

        // Two crisp outlined skyline buildings (x=80..94, y=68..84)
        obdRectangle(pOBD, 80, 72, 86, 84, 1, 0);
        obdSetPixel(pOBD, 82, 75, 1, 0);
        obdSetPixel(pOBD, 84, 78, 1, 0);
        obdRectangle(pOBD, 87, 68, 94, 84, 1, 0);
        obdDrawLine(pOBD, 90, 65, 90, 68, 1, 0); // Spire
        if (frame & 1)
        {
            obdSetPixel(pOBD, 89, 71, 1, 0);
            obdSetPixel(pOBD, 92, 75, 1, 0);
        }
        else
        {
            obdSetPixel(pOBD, 92, 71, 1, 0);
            obdSetPixel(pOBD, 89, 79, 1, 0);
        }
    }
    else if (env_profile == ENV_OUTDOORS)
    {
        // Outdoors: soaring mini bird + rounded garden bush with blooming blossom
        if (frame & 1)
        {
            obdDrawLine(pOBD, 83, 35, 86, 37, 1, 0);
            obdDrawLine(pOBD, 86, 37, 89, 35, 1, 0);
        }
        else
        {
            obdDrawLine(pOBD, 84, 38, 87, 36, 1, 0);
            obdDrawLine(pOBD, 87, 36, 90, 38, 1, 0);
        }
        // Clean hollow garden shrub at x=80..93, y=77..84
        obdDrawLine(pOBD, 82, 77, 91, 77, 1, 0);
        obdDrawLine(pOBD, 80, 79, 80, 84, 1, 0);
        obdDrawLine(pOBD, 93, 79, 93, 84, 1, 0);
        obdSetPixel(pOBD, 81, 78, 1, 0);
        obdSetPixel(pOBD, 92, 78, 1, 0);
        // Tiny swaying stem + bloom
        int sw = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 85, 84, 85, 79, 1, 0);
        obdSetPixel(pOBD, 84 + sw, 79, 1, 0);
        obdSetPixel(pOBD, 89, 80 + sw, 1, 0);
    }
    else if (env_profile == ENV_QUIET)
    {
        // Quiet Room: tranquil tea mug + subtle calm floating sparkle
        draw_tiny_sparkle(pOBD, 86, (frame & 1) ? 35 : 39);
        obdRectangle(pOBD, 83, 77, 89, 83, 1, 1);
        obdDrawLine(pOBD, 84, 77, 88, 77, 0, 0);
        obdDrawLine(pOBD, 90, 79, 91, 79, 1, 0);
        obdSetPixel(pOBD, 91, 80, 1, 0);
        obdDrawLine(pOBD, 90, 81, 91, 81, 1, 0);
        if (frame & 1)
            obdDrawLine(pOBD, 86, 72, 86, 74, 1, 0);
        else
            obdDrawLine(pOBD, 85, 71, 85, 73, 1, 0);
    }
    else
    {
        // ENV_HOME (Cozy Home baseline): music note/sparkle + swaying sprout + steaming mug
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

        int lean = (frame & 1) ? 1 : -1;
        obdDrawLine(pOBD, 77, 84, 77 + lean, 79, 1, 0);
        obdSetPixel(pOBD, 76 + lean, 79, 1, 0);
        obdSetPixel(pOBD, 78 + lean, 78, 1, 0);

        obdRectangle(pOBD, 82, 75, 90, 83, 1, 1);
        obdDrawLine(pOBD, 83, 75, 89, 75, 0, 0);
        obdDrawLine(pOBD, 91, 77, 93, 77, 1, 0);
        obdDrawLine(pOBD, 93, 77, 93, 81, 1, 0);
        obdDrawLine(pOBD, 91, 81, 93, 81, 1, 0);
        int sx = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 84 + sx, 66, 84 + sx, 69, 1, 0);
        obdDrawLine(pOBD, 85 - sx, 70, 85 - sx, 72, 1, 0);
        obdDrawLine(pOBD, 88 - sx, 65, 88 - sx, 67, 1, 0);
        obdDrawLine(pOBD, 87 + sx, 68, 87 + sx, 71, 1, 0);
    }

    // 4. Mid-Left Ambient Layer (x = 5..18, y = 49..63 — strictly between sun/moon & floor prop)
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
    else if (env_profile == ENV_HOME)
    {
        // Minimal floating wall shelf with 2 neat tiny books
        obdDrawLine(pOBD, 5, 57, 17, 57, 1, 0);
        obdRectangle(pOBD, 7, 51, 9, 56, 1, 1);
        obdRectangle(pOBD, 11, 52, 13, 56, 1, 0);
        if (amph & 1) obdSetPixel(pOBD, 15, 54, 1, 0);
    }
    else if (env_profile == ENV_DESK)
    {
        // Subtle animated music / focus wave above desk
        if (amph & 1)
            draw_music_note(pOBD, 8, 52);
        else
            draw_tiny_sparkle(pOBD, 11, 55);
    }
    else if (env_profile == ENV_TRANSIT)
    {
        // Crisp horizontal wind / motion dashes
        int sx = (amph & 1) ? 2 : 0;
        obdDrawLine(pOBD, 5 + sx, 52, 12 + sx, 52, 1, 0);
        obdDrawLine(pOBD, 8 - sx, 57, 15 - sx, 57, 1, 0);
    }
    else if (env_profile == ENV_QUIET)
    {
        // Soft calm drifting motes
        obdSetPixel(pOBD, 8 + (amph & 1) * 2, 52 + (amph & 2), 1, 0);
        obdSetPixel(pOBD, 14 - (amph & 1), 59 - (amph & 2), 1, 0);
    }
    else
    {
        // Outdoors: fluttering mini butterfly on breeze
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

static void draw_mood_icon_bw(OBDISP *pOBD, uint8_t mood, uint8_t playdate_active, uint8_t frame)
{
    const int ix = 84, iy = 15;
    if (playdate_active && mood != PET_MOOD_ALERT)
    {
        if (frame & 1)
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_heart_8x8, 8, 8, 1, ix, iy, 1);
        }
        else
        {
            draw_tiny_heart(pOBD, ix + 4, iy + 3);
        }
        return;
    }
    if (mood == PET_MOOD_HAPPY || mood == PET_MOOD_EATING)
    {
        if ((frame & 1) == 0)
        {
            obdDrawSprite(pOBD, (uint8_t *)icon_heart_8x8, 8, 8, 1, ix, iy, 1);
        }
        else
        {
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
            obdRectangle(pOBD, ix + 2, iy, ix + 5, iy + 7, 1, 1);
            obdDrawLine(pOBD, ix + 3, iy + 1, ix + 3, iy + 4, 0, 0);
            obdDrawLine(pOBD, ix + 4, iy + 1, ix + 4, iy + 4, 0, 0);
            obdSetPixel(pOBD, ix + 3, iy + 6, 0, 0);
            obdSetPixel(pOBD, ix + 4, iy + 6, 0, 0);
        }
    }
    else if (mood == PET_MOOD_HUNGRY)
    {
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

static void draw_floor_prop_bw(OBDISP *pOBD, uint8_t mood, uint8_t stage, uint8_t env_profile, int temp_c, uint8_t frame)
{
    // Left floor corner (x = 4..19, y = 68..84), safely below sun/moon and clear of cat
    if (mood == PET_MOOD_EATING)
    {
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
        obdRectangle(pOBD, 9, 76, 15, 84, 1, 0);
        obdDrawLine(pOBD, 10, 80, 14, 80, 1, 0);
        obdDrawLine(pOBD, 12, 72, 15, 75, 1, 0);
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
    else if (env_profile == ENV_HOME)
    {
        // Potted indoor plant on floor (x=8..16, y=73..84)
        obdRectangle(pOBD, 9, 79, 15, 84, 1, 1);
        obdDrawLine(pOBD, 8, 79, 16, 79, 1, 0);
        obdDrawLine(pOBD, 12, 78, 12, 74, 1, 0);
        int sw = (frame & 1) ? 1 : 0;
        obdDrawLine(pOBD, 12, 76, 9, 74 + sw, 1, 0);
        obdDrawLine(pOBD, 12, 75, 15, 73 - sw, 1, 0);
        obdSetPixel(pOBD, 12, 73, 1, 0);
    }
    else if (env_profile == ENV_DESK)
    {
        // Mini stack of notebook + pen/notebook bookmark on desk (x=7..16, y=76..84)
        obdRectangle(pOBD, 7, 81, 16, 84, 1, 1);
        obdRectangle(pOBD, 8, 77, 15, 80, 1, 0);
        obdDrawLine(pOBD, 10, 79, 13, 79, 1, 0);
        if (frame & 1) obdSetPixel(pOBD, 12, 74, 1, 0);
    }
    else if (env_profile == ENV_TRANSIT)
    {
        // Distant crisp left city skyline blocks (x=5..17, y=71..84)
        obdRectangle(pOBD, 5, 73, 10, 84, 1, 0);
        obdRectangle(pOBD, 11, 70, 16, 84, 1, 0);
        obdSetPixel(pOBD, 7, 76, 1, 0);
        obdSetPixel(pOBD, 8, 80, 1, 0);
        obdSetPixel(pOBD, 13, (frame & 1) ? 73 : 77, 1, 0);
        obdSetPixel(pOBD, 14, 79, 1, 0);
    }
    else if (env_profile == ENV_OUTDOORS)
    {
        // Crisp layered pine sapling on meadow (x=7..16, y=70..84)
        obdDrawLine(pOBD, 11, 82, 11, 84, 1, 0);
        obdDrawLine(pOBD, 7, 81, 15, 81, 1, 0);
        obdDrawLine(pOBD, 8, 79, 14, 79, 1, 0);
        obdDrawLine(pOBD, 8, 77, 14, 77, 1, 0);
        obdDrawLine(pOBD, 9, 75, 13, 75, 1, 0);
        obdDrawLine(pOBD, 10, 73, 12, 73, 1, 0);
        obdSetPixel(pOBD, 11, 71, 1, 0);
        // Fluttering leaf pixel beside pine
        obdSetPixel(pOBD, (frame & 1) ? 16 : 15, 82, 1, 0);
    }
    else
    {
        // Quiet Room: rolling / bouncing yarn ball
        static const int8_t bx[4] = {9, 12, 15, 12};
        static const int8_t by[4] = {80, 77, 80, 81};
        int cx = bx[frame & 3];
        int cy = by[frame & 3];
        obdRectangle(pOBD, cx - 2, cy - 2, cx + 2, cy + 2, 1, 1);
        obdSetPixel(pOBD, cx - 2, cy - 2, 0, 0);
        obdSetPixel(pOBD, cx + 2, cy - 2, 0, 0);
        obdSetPixel(pOBD, cx - 2, cy + 2, 0, 0);
        obdSetPixel(pOBD, cx + 2, cy + 2, 0, 0);
        if (frame & 1)
            obdDrawLine(pOBD, cx - 1, cy - 1, cx + 1, cy + 1, 0, 0);
        else
            obdDrawLine(pOBD, cx - 1, cy + 1, cx + 1, cy - 1, 0, 0);
        obdDrawLine(pOBD, 6, 84, cx - 1, 83, 1, 0);
    }
}

static void render_tamagotchi_bw(const tamagotchi_view_t *v, uint8_t *out_bw)
{
    const int cat_x = 21;
    const int cat_y = 30;
    const char *stage_str = (v->stage == PET_STAGE_CYBER) ? "CYBER"
                          : (v->stage == PET_STAGE_CAT)   ? "CAT"
                                                          : "KITTEN";
    char line_buf[48];

    obdCreateVirtualDisplay(&obd, epd_width, epd_height, epd_temp);
    obdFill(&obd, 0, 0);

    // Top bar: Time, Short DOW, dd-mm-yyyy Date, Battery%, BLE indicator, MAC/Tracker badge
    static const char *const dow_names[7] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
    int widx = v->tm_week % 7;
    if (widx < 0) widx += 7;
    int yr = v->tm_year;
    if (yr < 2000 || yr > 2099) yr = 2026;
    int mo = (v->tm_month >= 1 && v->tm_month <= 12) ? v->tm_month : 1;
    int dy = (v->tm_day >= 1 && v->tm_day <= 31) ? v->tm_day : 1;

    sprintf(line_buf, "%02d:%02d %s %02d-%02d-%04d %u%%",
            v->tm_hour, v->tm_min, dow_names[widx], dy, mo, yr, (unsigned)v->batt_pct);
    obdWriteString(&obd, 0, 2, 0, line_buf, FONT_6x8, 0, 0);

    if (v->ble_connected)
    {
        obdWriteString(&obd, 0, 154, 0, (v->frame & 1) ? "+BLE" : "*BLE", FONT_6x8, 0, 0);
    }

    if (!v->tracker_alert)
    {
        sprintf(line_buf, "S24_%02X%02X", mac_public[1], mac_public[0]);
        obdWriteString(&obd, 0, 198, 0, line_buf, FONT_6x8, 0, 0);
    }

    // Header divider + center vertical divider
    obdDrawLine(&obd, 0, 11, 249, 11, 1, 0);
    obdDrawLine(&obd, 99, 11, 99, 121, 1, 0);

    // Left panel: Stage label + Sky/Weather/Environment Props + Mood Icon + Floor Prop + Animated Cat + Ground + Captions
    obdWriteString(&obd, 0, 4, 2, (char *)stage_str, FONT_6x8, 0, 0);
    draw_scene_and_weather_props(&obd, v->tm_hour, v->disp_temp, v->mood, v->env_profile, v->playdate_active, v->playdate_friend_stage, v->frame);
    draw_mood_icon_bw(&obd, v->mood, v->playdate_active, v->frame);
    draw_floor_prop_bw(&obd, v->mood, v->stage, v->env_profile, v->disp_temp, v->frame);

    obdDrawSprite(&obd, (uint8_t *)cat_bw_sprites[v->pose], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 1);

    // Chilly weather reaction: cozy knit pom-pom beanie between ears + frosty breath / shivers (strictly clear of RED scarf)
    if (v->disp_temp < 15)
    {
        obdRectangle(&obd, cat_x + 17, cat_y + 2, cat_x + 31, cat_y + 6, 1, 1);
        obdDrawLine(&obd, cat_x + 18, cat_y + 1, cat_x + 30, cat_y + 1, 1, 0);
        obdDrawLine(&obd, cat_x + 17, cat_y + 5, cat_x + 31, cat_y + 5, 0, 0);
        obdSetPixel(&obd, cat_x + 20, cat_y + 3, 0, 0);
        obdSetPixel(&obd, cat_x + 24, cat_y + 3, 0, 0);
        obdSetPixel(&obd, cat_x + 28, cat_y + 3, 0, 0);
        int px = cat_x + ((v->frame & 1) ? 24 : 23);
        obdRectangle(&obd, px, cat_y - 1, px + 2, cat_y + 0, 1, 1);

        if (v->frame & 1)
        {
            obdDrawLine(&obd, cat_x + 41, cat_y + 19, cat_x + 43, cat_y + 19, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 18, cat_x + 42, cat_y + 20, 1, 0);
            obdSetPixel(&obd, cat_x + 45, cat_y + 16, 1, 0);
        }
        else
        {
            obdSetPixel(&obd, cat_x + 40, cat_y + 20, 1, 0);
            obdDrawLine(&obd, cat_x + 43, cat_y + 17, cat_x + 45, cat_y + 17, 1, 0);
            obdDrawLine(&obd, cat_x + 44, cat_y + 16, cat_x + 44, cat_y + 18, 1, 0);
        }

        if (v->pose != CAT_POSE_SLEEPING && (v->frame & 1))
        {
            obdDrawLine(&obd, cat_x + 6, cat_y + 13, cat_x + 6, cat_y + 16, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 13, cat_x + 42, cat_y + 16, 1, 0);
        }
    }
    else if (v->disp_temp > 30 && v->pose != CAT_POSE_SLEEPING)
    {
        int dy_sweat = (v->frame & 1) ? 13 : 10;
        obdSetPixel(&obd, cat_x + 42, cat_y + dy_sweat, 1, 0);
        obdRectangle(&obd, cat_x + 41, cat_y + dy_sweat + 1, cat_x + 43, cat_y + dy_sweat + 2, 1, 1);
        obdSetPixel(&obd, cat_x + 42, cat_y + dy_sweat + 1, 0, 0);
        if (v->frame & 1)
        {
            obdRectangle(&obd, cat_x + 23, cat_y + 22, cat_x + 25, cat_y + 23, 0, 1);
            obdSetPixel(&obd, cat_x + 24, cat_y + 23, 1, 0);
        }
    }
    else if (v->disp_temp >= 15 && v->disp_temp <= 30 && (v->pose == CAT_POSE_HAPPY || v->pose == CAT_POSE_CYBER))
    {
        if ((v->frame & 3) == 2)
        {
            draw_tiny_sparkle(&obd, cat_x + 44, cat_y + 12);
        }
    }

    if (v->pose == CAT_POSE_CYBER)
    {
        if (v->frame & 1)
        {
            draw_tiny_sparkle(&obd, cat_x + 39, cat_y + 0);
        }
        if ((v->frame & 3) == 0 || (v->frame & 3) == 2)
        {
            obdDrawLine(&obd, cat_x + 14, cat_y + 12, cat_x + 22, cat_y + 12, 0, 0);
            obdDrawLine(&obd, cat_x + 28, cat_y + 12, cat_x + 36, cat_y + 12, 0, 0);
        }
    }

    if (v->pose == CAT_POSE_HAPPY || v->pose == CAT_POSE_CYBER)
    {
        uint8_t sub = v->frame & 3;
        if (sub == 0)
        {
            obdDrawLine(&obd, cat_x + 14, cat_y + 49, cat_x + 17, cat_y + 49, 0, 0);
            obdSetPixel(&obd, cat_x + 11, cat_y + 0, 1, 0);
        }
        else if (sub == 1)
        {
            obdRectangle(&obd, cat_x + 15, cat_y + 13, cat_x + 21, cat_y + 19, 1, 1);
            obdSetPixel(&obd, cat_x + 16, cat_y + 17, 0, 0);
            obdSetPixel(&obd, cat_x + 17, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 18, cat_y + 15, 0, 0);
            obdSetPixel(&obd, cat_x + 19, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 20, cat_y + 17, 0, 0);

            obdRectangle(&obd, cat_x + 27, cat_y + 13, cat_x + 33, cat_y + 19, 1, 1);
            obdSetPixel(&obd, cat_x + 28, cat_y + 17, 0, 0);
            obdSetPixel(&obd, cat_x + 29, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 30, cat_y + 15, 0, 0);
            obdSetPixel(&obd, cat_x + 31, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 32, cat_y + 17, 0, 0);
        }
        else if (sub == 2)
        {
            obdRectangle(&obd, cat_x + 15, cat_y + 13, cat_x + 21, cat_y + 19, 1, 1);
            obdSetPixel(&obd, cat_x + 16, cat_y + 17, 0, 0);
            obdSetPixel(&obd, cat_x + 17, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 18, cat_y + 15, 0, 0);
            obdSetPixel(&obd, cat_x + 19, cat_y + 16, 0, 0);
            obdSetPixel(&obd, cat_x + 20, cat_y + 17, 0, 0);
            obdDrawLine(&obd, cat_x + 5, cat_y + 18, cat_x + 8, cat_y + 19, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 19, cat_x + 45, cat_y + 18, 1, 0);
            obdDrawLine(&obd, cat_x + 31, cat_y + 49, cat_x + 34, cat_y + 49, 0, 0);
        }
        else
        {
            obdDrawLine(&obd, cat_x + 5, cat_y + 18, cat_x + 8, cat_y + 19, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 19, cat_x + 45, cat_y + 18, 1, 0);
            obdSetPixel(&obd, cat_x + 38, cat_y + 0, 1, 0);
        }
    }
    else if (v->pose == CAT_POSE_EATING)
    {
        if (v->frame & 1)
        {
            obdRectangle(&obd, cat_x + 22, cat_y + 23, cat_x + 26, cat_y + 24, 1, 1);
            obdSetPixel(&obd, cat_x + 23, cat_y + 22, 1, 0);
            obdSetPixel(&obd, cat_x + 25, cat_y + 22, 1, 0);
        }
        else
        {
            obdDrawLine(&obd, cat_x + 5, cat_y + 18, cat_x + 8, cat_y + 19, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 19, cat_x + 45, cat_y + 18, 1, 0);
        }
    }
    else if (v->pose == CAT_POSE_SLEEPING)
    {
        if (v->frame & 1)
        {
            obdDrawLine(&obd, cat_x + 36, cat_y + 34, cat_x + 38, cat_y + 38, 1, 0);
            draw_tiny_z(&obd, cat_x + 42, cat_y + 6);
        }
        else
        {
            draw_tiny_z(&obd, cat_x + 39, cat_y + 11);
        }
        if (v->frame & 2)
        {
            obdSetPixel(&obd, cat_x + 45, cat_y + 44, 1, 0);
            obdSetPixel(&obd, cat_x + 46, cat_y + 44, 1, 0);
        }
    }
    else if (v->pose == CAT_POSE_STRESSED)
    {
        int dy_sweat = (v->frame & 1) ? 13 : 9;
        obdSetPixel(&obd, cat_x + 43, cat_y + dy_sweat, 1, 0);
        obdRectangle(&obd, cat_x + 42, cat_y + dy_sweat + 1, cat_x + 44, cat_y + dy_sweat + 2, 1, 1);
        obdSetPixel(&obd, cat_x + 43, cat_y + dy_sweat + 1, 0, 0);
        if (v->frame & 1)
        {
            obdDrawLine(&obd, cat_x + 4, cat_y + 18, cat_x + 6, cat_y + 18, 1, 0);
            obdDrawLine(&obd, cat_x + 43, cat_y + 20, cat_x + 45, cat_y + 20, 1, 0);
        }
    }
    else if (v->pose == CAT_POSE_ALERT)
    {
        int px = (v->frame & 1) ? 2 : 0;
        obdRectangle(&obd, cat_x + 15 + px, cat_y + 15, cat_x + 16 + px, cat_y + 17, 1, 1);
        obdRectangle(&obd, cat_x + 27 + px, cat_y + 15, cat_x + 28 + px, cat_y + 17, 1, 1);
        if (v->frame & 1)
        {
            obdSetPixel(&obd, cat_x + 11, cat_y + 0, 1, 0);
            obdDrawLine(&obd, cat_x + 42, cat_y + 18, cat_x + 45, cat_y + 17, 1, 0);
        }
        else
        {
            obdSetPixel(&obd, cat_x + 37, cat_y + 0, 1, 0);
            obdDrawLine(&obd, cat_x + 5, cat_y + 17, cat_x + 8, cat_y + 18, 1, 0);
        }
    }
    else if (v->pose == CAT_POSE_SAD)
    {
        if (v->mood == PET_MOOD_HUNGRY)
        {
            int ty = (v->frame & 1) ? 19 : 21;
            obdSetPixel(&obd, cat_x + 15, cat_y + ty, 0, 0);
            obdSetPixel(&obd, cat_x + 15, cat_y + ty + 1, 0, 0);
        }
        if (v->frame & 1)
        {
            obdDrawLine(&obd, cat_x + 46, cat_y + 42, cat_x + 47, cat_y + 40, 1, 0);
        }
    }

    if (v->pose == CAT_POSE_HAPPY || v->pose == CAT_POSE_EATING || v->pose == CAT_POSE_CYBER || v->pose == CAT_POSE_ALERT)
    {
        uint8_t tph = v->frame & 3;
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

    // Ground horizon + swaying grass & tiny pixel snail/critter (clean floor line, no bars)
    obdDrawLine(&obd, 6, 85, 92, 85, 1, 0);
    if (v->disp_temp < 15)
    {
        obdDrawLine(&obd, 22, 84, 26, 84, 1, 0);
        obdDrawLine(&obd, 23, 83, 25, 83, 1, 0);
        if (!v->playdate_active)
        {
            obdDrawLine(&obd, 70, 84, 74, 84, 1, 0);
        }
    }
    else
    {
        int gx = (v->frame & 1) ? 1 : -1;
        obdDrawLine(&obd, 25, 84, 25 + gx, 82, 1, 0);
        obdDrawLine(&obd, 27, 84, 27 + gx, 83, 1, 0);
        obdDrawLine(&obd, 29, 84, 29 + gx, 82, 1, 0);
        if (!v->playdate_active)
        {
            int sx = 66 + (int)(v->frame & 3);
            obdRectangle(&obd, sx, 82, sx + 2, 84, 1, 1);
            obdSetPixel(&obd, sx + 1, 83, 0, 0);
            obdSetPixel(&obd, sx + 3, 84, 1, 0);
            obdSetPixel(&obd, sx + 4, 83, 1, 0);
        }
    }

    obdWriteString(&obd, 0, 4, 11, (char *)pet_get_mood_caption_for(v->stage, v->mood, v->playdate_active, v->tracker_types, v->tracker_stalking), FONT_6x8, 0, 0);
    obdWriteString(&obd, 0, 4, 12, (char *)pet_get_env_label(v->env_profile), FONT_6x8, 0, 0);
    sprintf(line_buf, "RF:%u NFC:%u", (unsigned)v->total_rf_meals, (unsigned)v->nfc_taps);
    obdWriteString(&obd, 0, 4, 14, line_buf, FONT_6x8, 0, 0);

    // Right panel: Pet name, age, slim stat bars, RF crowd, per-brand counts, temp & XP/RSSI
    uint32_t mins = v->age_minutes;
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
    obdWriteString(&obd, 0, 105, 2, (char *)v->name, FONT_6x8, 0, 0);
    obdWriteString(&obd, 0, 178, 2, line_buf, FONT_6x8, 0, 0);
    obdDrawLine(&obd, 103, 26, 247, 26, 1, 0);

    obdWriteString(&obd, 0, 105, 4, (v->hunger < 25 && (v->frame & 1)) ? "!FOD" : "FOOD", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 135, 32, 82, 6, v->hunger, 1, 1);
    sprintf(line_buf, "%3u%%", (unsigned)v->hunger);
    obdWriteString(&obd, 0, 221, 4, line_buf, FONT_6x8, 0, 0);

    obdWriteString(&obd, 0, 105, 5, (v->happiness < 25 && (v->frame & 1)) ? "!JOY" : "JOY ", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 135, 40, 82, 6, v->happiness, 1, 1);
    sprintf(line_buf, "%3u%%", (unsigned)v->happiness);
    obdWriteString(&obd, 0, 221, 5, line_buf, FONT_6x8, 0, 0);

    obdWriteString(&obd, 0, 105, 6, (v->energy < 20 && (v->frame & 1)) ? "!ENG" : "ENGY", FONT_6x8, 0, 0);
    draw_stat_bar(&obd, 135, 48, 82, 6, v->energy, 1, 1);
    sprintf(line_buf, "%3u%%", (unsigned)v->energy);
    obdWriteString(&obd, 0, 221, 6, line_buf, FONT_6x8, 0, 0);

    obdDrawLine(&obd, 103, 58, 247, 58, 1, 0);

    sprintf(line_buf, "DEV:%u/%u", (unsigned)v->last_unique_devices, (unsigned)v->crowd_limit);
    obdWriteString(&obd, 0, 105, 8, line_buf, FONT_6x8, 0, 0);
    if (v->overcrowded)
    {
        if ((v->frame & 1) == 0)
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
        sprintf(line_buf, "STRS:%u%%", (unsigned)v->stress);
        obdWriteString(&obd, 0, 182, 8, line_buf, FONT_6x8, 0, 0);
    }

    sprintf(line_buf, "AP:%u SM:%u GG:%u OT:%u",
            (unsigned)v->brand_apple, (unsigned)v->brand_samsung,
            (unsigned)v->brand_google, (unsigned)v->brand_other);
    if (strlen(line_buf) > 23)
    {
        sprintf(line_buf, "A:%u S:%u G:%u O:%u",
                (unsigned)v->brand_apple, (unsigned)v->brand_samsung,
                (unsigned)v->brand_google, (unsigned)v->brand_other);
    }
    obdWriteString(&obd, 0, 105, 10, line_buf, FONT_6x8, 0, 0);

    obdDrawLine(&obd, 103, 91, 247, 91, 1, 0);

    const char *temp_zone = (v->disp_temp < 15) ? "CHILLY"
                          : (v->disp_temp > 30) ? "WARM"
                                                : "COZY";
    sprintf(line_buf, "TEMP:%dC %s", (int)v->disp_temp, temp_zone);
    obdWriteString(&obd, 0, 105, 12, line_buf, FONT_6x8, 0, 0);

    if (v->tracker_alert)
    {
        int trssi = (int)v->tracker_best_rssi;
        if (trssi < -99) trssi = -99;
        if (trssi > 0) trssi = 0;
        sprintf(line_buf, "TRK:%u %ddB XP:%u", (unsigned)v->tracker_count, trssi, (unsigned)v->xp);
    }
    else
    {
        sprintf(line_buf, "XP:%u  RSSI:%d", (unsigned)v->xp, (int)v->peak_rssi);
    }
    obdWriteString(&obd, 0, 105, 14, line_buf, FONT_6x8, 0, 0);

    // Clear every RED scarf/nose pixel at the very end so Red pixels stay White (1,1) in both prev & cur BW frames
    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[CAT_POSE_HAPPY], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, cat_x, cat_y, 0);

    FixBuffer(epd_temp, out_bw, epd_width, epd_height);
}

void epd_display_tamagotchi(struct date_time _time, uint16_t battery_mv, int16_t temperature, uint8_t full_or_partial)
{
    if (epd_update_state || epd_ble_is_busy())
        return;

    if (!epd_model)
        EPD_detect_model();

    uint32_t now_sec = get_unix_time();
    const rf_scan_stats_t *rf = rf_scanner_get_stats();
    uint8_t tracker_alert = rf_scanner_has_tracker_alert(now_sec);
    uint8_t batt_pct = get_battery_level(battery_mv);
    int8_t disp_temp = epd_temperature_is_read ? (int8_t)temperature : pet_runtime.last_temp_c;

    tamagotchi_view_t cur_view;
    memset(&cur_view, 0, sizeof(cur_view));
    cur_view.tm_year = _time.tm_year;
    cur_view.tm_month = _time.tm_month;
    cur_view.tm_day = _time.tm_day;
    cur_view.tm_week = _time.tm_week;
    cur_view.tm_hour = _time.tm_hour;
    cur_view.tm_min = _time.tm_min;
    cur_view.batt_pct = batt_pct;
    cur_view.ble_connected = ble_get_connected() ? 1 : 0;
    cur_view.tracker_alert = tracker_alert;
    cur_view.pose = select_cat_pose();
    cur_view.frame = anim_frame;
    cur_view.disp_temp = disp_temp;
    cur_view.stage = pet_state.stage;
    cur_view.mood = pet_state.mood;
    memcpy(cur_view.name, pet_state.name, sizeof(cur_view.name));
    cur_view.hunger = pet_state.hunger;
    cur_view.happiness = pet_state.happiness;
    cur_view.energy = pet_state.energy;
    cur_view.stress = pet_state.stress;
    cur_view.age_minutes = pet_state.age_minutes;
    cur_view.xp = pet_state.xp;
    cur_view.total_rf_meals = pet_state.total_rf_meals;
    cur_view.nfc_taps = pet_state.nfc_taps;
    cur_view.env_profile = rf->env_profile;
    cur_view.playdate_active = rf->playdate_active;
    cur_view.playdate_friend_stage = rf->playdate_friend_stage;
    cur_view.last_unique_devices = rf->last_unique_devices;
    cur_view.crowd_limit = rf->crowd_limit;
    cur_view.overcrowded = rf->overcrowded;
    cur_view.brand_apple = rf->brand_apple;
    cur_view.brand_samsung = rf->brand_samsung;
    cur_view.brand_google = rf->brand_google;
    cur_view.brand_other = rf->brand_other;
    cur_view.tracker_count = rf->tracker_count;
    cur_view.tracker_types = rf->tracker_types;
    cur_view.tracker_stalking = rf->tracker_stalking;
    cur_view.tracker_best_rssi = rf->tracker_best_rssi;
    cur_view.peak_rssi = rf->peak_rssi;

    // PASS 1: Render current Black/White plane into epd_buffer
    render_tamagotchi_bw(&cur_view, epd_buffer);

    // PASS 2: Render RED plane into epd_red_buffer (constant unless tracker alert badge state changes)
    obdFill(&obd, 0, 0);
    obdDrawSprite(&obd, (uint8_t *)cat_red_sprites[CAT_POSE_HAPPY], CAT_SPRITE_W, CAT_SPRITE_H, CAT_SPRITE_PITCH, 21, 30, 1);

    if (tracker_alert)
    {
        char tbadge[16];
        format_tracker_type_label(tbadge, cur_view.tracker_types, cur_view.tracker_stalking);
        int len = (int)strlen(tbadge);
        if (len > 7) len = 7;
        int text_w = (len > 0) ? (len * 6 - 1) : 0;
        int text_x = 247 - text_w;
        int pill_x1 = text_x - 11;
        if (pill_x1 < 182) pill_x1 = 182;

        obdRectangle(&obd, pill_x1, 0, 248, 8, 1, 1);
        obdSetPixel(&obd, pill_x1, 0, 0, 0);
        obdSetPixel(&obd, pill_x1, 8, 0, 0);
        obdSetPixel(&obd, 248, 0, 0, 0);
        obdSetPixel(&obd, 248, 8, 0, 0);

        int ix = pill_x1 + 5;
        obdRectangle(&obd, ix - 3, 1, ix + 3, 7, 0, 1);
        obdSetPixel(&obd, ix - 3, 1, 1, 0);
        obdSetPixel(&obd, ix + 3, 1, 1, 0);
        obdSetPixel(&obd, ix - 3, 7, 1, 0);
        obdSetPixel(&obd, ix + 3, 7, 1, 0);
        obdDrawLine(&obd, ix, 2, ix, 4, 1, 0);
        obdSetPixel(&obd, ix, 6, 1, 0);

        for (int ci = 0; ci < len; ci++)
        {
            uint8_t ch = (uint8_t)tbadge[ci];
            if (ch < 32 || ch > 126) ch = '?';
            const uint8_t *glyph = &ucSmallFont[(int)(ch - 32) * 5];
            int gx = text_x + ci * 6;
            for (int col = 0; col < 5; col++)
            {
                uint8_t bits = glyph[col];
                for (int row = 0; row < 7; row++)
                {
                    if (bits & (1u << row))
                    {
                        obdSetPixel(&obd, gx + col, 1 + row, 0, 0);
                    }
                }
            }
        }
    }

    FixBufferRed(epd_temp, epd_red_buffer, epd_width, epd_height);

    // Promote partial -> full ONLY on first draw, explicit full refresh, missing prev history, or actual RED pixel change
    uint32_t red_hash = fnv1a_32(epd_red_buffer, epd_buffer_size);
    uint8_t use_full = (full_or_partial || !has_drawn_once || !has_prev_view || (red_hash != last_red_hash)) ? 1 : 0;

    if (!use_full)
    {
        // Partial differential refresh: pass Cur BW -> 0x24 (epd_buffer) and Prev BW -> 0x26 (epd_red_buffer)
        render_tamagotchi_bw(&prev_view, epd_red_buffer);
    }

    EPD_Display(epd_buffer, epd_red_buffer, epd_buffer_size, use_full);

    prev_view = cur_view;
    has_prev_view = 1;
    has_drawn_once = 1;
    last_red_hash = red_hash;
    last_partial_refresh_sec = now_sec;
    if (use_full)
    {
        last_full_refresh_sec = now_sec;
        partial_updates_since_full = 0;
    }
    else
    {
        partial_updates_since_full++;
    }
    last_drawn_min = cur_view.tm_min;
    last_rf_devs_drawn = cur_view.last_unique_devices;
    anim_frame++;
}

void epd_display_char(uint8_t data)
{
    int i;
    epd_invalidate_partial_cache();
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
    if (epd_update_state || epd_ble_is_busy())
        return;

    switch (pet_runtime.display_mode)
    {
    case DISPLAY_MODE_PHOTO:
        epd_invalidate_partial_cache();
        if (pet_runtime.force_full_refresh || epd_wait_update)
        {
            pet_runtime.need_display_refresh = 0;
            pet_runtime.force_full_refresh = 0;
            epd_wait_update = 0;
            EPD_Display(epd_buffer, epd_temp, epd_buffer_size, 1);
        }
        // Stay on uploaded photo until timer expires or manual return
        break;

    case DISPLAY_MODE_SLIDESHOW:
        epd_invalidate_partial_cache();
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
        // Wait for active BLE scan window (~1.5s) to finish before starting an EPD refresh so scans aren't aborted early
        if (rf->scanning_active)
            break;

        uint32_t now_sec = get_unix_time();
        if (now_sec < last_full_refresh_sec)
            last_full_refresh_sec = now_sec;
        if (now_sec < last_partial_refresh_sec)
            last_partial_refresh_sec = now_sec;

        uint8_t rf_changed = (rf->last_unique_devices != last_rf_devs_drawn) ? 1 : 0;
        uint8_t live_interactive = (ble_get_connected() ||
                                    rf->playdate_active ||
                                    rf_scanner_has_tracker_alert(now_sec)) ? 1 : 0;

        uint32_t full_interval_sec = (uint32_t)pet_state.refresh_interval_min * 60u;
        if (full_interval_sec < 300u)
            full_interval_sec = 300u;
        if (pet_state.mood == PET_MOOD_SLEEPING && !live_interactive)
        {
            full_interval_sec *= 2u;
            if (full_interval_sec > 5400u)
                full_interval_sec = 5400u;
        }

        uint8_t do_full = (!has_drawn_once ||
                           pet_runtime.force_full_refresh ||
                           epd_wait_update ||
                           partial_updates_since_full >= 120u ||
                           (now_sec - last_full_refresh_sec) >= full_interval_sec) ? 1 : 0;

        uint8_t awake_or_live = (pet_state.mood != PET_MOOD_SLEEPING || live_interactive) ? 1 : 0;
        uint8_t activity = (pet_runtime.need_display_refresh ||
                            (awake_or_live && (rf->last_unique_devices > 0 || rf_changed || pet_state.mood != PET_MOOD_SLEEPING))) ? 1 : 0;

        uint8_t minute_changed = ((uint8_t)_time.tm_min != last_drawn_min) ? 1 : 0;
        uint32_t partial_period_sec = live_interactive ? 10u : 30u;
        // Coalesce idle daytime animations near minute boundary (:50..:59) so they combine with the upcoming :00 clock redraw
        uint8_t coalesce_min_edge = (!live_interactive && (uint8_t)_time.tm_sec >= 50u) ? 1u : 0u;
        uint8_t partial_due = (!coalesce_min_edge && (now_sec - last_partial_refresh_sec) >= partial_period_sec && activity) ? 1u : 0u;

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

