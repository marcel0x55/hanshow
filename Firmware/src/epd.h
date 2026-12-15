#pragma once
#include "etime.h"
#define epd_height 128
#define epd_width 250
#define epd_buffer_size ((epd_height/8) * epd_width)

void set_EPD_model(uint8_t model_nr);
uint8_t epd_get_model(void);
void set_EPD_wait_flush(void);

void init_epd(void);
uint8_t EPD_read_temp(void);
uint8_t EPD_refresh_temp(void);
uint8_t EPD_refresh_temp_if_stale(uint32_t now_sec, uint32_t max_age_sec);
void EPD_Display(unsigned char *image, unsigned char *red_image, int size, uint8_t full_or_partial);
void epd_display_tiff(uint8_t *pData, int iSize);
void epd_set_sleep(void);
uint8_t epd_state_handler(void);
uint16_t epd_get_busy_poll_ms(void);
void epd_display_char(uint8_t data);
void epd_clear(void);

void epd_update(struct date_time _time, uint16_t battery_mv, int16_t temperature);
void epd_display_tamagotchi(struct date_time _time, uint16_t battery_mv, int16_t temperature, uint8_t full_or_partial);
void epd_invalidate_partial_cache(void);

