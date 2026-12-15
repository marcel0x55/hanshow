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
static RAM uint32_t last_batt_sample_sec = 0;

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
    last_batt_sample_sec = last_1s_sec;
    led_blink_pulse(LED_COLOR_GREEN, 3000);
    wd_set_interval_ms(15000, CLOCK_SYS_CLOCK_1MS);
    wd_clear();
    wd_start();
}

_attribute_ram_code_ void user_init_deepRetn(void)
{
    blc_ll_initBasicMCU();
    rf_set_power_level_index(RF_POWER_P0p04dBm);
    blc_ll_recoverDeepRetention();
    nfc_restore_gpio();
    wd_set_interval_ms(15000, CLOCK_SYS_CLOCK_1MS);
    wd_clear();
    wd_start();
}

_attribute_ram_code_ void main_loop(void)
{
    wd_clear();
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

    uint8_t send_pet_telem = 0;

    nfc_poll_irq(now_sec);

    if (tamagotchi_active)
    {
        rf_scanner_tick(now_sec, ble_get_connected() ? 1 : 0, (transfer_busy || epd_busy) ? 1 : 0, (uint8_t)cur_time.tm_hour);

        if (rf_scanner_consume_playdate())
        {
            pet_action_playdate();
            if (pet_state.led_mode > 0 && !epd_busy)
            {
                led_blink_pulse(LED_COLOR_MAGENTA, 4000);
            }
        }

        if (rf_scanner_consume_new_device())
        {
            if (pet_state.led_mode > 0 && !epd_busy)
            {
                led_blink_pulse(LED_COLOR_BLUE, 4000);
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
            send_pet_telem = 1;
        }
    }
    else
    {
        // Power-save in Photo/Slideshow mode: keep only RTC time, NFC responder & phone BLE control
        if (rf_scanner_get_stats()->scanning_active)
        {
            rf_scanner_stop_window(now_sec);
        }
    }

    uint8_t flag = 0;
    if (time_reached_period(Timer_CH_1, 30))
    {
        uint8_t conn = ble_get_connected() ? 1 : 0;
        if (tamagotchi_active)
        {
            uint32_t batt_period = conn ? 60u : 300u;
            if (now_sec < last_batt_sample_sec || (now_sec - last_batt_sample_sec) >= batt_period)
            {
                last_batt_sample_sec = now_sec;
                battery_mv = get_battery_mv();
                battery_level = get_battery_level(battery_mv);
            }

            // Re-read SSD1680 temperature sensor every 5m connected, 10m daytime idle, or 15m sleeping
            if (!epd_busy && !transfer_busy)
            {
                uint32_t temp_age = conn ? 300u : ((pet_state.mood == PET_MOOD_SLEEPING) ? 900u : 600u);
                temperature = (int8_t)EPD_refresh_temp_if_stale(now_sec, temp_age);
            }

            pet_tick_30s(now_sec, (uint8_t)cur_time.tm_hour, (int8_t)temperature, battery_mv, battery_level, conn);
        }
        else if (now_sec < last_batt_sample_sec || (now_sec - last_batt_sample_sec) >= 1800u)
        {
            last_batt_sample_sec = now_sec;
            battery_mv = get_battery_mv();
            battery_level = get_battery_level(battery_mv);
        }

        set_adv_data(temperature * 10, battery_level, battery_mv);
        ble_send_battery(battery_level);
        ble_send_temp(temperature * 10);
        send_pet_telem = 1;
        flag = 1;
    }

    if (send_pet_telem && ble_get_connected() && !transfer_busy)
    {
        uint8_t telem[20];
        uint8_t tlen = pet_pack_telemetry(telem, now_sec);
        ble_send_rxtx_notify(telem, tlen);
        tlen = pet_pack_extended_telemetry(telem, now_sec);
        ble_send_rxtx_notify(telem, tlen);
        tlen = pet_pack_radar_telemetry(telem);
        ble_send_rxtx_notify(telem, tlen);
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
            led_blink_pulse(led_color, 2000);
        }
    }

    if (!transfer_busy)
    {
        epd_update(cur_time, battery_mv, temperature);
    }

    uint8_t epd_still_busy = epd_state_handler();
    pet_flush_pending_save((epd_still_busy || transfer_busy || rf_scanner_get_stats()->scanning_active || nfc_is_debouncing()) ? 1u : 0u);

    if (rf_scanner_get_stats()->scanning_active || nfc_is_debouncing())
    {
        // Keep MCU active during RF scan window or active NFC RF session
        bls_pm_setAppWakeupLowPower(0, 0);
        bls_pm_setSuspendMask(SUSPEND_DISABLE);
    }
    else if (transfer_busy || epd_still_busy)
    {
        // Suspend MCU (SRAM & GPIOs latched) during EPD waveform wait or active BLE transfer (~0.12mA vs ~3.8mA active)
        bls_pm_setWakeupSource(nfc_can_pad_wakeup() ? PM_WAKEUP_PAD : 0);
        if (epd_still_busy && !transfer_busy)
        {
            uint16_t poll_ms = epd_get_busy_poll_ms();
            if (poll_ms > 0)
            {
                bls_pm_setAppWakeupLowPower(clock_time() + (uint32_t)poll_ms * CLOCK_16M_SYS_TIMER_CLK_1MS, 1);
            }
            else
            {
                bls_pm_setAppWakeupLowPower(0, 0);
            }
        }
        else
        {
            bls_pm_setAppWakeupLowPower(0, 0);
        }
        bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN);
    }
    else
    {
        bls_pm_setAppWakeupLowPower(0, 0);
        bls_pm_setWakeupSource(nfc_can_pad_wakeup() ? PM_WAKEUP_PAD : 0);
        blt_pm_proc();
    }
    wd_clear();
}
