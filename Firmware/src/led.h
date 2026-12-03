#pragma once

#include <stdint.h>

typedef enum {
	LED_COLOR_OFF     = 0,
	LED_COLOR_RED     = 1,
	LED_COLOR_GREEN   = 2,
	LED_COLOR_BLUE    = 3,
	LED_COLOR_YELLOW  = 4,
	LED_COLOR_CYAN    = 5,
	LED_COLOR_MAGENTA = 6,
	LED_COLOR_WHITE   = 7,
} led_color_t;

void init_led(void);
void set_led_color(uint8_t color);
void led_blink_pulse(uint8_t color, uint16_t duration_us);
