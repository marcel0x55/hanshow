#include <stdint.h>
#include "main.h"
#include "epd.h"
#include "tl_common.h"
#include "stack/ble/ble.h"
#include "vendor/common/blt_common.h"

#include "etime.h"
#include "flash.h"
#include "pet.h"
#include "rf_scanner.h"

extern settings_struct settings;

#define testPin GPIO_PD3

static void push_pet_telemetry(void)
{
	uint8_t telem[20];
	uint32_t now_sec = get_unix_time();
	uint8_t len = pet_pack_telemetry(telem, now_sec);
	ble_send_rxtx_notify(telem, len);

	len = pet_pack_extended_telemetry(telem, now_sec);
	ble_send_rxtx_notify(telem, len);

	len = pet_pack_name_telemetry(telem);
	ble_send_rxtx_notify(telem, len);

	len = pet_pack_radar_telemetry(telem);
	ble_send_rxtx_notify(telem, len);
}

void cmd_parser(void *p)
{
	rf_packet_att_data_t *req = (rf_packet_att_data_t *)p;
	rf_packet_att_write_t *wreq = (rf_packet_att_write_t *)p;
	uint16_t dat_len = (wreq->l2capLen >= 3) ? (uint16_t)(wreq->l2capLen - 3) : 0;
	if (dat_len == 0)
		return;

	uint8_t inData = req->dat[0];
	if (inData == 0xFF)
	{
		gpio_set_func(testPin, AS_GPIO);
		gpio_set_output_en(testPin, 1);
		gpio_set_input_en(testPin, 0);
		sleep_ms(500);
	}
	else if (inData == 0xCC)
	{
		gpio_set_func(GPIO_PD2, AS_GPIO);
		gpio_set_output_en(GPIO_PD2, 1);
		gpio_set_input_en(GPIO_PD2, 0);
		sleep_ms(500);
	}
	else if (inData == 0x0F)
	{
		settings.advertising_temp_C_or_F = true;
	}
	else if (inData == 0x0C)
	{
		settings.advertising_temp_C_or_F = false;
	}
	else if (inData == 0xB1 && dat_len >= 2)
	{
		epd_display_char(req->dat[1]);
	}
	else if (inData == 0xB0)
	{
		settings.show_batt_enabled = false;
	}
	else if (inData == 0xA0 || inData == 0xA1 || inData == 0xA2)
	{
		settings.blinking_smiley = false;
		settings.comfort_smiley = false;
	}
	else if (inData == 0xA3)
	{
		settings.blinking_smiley = false;
		settings.comfort_smiley = true;
	}
	else if (inData == 0xAB)
	{
		settings.blinking_smiley = true;
	}
	else if (inData == 0xFE && dat_len >= 2)
	{
		settings.advertising_interval = req->dat[1];
	}
	else if (inData == 0xFA && dat_len >= 2)
	{
		settings.temp_offset = req->dat[1];
	}
	else if (inData == 0xFC && dat_len >= 2)
	{
		settings.temp_alarm_point = req->dat[1];
		if (settings.temp_alarm_point == 0)
			settings.temp_alarm_point = 1;
	}
	else if (inData == 0xDD && dat_len >= 10)
	{
		uint32_t new_time = ((uint32_t)req->dat[1] << 24) |
							((uint32_t)req->dat[2] << 16) |
							((uint32_t)req->dat[3] << 8) |
							((uint32_t)req->dat[4]);
		set_time(new_time, (uint16_t)((req->dat[5] << 8) | req->dat[6]), req->dat[7], req->dat[8], req->dat[9]);
		pet_runtime.need_display_refresh = 1;
		push_pet_telemetry();
	}
	else if (inData == 0xDE)
	{
		reset_settings_to_default();
		save_settings_to_flash();
	}
	else if (inData == 0xDF)
	{
		save_settings_to_flash();
		pet_save_to_flash();
	}
	else if (inData == 0xE0 && dat_len >= 2)
	{
		set_EPD_model(req->dat[1]);
	}
	else if (inData == 0xE1 && dat_len >= 2)
	{
		uint8_t mode = req->dat[1];
		if (mode == 0 || mode == 1 || mode == 2)
		{
			pet_enter_tamagotchi_mode();
		}
		else if (mode == 3)
		{
			pet_enter_photo_mode(0);
		}
		else if (mode == 4)
		{
			pet_start_slideshow(&slideshow_cfg);
		}
		push_pet_telemetry();
	}
	else if (inData == 0xE2)
	{
		set_EPD_wait_flush();
		pet_runtime.need_display_refresh = 1;
		pet_runtime.force_full_refresh = 1;
	}
	// ================= Tamagotchi Commands (0xC0..0xC8) =================
	else if (inData == 0xC0) // Pet the cat
	{
		pet_action_pet();
		push_pet_telemetry();
	}
	else if (inData == 0xC1) // Give RF treat
	{
		pet_action_treat();
		push_pet_telemetry();
	}
	else if (inData == 0xC2 && dat_len >= 3) // Set name: [0xC2][len][chars...]
	{
		uint8_t nlen = req->dat[1];
		if (nlen > (uint8_t)(dat_len - 2))
			nlen = (uint8_t)(dat_len - 2);
		pet_set_name((const char *)&req->dat[2], nlen);
		push_pet_telemetry();
	}
	else if (inData == 0xC3 && dat_len >= 2) // LED blink mode (0=off, 1=30s, 2=10s)
	{
		pet_set_led_mode(req->dat[1]);
		pet_save_to_flash();
		push_pet_telemetry();
	}
	else if (inData == 0xC4 && dat_len >= 2) // RF overcrowding limit
	{
		rf_scanner_set_crowd_limit(req->dat[1]);
		pet_state.crowd_limit = rf_scanner_get_stats()->crowd_limit;
		pet_save_to_flash();
		push_pet_telemetry();
	}
	else if (inData == 0xC5 && dat_len >= 2) // Tamagotchi EPD refresh interval (minutes)
	{
		pet_set_refresh_interval(req->dat[1]);
		pet_save_to_flash();
		push_pet_telemetry();
	}
	else if (inData == 0xC6) // Query Tamagotchi telemetry
	{
		push_pet_telemetry();
	}
	else if (inData == 0xC7) // Reset pet progress
	{
		pet_reset();
		pet_save_to_flash();
		pet_runtime.need_display_refresh = 1;
		push_pet_telemetry();
	}
	else if (inData == 0xC8) // Trigger immediate BLE RF scan window (Tamagotchi mode)
	{
		if (pet_runtime.display_mode == DISPLAY_MODE_TAMAGOTCHI)
		{
			rf_scanner_start_window(get_unix_time(), ble_get_connected() ? 1 : 0);
		}
		else
		{
			push_pet_telemetry();
		}
	}
	else if (inData == 0xCE) // Clear all trusted trackers
	{
		pet_action_clear_trusted();
		push_pet_telemetry();
	}
	else if (inData == 0xCF && dat_len >= 7) // Trust tracker MAC: [0xCF][mac0..5]
	{
		pet_action_trust_tracker(&req->dat[1]);
		push_pet_telemetry();
	}
}
