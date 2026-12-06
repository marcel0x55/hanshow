#include "epd_ble_service.h"

#include <stdint.h>
#include "tl_common.h"
#include "stack/ble/ble.h"

#include "epd.h"
#include "ble.h"
#include "pet.h"
#include "nfc.h"

extern uint8_t epd_temp[epd_buffer_size];
extern uint8_t epd_buffer[epd_buffer_size];

#define ASSERT_MIN_LEN(val, min_len) \
	if ((val) < (min_len))           \
	{                                \
		return 0;                    \
	}

static RAM unsigned int byte_pos = 0;
static RAM uint8_t epd_ble_transfer_active = 0;

bool epd_ble_is_busy(void)
{
	return epd_ble_transfer_active != 0;
}

void epd_ble_reset_transfer(void)
{
	epd_ble_transfer_active = 0;
}

static uint32_t parse_duration_sec(const uint8_t *buf, unsigned int len)
{
	if (len >= 4)
	{
		return ((uint32_t)buf[0] << 24) |
			   ((uint32_t)buf[1] << 16) |
			   ((uint32_t)buf[2] << 8) |
			   ((uint32_t)buf[3]);
	}
	else if (len >= 2)
	{
		return ((uint32_t)buf[0] << 8) | ((uint32_t)buf[1]);
	}
	return 0;
}

