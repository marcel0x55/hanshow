#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "drivers/8258/flash.h"
#include "led.h"
#include "main.h"

static RAM uint8_t led_pullups_done = 0;

_attribute_ram_code_ void init_led(void)
{
    if (!led_pullups_done)
    {
        gpio_setup_up_down_resistor(LED_BLUE, PM_PIN_PULLUP_1M);
        gpio_setup_up_down_resistor(LED_RED, PM_PIN_PULLUP_1M);
        gpio_setup_up_down_resistor(LED_GREEN, PM_PIN_PULLUP_1M);
        led_pullups_done = 1;
    }

    gpio_write(LED_BLUE, 1);
    gpio_set_func(LED_BLUE, AS_GPIO);
    gpio_set_output_en(LED_BLUE, 1);
    gpio_set_input_en(LED_BLUE, 0);

    gpio_write(LED_RED, 1);
    gpio_set_func(LED_RED, AS_GPIO);
    gpio_set_output_en(LED_RED, 1);
    gpio_set_input_en(LED_RED, 0);

    gpio_write(LED_GREEN, 1);
    gpio_set_func(LED_GREEN, AS_GPIO);
    gpio_set_output_en(LED_GREEN, 1);
    gpio_set_input_en(LED_GREEN, 0);
}

_attribute_ram_code_ void set_led_color(uint8_t color)
{
    uint8_t r = 1, g = 1, b = 1; // Active-LOW: 1 = off, 0 = on
    switch (color)
    {
    case LED_COLOR_RED:
        r = 0;
        break;
    case LED_COLOR_GREEN:
        g = 0;
        break;
    case LED_COLOR_BLUE:
        b = 0;
        break;
    case LED_COLOR_YELLOW:
        r = 0;
        g = 0;
        break;
    case LED_COLOR_CYAN:
        g = 0;
        b = 0;
        break;
    case LED_COLOR_MAGENTA:
        r = 0;
        b = 0;
        break;
    case LED_COLOR_WHITE:
        r = 0;
        g = 0;
        b = 0;
        break;
    case LED_COLOR_OFF:
    default:
        break;
    }
    gpio_write(LED_RED, r);
    gpio_write(LED_GREEN, g);
    gpio_write(LED_BLUE, b);
}

_attribute_ram_code_ void led_blink_pulse(uint8_t color, uint16_t duration_us)
{
    if (color == LED_COLOR_OFF || duration_us == 0)
        return;
    if (duration_us > 50000)
        duration_us = 50000;
    set_led_color(color);
    sleep_us(duration_us);
    set_led_color(LED_COLOR_OFF);
}
