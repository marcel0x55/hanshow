#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "drivers/8258/flash.h"
#include "nfc.h"
#include "i2c.h"
#include "pet.h"
#include "etime.h"
#include "main.h"

static const uint8_t nfc_reset_seq[] = {0x03, 0xb5, 0xa0};
static const uint8_t nfc_type2_cc[4] = {0xE1, 0x10, 0x6D, 0x00};

static RAM uint8_t nfc_irq_armed = 0;
static RAM uint8_t nfc_low_active = 0;
static RAM uint32_t nfc_low_start_tick = 0;
static RAM uint32_t nfc_boot_guard_sec = 0;
static RAM uint32_t nfc_last_tap_sec = 0;
static uint8_t nfc_tlv_buf[480];

_attribute_ram_code_ void nfc_restore_gpio(void)
{
    gpio_write(NFC_CS, 1);
    gpio_set_func(NFC_CS, AS_GPIO);
    gpio_set_output_en(NFC_CS, 1);
    gpio_set_input_en(NFC_CS, 0);

    // gpio_init(0) resets PC4 input-enable register on deep-retention wakeup
    gpio_set_func(NFC_IRQ, AS_GPIO);
    gpio_set_output_en(NFC_IRQ, 0);
    gpio_set_input_en(NFC_IRQ, 1);
}

void init_nfc(void)
{
    uint8_t reset_cmd[sizeof(nfc_reset_seq)];
    memcpy(reset_cmd, nfc_reset_seq, sizeof(nfc_reset_seq));

    gpio_setup_up_down_resistor(NFC_CS, PM_PIN_PULLUP_10K);
    gpio_setup_up_down_resistor(NFC_IRQ, PM_PIN_PULLUP_10K);
    nfc_restore_gpio();

    gpio_write(NFC_CS, 0);
    sleep_us(500);
    send_i2c(NFC_I2C_ADDR, reset_cmd, sizeof(reset_cmd));
    gpio_write(NFC_CS, 1);
    sleep_us(500);

    nfc_irq_armed = 0;
    nfc_low_active = 0;
    nfc_low_start_tick = 0;
    nfc_last_tap_sec = 0;
    nfc_boot_guard_sec = get_unix_time() + 3;
}

bool nfc_write_bytes(uint16_t offset, const uint8_t *data, uint16_t len)
{
    if (!data || len == 0 || (uint32_t)offset + (uint32_t)len > NFC_EEPROM_SIZE)
        return false;

    uint16_t pos = 0;
    while (pos < len)
    {
        uint16_t cur_addr = (uint16_t)(offset + pos);
        uint16_t page_rem = (uint16_t)(NFC_PAGE_SIZE - (cur_addr & (NFC_PAGE_SIZE - 1)));
        uint16_t chunk = len - pos;
        if (chunk > page_rem)
            chunk = page_rem;

        gpio_write(NFC_CS, 0);
        sleep_us(200);
        i2c_write_reg16(NFC_I2C_ADDR, cur_addr, data + pos, chunk);
        gpio_write(NFC_CS, 1);
        wd_clear();
        sleep_us(5000); // EEPROM internal write cycle

        pos += chunk;
    }
    return true;
}

bool nfc_read_bytes(uint16_t offset, uint8_t *data, uint16_t len)
{
    if (!data || len == 0 || (uint32_t)offset + (uint32_t)len > NFC_EEPROM_SIZE)
        return false;

    uint16_t pos = 0;
    while (pos < len)
    {
        uint16_t chunk = len - pos;
        if (chunk > 32)
            chunk = 32;

        gpio_write(NFC_CS, 0);
        sleep_us(200);
        i2c_read_reg16(NFC_I2C_ADDR, (uint16_t)(offset + pos), data + pos, chunk);
        gpio_write(NFC_CS, 1);
        wd_clear();

        pos += chunk;
    }
    return true;
}

