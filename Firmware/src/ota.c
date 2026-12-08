#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "drivers/8258/flash.h"
#include "ota.h"
#include "main.h"

#define OTA_BANK_START 0x20000 // 131kb about
#define OTA_MAX_SIZE 0x20000   // 131kb about

RAM uint8_t out_buffer[20] = {0};

RAM uint8_t ramd_to_flash_temp_buffer[0x100];
RAM uint16_t ram_position = 0;

RAM uint16_t crc_out = 0;

static uint16_t compute_ota_stage_crc(void)
{
	uint16_t sum = 0;
	for (int i = 0; i < OTA_MAX_SIZE; i += 0x100)
	{
		flash_read_page(OTA_BANK_START + i, sizeof(ramd_to_flash_temp_buffer), ramd_to_flash_temp_buffer);
		for (int c = 0; c < 0x100; c++)
		{
			sum += ramd_to_flash_temp_buffer[c];
		}
		wd_clear();
	}
	return sum;
}

_attribute_ram_code_ int custom_otaWrite(void *p)
{
	rf_packet_att_write_t *req = (rf_packet_att_write_t *)p;
	uint8_t *payload = &req->value;
	uint8_t data_len = (req->l2capLen >= 3) ? (uint8_t)(req->l2capLen - 3) : 0;
	uint32_t address = 0;
	if (data_len == 0)
		return 0;

	if (data_len >= 5)
	{
		address = ((uint32_t)payload[1] << 24) |
				  ((uint32_t)payload[2] << 16) |
				  ((uint32_t)payload[3] << 8) |
				  (uint32_t)payload[4];
	}

	switch (payload[0])
	{
	case 0: // reboot
		analog_write(SYS_DEEP_ANA_REG, analog_read(SYS_DEEP_ANA_REG) & (~SYS_NEED_REINIT_EXT32K));
		irq_disable();
		REG_ADDR8(0x6f) = 0x20;
		while (1)
		{
		}
		break;
	case 1: // erase 4KB sector in staging bank [0x20000 .. 0x3FFFF]
		crc_out = 0;
		if (address >= OTA_BANK_START && address < (OTA_BANK_START + OTA_MAX_SIZE))
		{
			flash_erase_sector(address);
		}
		memset(ramd_to_flash_temp_buffer, 0x00, sizeof(ramd_to_flash_temp_buffer));
		ram_position = 0;
		bls_att_pushNotifyData(OTA_CMD_OUT_DP_H, payload, data_len);
		break;
	case 2: // write up to 256B page to staging flash bank
		crc_out = 0;
		if (address >= OTA_BANK_START &&
			ram_position > 0 &&
			ram_position <= sizeof(ramd_to_flash_temp_buffer) &&
			address + ram_position <= (OTA_BANK_START + OTA_MAX_SIZE))
		{
			flash_write_page(address, ram_position, ramd_to_flash_temp_buffer);
		}
		memset(ramd_to_flash_temp_buffer, 0x00, sizeof(ramd_to_flash_temp_buffer));
		ram_position = 0;
		break;
	case 3: // append chunk into 256B staging RAM buffer
		crc_out = 0;
		if (data_len <= 1 || ram_position + (data_len - 1) > 0x100)
			return 0;
		memcpy(&ramd_to_flash_temp_buffer[ram_position], &payload[1], (data_len - 1));
		ram_position += (data_len - 1);
		break;
	case 4: // read real flash to verify
		crc_out = 0;
		if (address <= (0x80000u - sizeof(out_buffer)))
		{
			flash_read_page(address, sizeof(out_buffer), out_buffer);
			bls_att_pushNotifyData(OTA_CMD_OUT_DP_H, out_buffer, sizeof(out_buffer));
		}
		break;
	case 5: // read staging RAM buffer to verify
		crc_out = 0;
		if (address <= sizeof(ramd_to_flash_temp_buffer) - sizeof(out_buffer))
		{
			memcpy(out_buffer, &ramd_to_flash_temp_buffer[address], sizeof(out_buffer));
			bls_att_pushNotifyData(OTA_CMD_OUT_DP_H, out_buffer, sizeof(out_buffer));
		}
		break;
	case 6: // checksum staging bank
		crc_out = compute_ota_stage_crc();
		out_buffer[0] = 0x07;
		out_buffer[1] = (uint8_t)(crc_out >> 8);
		out_buffer[2] = (uint8_t)(crc_out & 0xFF);
		bls_att_pushNotifyData(OTA_CMD_OUT_DP_H, out_buffer, 3);
		break;
	case 7: // final flash if magic + checksum match incoming payload[5..6]
		if (data_len >= 7 && address == 0xC001CEED)
		{
			crc_out = compute_ota_stage_crc();
			if ((payload[5] == (uint8_t)(crc_out >> 8)) && (payload[6] == (uint8_t)(crc_out & 0xFF)))
			{
				write_ota_firmware_to_flash();
			}
			else
			{
				out_buffer[0] = 0x07;
				out_buffer[1] = 0xFF; // CRC mismatch error
				out_buffer[2] = (uint8_t)(crc_out >> 8);
				out_buffer[3] = (uint8_t)(crc_out & 0xFF);
				bls_att_pushNotifyData(OTA_CMD_OUT_DP_H, out_buffer, 4);
			}
		}
		break;
	}

	return 0;
}

_attribute_ram_code_ int write_ota_firmware_to_flash(void)
{
	irq_disable();
	wd_stop();
	uint32_t address = 0;
	while (address < OTA_MAX_SIZE)
	{
		flash_erase_sector(address);
		address += 0x1000;
	}
	address = 0;
	while (address < OTA_MAX_SIZE)
	{
		flash_read_page(OTA_BANK_START + address, 0x100, ramd_to_flash_temp_buffer);
		flash_write_page(address, 0x100, ramd_to_flash_temp_buffer);
		address += 0x100;
	}
	analog_write(SYS_DEEP_ANA_REG, analog_read(SYS_DEEP_ANA_REG) & (~SYS_NEED_REINIT_EXT32K));
	REG_ADDR8(0x6f) = 0x20;
	while (1)
	{
	}
}