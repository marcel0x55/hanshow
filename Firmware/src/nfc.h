#pragma once
#include <stdint.h>
#include "tl_common.h"
#include "main.h"

#define NFC_I2C_ADDR            0xAE
#define NFC_EEPROM_SIZE         1024
#define NFC_PAGE_SIZE           16
#define NFC_NDEF_CC_ADDR        0x000C
#define NFC_NDEF_TLV_ADDR       0x0010
#define NFC_FLASH_BACKUP_ADDR   0x61000
#define NFC_T4T_BUF_MAX         480

void init_nfc(void);
void nfc_restore_gpio(void);
uint8_t nfc_is_debouncing(void);
uint8_t nfc_can_pad_wakeup(void);
bool nfc_write_bytes(uint16_t offset, const uint8_t *data, uint16_t len);
bool nfc_read_bytes(uint16_t offset, uint8_t *data, uint16_t len);
bool nfc_write_ndef_uri(uint8_t uri_prefix_code, const char *uri, uint16_t uri_len);
bool nfc_write_ndef_text(const char *text, uint16_t text_len);
void nfc_poll_irq(uint32_t now_sec);