static void nfc_backup_user_area(const uint8_t *buf, uint16_t len)
{
    if (!buf || len == 0 || len > 512)
        return;
    flash_erase_sector(NFC_FLASH_BACKUP_ADDR);
    for (uint16_t off = 0; off < len; off += 256)
    {
        uint16_t chunk = (len - off > 256) ? 256 : (len - off);
        flash_write_page(NFC_FLASH_BACKUP_ADDR + off, chunk, (uint8_t *)(buf + off));
    }
}

bool nfc_write_ndef_uri(uint8_t uri_prefix_code, const char *uri, uint16_t uri_len)
{
    if (!uri && uri_len > 0)
        return false;

    // Max fits comfortably inside 480 bytes (well below 1008B user area)
    if (uri_len > 450)
        uri_len = 450;

    uint8_t *tlv = nfc_tlv_buf;
    uint16_t payload_len = (uint16_t)(1 + uri_len);
    uint16_t ndef_len;
    uint16_t tlv_idx = 0;

    // TLV Tag 0x03 (NDEF Message)
    tlv[tlv_idx++] = 0x03;

    if (payload_len <= 255)
    {
        ndef_len = (uint16_t)(4 + payload_len); // header(1) + typeLen(1) + payLen(1) + type(1) + payload
        if (ndef_len < 0xFF)
        {
            tlv[tlv_idx++] = (uint8_t)ndef_len;
        }
        else
        {
            tlv[tlv_idx++] = 0xFF;
            tlv[tlv_idx++] = (uint8_t)(ndef_len >> 8);
            tlv[tlv_idx++] = (uint8_t)(ndef_len & 0xFF);
        }
        tlv[tlv_idx++] = 0xD1; // MB=1, ME=1, SR=1, TNF=1 (Well-Known)
        tlv[tlv_idx++] = 0x01; // Type length
        tlv[tlv_idx++] = (uint8_t)payload_len;
        tlv[tlv_idx++] = 0x55; // 'U'
    }
    else
    {
        ndef_len = (uint16_t)(7 + payload_len); // header(1) + typeLen(1) + payLen(4) + type(1) + payload
        tlv[tlv_idx++] = 0xFF;
        tlv[tlv_idx++] = (uint8_t)(ndef_len >> 8);
        tlv[tlv_idx++] = (uint8_t)(ndef_len & 0xFF);
        tlv[tlv_idx++] = 0xC1; // MB=1, ME=1, SR=0, TNF=1 (Well-Known)
        tlv[tlv_idx++] = 0x01;
        tlv[tlv_idx++] = 0x00;
        tlv[tlv_idx++] = 0x00;
        tlv[tlv_idx++] = (uint8_t)(payload_len >> 8);
        tlv[tlv_idx++] = (uint8_t)(payload_len & 0xFF);
        tlv[tlv_idx++] = 0x55; // 'U'
    }

    tlv[tlv_idx++] = uri_prefix_code;
    if (uri_len > 0)
    {
        memcpy(&tlv[tlv_idx], uri, uri_len);
        tlv_idx += uri_len;
    }
    tlv[tlv_idx++] = 0xFE; // Terminator TLV

    if (!nfc_write_bytes(NFC_NDEF_CC_ADDR, nfc_type2_cc, sizeof(nfc_type2_cc)))
        return false;
    if (!nfc_write_bytes(NFC_NDEF_TLV_ADDR, tlv, tlv_idx))
        return false;

    nfc_backup_user_area(tlv, tlv_idx);
    return true;
}

