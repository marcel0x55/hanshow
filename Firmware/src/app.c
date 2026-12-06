#include <stdint.h>
#include "tl_common.h"
#include "app.h"
#include "main.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "vendor/common/blt_common.h"

#include "battery.h"
#include "ble.h"
#include "flash.h"
#include "ota.h"
#include "epd.h"
#include "etime.h"
#include "epd_ble_service.h"
#include "rf_scanner.h"
#include "pet.h"
#include "nfc.h"
#include "led.h"

RAM uint8_t battery_level;
RAM uint16_t battery_mv;
RAM int16_t temperature;

static RAM uint32_t last_1s_sec = 0;
static RAM uint8_t epd_wakeup_armed = 0;

extern uint8_t AIR_TAG_OPEN;
extern settings_struct settings;

_attribute_ram_code_ void user_init_normal(void)
{
    random_generator_init();
    init_time();
    init_ble();
    init_flash();
    init_nfc();
    rf_scanner_init();
    pet_init();

    battery_mv = get_battery_mv();
    battery_level = get_battery_level(battery_mv);
    temperature = (int8_t)EPD_read_temp();
    set_adv_data(temperature * 10, battery_level, battery_mv);
    last_1s_sec = get_unix_time();
    led_blink_pulse(LED_COLOR_GREEN, 3000);
}

_attribute_ram_code_ void user_init_deepRetn(void)
{
    blc_ll_initBasicMCU();
    rf_set_power_level_index(RF_POWER_P3p01dBm);
    blc_ll_recoverDeepRetention();
    nfc_restore_gpio();
    ble_init_deepRetn();
}

_attribute_ram_code_ void main_loop(void)
{
    blt_sdk_main_loop();
    handler_time();

    uint32_t now_sec = get_unix_time();
    struct date_time cur_time = get_time();
    uint8_t epd_busy = epd_state_handler();
    uint8_t transfer_busy = (ble_get_ota_started() || epd_ble_is_busy()) ? 1 : 0;

    // 1-second tick for photo timer, slideshow progression, and NFC tap polling
    uint8_t tick_1s = (now_sec != last_1s_sec) ? 1 : 0;
    if (tick_1s)
    {
        last_1s_sec = now_sec;
        pet_tick_1s(now_sec, epd_busy);
    }

    uint8_t tamagotchi_active = (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI) ? 1 : 0;

    if (tamagotchi_active)
    {
        nfc_poll_irq(now_sec);
        rf_scanner_tick(now_sec, ble_get_connected() ? 1 : 0, (transfer_busy || epd_busy) ? 1 : 0, (uint8_t)cur_time.tm_hour);

        if (rf_scanner_consume_playdate())
        {
            pet_action_playdate();
            if (pet_state.led_mode > 0 && !epd_busy)
            {
                led_blink_pulse(LED_COLOR_MAGENTA, 25000);
            }
        }

        if (rf_scanner_consume_new_device())
        {
            if (pet_state.led_mode > 0 && !epd_busy)
            {
                led_blink_pulse(LED_COLOR_BLUE, 25000);
            }
        }

        if (rf_scanner_consume_env_changed())
        {
            pet_runtime.need_display_refresh = 1;
        }

        uint8_t window_done = rf_scanner_consume_window_done();
        if (tick_1s || window_done)
        {
            pet_sync_live_mood(now_sec, (uint8_t)cur_time.tm_hour, (int8_t)temperature, battery_level, ble_get_connected() ? 1 : 0);
        }

        if (window_done)
        {
            pet_runtime.rf_update_pending = 1;
            if (ble_get_connected() && !transfer_busy)
            {
                uint8_t telem[20];
                uint8_t tlen = pet_pack_telemetry(telem, now_sec);
                ble_send_rxtx_notify(telem, tlen);
                tlen = pet_pack_extended_telemetry(telem, now_sec);
                ble_send_rxtx_notify(telem, tlen);
                tlen = pet_pack_radar_telemetry(telem);
                ble_send_rxtx_notify(telem, tlen);
            }
        }
    }
    else
    {
        // Power-save in Photo/Slideshow mode: keep only RTC time & phone BLE control
        if (rf_scanner_get_stats()->scanning_active)
        {
            rf_scanner_stop_window(now_sec);
        }
    }

    uint8_t flag = 0;
    if (time_reached_period(Timer_CH_1, 30))
    {
        if (tamagotchi_active)
        {
            battery_mv = get_battery_mv();
            battery_level = get_battery_level(battery_mv);

            // Re-read SSD1680 temperature sensor only if >= 5 minutes elapsed since last EPD temp read
            if (!epd_busy && !transfer_busy)
            {
                temperature = (int8_t)EPD_refresh_temp_if_stale(now_sec, 300);
            }

            pet_tick_30s(now_sec, (uint8_t)cur_time.tm_hour, (int8_t)temperature, battery_mv, battery_level, ble_get_connected() ? 1 : 0);
        }

        set_adv_data(temperature * 10, battery_level, battery_mv);
        ble_send_battery(battery_level);
        ble_send_temp(temperature * 10);

        if (ble_get_connected() && !transfer_busy)
        {
            uint8_t telem[20];
            uint8_t tlen = pet_pack_telemetry(telem, now_sec);
            ble_send_rxtx_notify(telem, tlen);
            tlen = pet_pack_extended_telemetry(telem, now_sec);
            ble_send_rxtx_notify(telem, tlen);
            tlen = pet_pack_radar_telemetry(telem);
            ble_send_rxtx_notify(telem, tlen);
        }
        flag = 1;
    }

    if (AIR_TAG_OPEN && tamagotchi_active && !flag && time_reached_period(Timer_CH_3, 17))
    {
        set_air_tag_adv_data();
    }

    // Brief battery-saving RGB LED status pulse every 30s (or 10s in fast mode), Tamagotchi mode only
    if (tamagotchi_active && pet_state.led_mode > 0 && !epd_busy)
    {
        uint32_t led_period = (pet_state.led_mode == 2) ? 10 : 30;
        if (time_reached_period(Timer_CH_0, led_period))
        {
            uint8_t led_color = pet_get_status_led_color(now_sec, ble_get_connected() ? 1 : 0);
            led_blink_pulse(led_color, 5000);
        }
    }

    if (!transfer_busy)
    {
        epd_update(cur_time, battery_mv, temperature);
    }

    if (epd_state_handler())
    {
        // Suspend CPU (~250uA vs 4.5mA) while retaining EPD GPIO power/reset pins until EPD_BUSY signals idle
        if (!epd_wakeup_armed)
        {
            uint8_t busy_done_level = (epd_get_model() == 1) ? Level_High : Level_Low;
            cpu_set_gpio_wakeup(EPD_BUSY, busy_done_level, 1);
            epd_wakeup_armed = 1;
        }
        bls_pm_setWakeupSource(PM_WAKEUP_PAD);
        bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN);
    }
    else
    {
        if (epd_wakeup_armed)
        {
            cpu_set_gpio_wakeup(EPD_BUSY, Level_Low, 0);
            bls_pm_setWakeupSource(0);
            epd_wakeup_armed = 0;
        }
        if (transfer_busy)
        {
            bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN);
        }
        else if (rf_scanner_get_stats()->scanning_active || (tamagotchi_active && nfc_is_debouncing()))
        {
            bls_pm_setSuspendMask(SUSPEND_DISABLE);
        }
        else
        {
            blt_pm_proc();
        }
    }
}