int epd_ble_handle_write(void *p)
{
	rf_packet_att_write_t *req = (rf_packet_att_write_t *)p;
	uint8_t *payload = &req->value;
	unsigned int payload_len = (req->l2capLen >= 3) ? (req->l2capLen - 3) : 0;
	uint8_t out_buffer[20] = {0};

	ASSERT_MIN_LEN(payload_len, 1);

	switch (payload[0])
	{
	// Clear EPD image upload buffers
	case 0x00:
		ASSERT_MIN_LEN(payload_len, 2);
		memset(epd_buffer, payload[1], epd_buffer_size);
		memset(epd_temp, (payload_len >= 3) ? payload[2] : 0x00, epd_buffer_size);
		epd_ble_transfer_active = 1;
		ble_set_connection_speed(40);
		return 0;

	// Push uploaded buffer to display & enter Photo Mode (duration: 0=permanent, >0=seconds)
	case 0x01:
	{
		uint8_t full = (payload_len >= 2) ? payload[1] : 1;
		uint32_t duration_sec = (payload_len >= 4) ? parse_duration_sec(&payload[2], payload_len - 2) : 0;
		epd_ble_transfer_active = 0;
		ble_set_connection_speed(200);
		pet_enter_photo_mode(duration_sec);
		EPD_Display(epd_buffer, epd_temp, epd_buffer_size, full);
		return 0;
	}

	// Set byte_pos (TIFF size)
	case 0x02:
		ASSERT_MIN_LEN(payload_len, 3);
		byte_pos = ((unsigned int)payload[1] << 8) | payload[2];
		epd_ble_transfer_active = 1;
		return 0;

	// Write chunk to BW (0xFF) or RED (other) buffer
	case 0x03:
	{
		ASSERT_MIN_LEN(payload_len, 4);
		epd_ble_transfer_active = 1;
		unsigned int off = ((unsigned int)payload[2] << 8) | payload[3];
		unsigned int data_len = payload_len - 4;
		if ((off + data_len) > epd_buffer_size)
		{
			out_buffer[0] = 0x00;
			out_buffer[1] = 0x00;
			bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
			return 0;
		}
		if (payload[1] == 0xff)
		{
			memcpy(epd_buffer + off, payload + 4, data_len);
		}
		else
		{
			memcpy(epd_temp + off, payload + 4, data_len);
		}

		out_buffer[0] = (uint8_t)(payload_len >> 8);
		out_buffer[1] = (uint8_t)(payload_len & 0xff);
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
		return 0;
	}

	// Decode & display a TIFF image in permanent Photo Mode
	case 0x04:
		epd_ble_transfer_active = 0;
		ble_set_connection_speed(200);
		if (byte_pos == 0 || byte_pos > epd_buffer_size)
		{
			return 0;
		}
		pet_enter_photo_mode(0);
		epd_display_tiff(epd_buffer, (int)byte_pos);
		return 0;

	// Update Photo Mode auto-return timer in seconds (0 = permanent)
	case 0x05:
	{
		ASSERT_MIN_LEN(payload_len, 3);
		uint32_t duration_sec = parse_duration_sec(&payload[1], payload_len - 1);
		pet_set_photo_timeout(duration_sec);
		out_buffer[0] = 0x05;
		out_buffer[1] = 0x01;
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
		return 0;
	}

	// Erase flash photo/slideshow slot (0..11)
	case 0x10:
		ASSERT_MIN_LEN(payload_len, 2);
		pet_erase_photo_slot(payload[1]);
		out_buffer[0] = 0x10;
		out_buffer[1] = payload[1];
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
		return 0;

	// Save current uploaded BW (epd_buffer) + RED (epd_temp) into flash slot (0..11)
	case 0x11:
	{
		ASSERT_MIN_LEN(payload_len, 2);
		uint8_t slot = payload[1];
		bool ok = pet_save_photo_slot(slot, epd_buffer, epd_temp);
		epd_ble_transfer_active = 0;
		ble_set_connection_speed(200);
		out_buffer[0] = 0x11;
		out_buffer[1] = slot;
		out_buffer[2] = ok ? 1 : 0;
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 3);
		return 0;
	}

	// Load flash slot and display in Photo Mode with optional return timer (0 = permanent)
	case 0x12:
	{
		ASSERT_MIN_LEN(payload_len, 2);
		uint8_t slot = payload[1];
		uint32_t duration_sec = (payload_len >= 4) ? parse_duration_sec(&payload[2], payload_len - 2) : 0;
		if (pet_load_photo_slot(slot, epd_buffer, epd_temp))
		{
			pet_enter_photo_mode(duration_sec);
			EPD_Display(epd_buffer, epd_temp, epd_buffer_size, 1);
			out_buffer[2] = 1;
		}
		else
		{
			out_buffer[2] = 0;
		}
		out_buffer[0] = 0x12;
		out_buffer[1] = slot;
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 3);
		return 0;
	}

	// Start Slideshow Mode: [0x13][count][total_sec 4B BE][slide0_sec 2B BE]...
	case 0x13:
	{
		ASSERT_MIN_LEN(payload_len, 6);
		slideshow_config_t cfg;
		memset(&cfg, 0, sizeof(cfg));
		cfg.count = payload[1];
		if (cfg.count == 0 || cfg.count > PHOTO_MAX_SLOTS)
		{
			out_buffer[0] = 0x13;
			out_buffer[1] = 0;
			bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
			return 0;
		}
		cfg.total_duration_sec = ((uint32_t)payload[2] << 24) |
								 ((uint32_t)payload[3] << 16) |
								 ((uint32_t)payload[4] << 8) |
								 ((uint32_t)payload[5]);

		unsigned int idx = 6;
		for (uint8_t i = 0; i < cfg.count; i++)
		{
			uint16_t dur = 15; // default 15s per slide
			if (idx + 1 < payload_len)
			{
				dur = ((uint16_t)payload[idx] << 8) | payload[idx + 1];
				idx += 2;
			}
			if (dur < 5)
				dur = 5;
			cfg.slide_duration_sec[i] = dur;
		}
		bool ok = pet_start_slideshow(&cfg);
		out_buffer[0] = 0x13;
		out_buffer[1] = ok ? 1 : 0;
		out_buffer[2] = cfg.count;
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 3);
		return 0;
	}

	// Manually return from Photo or Slideshow mode back to Tamagotchi screen
	case 0x14:
		pet_stop_to_tamagotchi();
		out_buffer[0] = 0x14;
		out_buffer[1] = 0x01;
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
		return 0;

	// Write raw bytes to FM11NC08I NFC EEPROM: [0x20][off_hi][off_lo][bytes...]
	case 0x20:
	{
		ASSERT_MIN_LEN(payload_len, 4);
		uint16_t off = ((uint16_t)payload[1] << 8) | payload[2];
		uint16_t wlen = (uint16_t)(payload_len - 3);
		bool ok = nfc_write_bytes(off, &payload[3], wlen);
		out_buffer[0] = 0x20;
		out_buffer[1] = ok ? 1 : 0;
		out_buffer[2] = (uint8_t)(wlen & 0xFF);
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 3);
		return 0;
	}

	// Write NDEF message to FM11NC08I NFC chip:
	// type=0 (URI): [0x21][0x00][uri_prefix_code][utf8...]
	// type=1 (Text): [0x21][0x01][utf8...]
	case 0x21:
	{
		ASSERT_MIN_LEN(payload_len, 3);
		uint8_t ntype = payload[1];
		bool ok = false;
		if (ntype == 0 && payload_len >= 4)
		{
			ok = nfc_write_ndef_uri(payload[2], (const char *)&payload[3], (uint16_t)(payload_len - 3));
		}
		else if (ntype == 1)
		{
			ok = nfc_write_ndef_text((const char *)&payload[2], (uint16_t)(payload_len - 2));
		}
		out_buffer[0] = 0x21;
		out_buffer[1] = ok ? 1 : 0;
		bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 2);
		return 0;
	}

	// Read up to 16 bytes from FM11NC08I NFC EEPROM: [0x22][off_hi][off_lo][len]
	case 0x22:
	{
		ASSERT_MIN_LEN(payload_len, 4);
		uint16_t off = ((uint16_t)payload[1] << 8) | payload[2];
		uint8_t rlen = payload[3];
		if (rlen == 0)
			rlen = 1;
		if (rlen > 16)
			rlen = 16;
		out_buffer[0] = 0x22;
		out_buffer[1] = payload[1];
		out_buffer[2] = payload[2];
		if (nfc_read_bytes(off, &out_buffer[3], rlen))
		{
			bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, (uint8_t)(3 + rlen));
		}
		else
		{
			out_buffer[3] = 0;
			bls_att_pushNotifyData(EPD_BLE_CMD_OUT_DP_H, out_buffer, 4);
		}
		return 0;
	}

	default:
		return 0;
	}

	return 0;
}