bool nfc_write_ndef_text(const char *text, uint16_t text_len)
{
    if (!text && text_len > 0)
        return false;

    if (text_len > 440)
        text_len = 440;

    uint8_t *tlv = nfc_tlv_buf;
    uint16_t payload_len = (uint16_t)(3 + text_len); // status(1) + "en"(2) + text
    uint16_t ndef_len;
    uint16_t tlv_idx = 0;

    tlv[tlv_idx++] = 0x03;
    if (payload_len <= 255)
    {
        ndef_len = (uint16_t)(4 + payload_len);
        if (ndef_len < 0xFF)
        {
            tlv[tlv_idx++] = (uint8_t)ndef_len;
        }
        else
        {
            tlv[tlv_idx++] = 0xFF;
            tlv[tlv_idx++] = (uint8_t)(ndef_len >> 8);
            tlv[tlv_idx++] = (uint8_t)(ndef_len & 0xFF);
        }
        tlv[tlv_idx++] = 0xD1; // MB=1, ME=1, SR=1, TNF=1
        tlv[tlv_idx++] = 0x01; // Type length
        tlv[tlv_idx++] = (uint8_t)payload_len;
        tlv[tlv_idx++] = 0x54; // 'T'
    }
    else
    {
        ndef_len = (uint16_t)(7 + payload_len);
        tlv[tlv_idx++] = 0xFF;
        tlv[tlv_idx++] = (uint8_t)(ndef_len >> 8);
        tlv[tlv_idx++] = (uint8_t)(ndef_len & 0xFF);
        tlv[tlv_idx++] = 0xC1; // MB=1, ME=1, SR=0, TNF=1
        tlv[tlv_idx++] = 0x01;
        tlv[tlv_idx++] = 0x00;
        tlv[tlv_idx++] = 0x00;
        tlv[tlv_idx++] = (uint8_t)(payload_len >> 8);
        tlv[tlv_idx++] = (uint8_t)(payload_len & 0xFF);
        tlv[tlv_idx++] = 0x54; // 'T'
    }

    tlv[tlv_idx++] = 0x02; // UTF-8, lang code length = 2
    tlv[tlv_idx++] = 'e';
    tlv[tlv_idx++] = 'n';
    if (text_len > 0)
    {
        memcpy(&tlv[tlv_idx], text, text_len);
        tlv_idx += text_len;
    }
    tlv[tlv_idx++] = 0xFE; // Terminator TLV

    if (!nfc_write_bytes(NFC_NDEF_CC_ADDR, nfc_type2_cc, sizeof(nfc_type2_cc)))
        return false;
    if (!nfc_write_bytes(NFC_NDEF_TLV_ADDR, tlv, tlv_idx))
        return false;

    nfc_backup_user_area(tlv, tlv_idx);
    return true;
}

uint8_t nfc_is_debouncing(void)
{
    return nfc_low_active;
}

void nfc_poll_irq(uint32_t now_sec)
{
    if (nfc_boot_guard_sec > now_sec && (nfc_boot_guard_sec - now_sec) > 5u)
    {
        nfc_boot_guard_sec = now_sec + 3u;
    }
    if (now_sec < nfc_last_tap_sec)
    {
        nfc_last_tap_sec = 0;
    }

    // Wait until post-boot settle window passes before arming NFC field detect
    if (now_sec < nfc_boot_guard_sec)
    {
        nfc_low_active = 0;
        return;
    }

    uint8_t cur = gpio_read(NFC_IRQ) ? 1 : 0;
    if (cur)
    {
        nfc_low_active = 0;
        if (!nfc_irq_armed && (nfc_last_tap_sec == 0 || (now_sec - nfc_last_tap_sec) >= 5))
        {
            nfc_irq_armed = 1;
        }
        return;
    }

    if (!nfc_irq_armed)
    {
        nfc_low_active = 0;
        return;
    }

    // Require sustained 15ms active-LOW RF field detection to eliminate power/sleep glitches
    if (!nfc_low_active)
    {
        nfc_low_active = 1;
        nfc_low_start_tick = clock_time();
        return;
    }

    if (clock_time_exceed(nfc_low_start_tick, 15 * 1000))
    {
        nfc_low_active = 0;
        nfc_irq_armed = 0;
        nfc_last_tap_sec = now_sec;
        pet_action_nfc_tap();
    }
}
