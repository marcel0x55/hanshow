#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "drivers/8258/flash.h"
#include "nfc.h"
#include "i2c.h"
#include "pet.h"
#include "etime.h"
#include "epd.h"
#include "ble.h"
#include "epd_ble_service.h"
#include "main.h"

// FM11NC08I volatile register map (16-bit I2C addressing)
#define FM11_REG_USER_CFG0      0xFFE0u
#define FM11_REG_USER_CFG1      0xFFE1u
#define FM11_REG_USER_CFG2      0xFFE2u
#define FM11_REG_RESET_SILENCE  0xFFE6u
#define FM11_REG_FIFO_ACCESS    0xFFF0u
#define FM11_REG_FIFO_FLUSH     0xFFF1u
#define FM11_REG_FIFO_WORDCNT   0xFFF2u
#define FM11_REG_RF_STATUS      0xFFF3u
#define FM11_REG_RF_TXEN        0xFFF4u
#define FM11_REG_RF_BAUD        0xFFF5u
#define FM11_REG_RF_RATS        0xFFF6u
#define FM11_REG_MAIN_IRQ       0xFFF7u
#define FM11_REG_FIFO_IRQ       0xFFF8u
#define FM11_REG_AUX_IRQ        0xFFF9u
#define FM11_REG_MAIN_IRQ_MASK  0xFFFAu
#define FM11_REG_FIFO_IRQ_MASK  0xFFFBu
#define FM11_REG_AUX_IRQ_MASK   0xFFFCu

#define FM11_EEPROM_ATS_TB_ADDR 0x03B5u
#define FM11_ATS_TB_FWI10       0xA0u

// MAIN_IRQ bits (clear-on-read)
#define FM11_MAIN_IRQ_RFPOWER   0x80u
#define FM11_MAIN_IRQ_ACTIVE    0x40u
#define FM11_MAIN_IRQ_RX_START  0x20u
#define FM11_MAIN_IRQ_RX_DONE   0x10u
#define FM11_MAIN_IRQ_TX_DONE   0x08u
#define FM11_MAIN_IRQ_ARBIT     0x04u
#define FM11_MAIN_IRQ_FIFO      0x02u
#define FM11_MAIN_IRQ_AUX       0x01u

// FIFO_IRQ bits (clear-on-read)
#define FM11_FIFO_IRQ_WL        0x08u
#define FM11_FIFO_IRQ_OVF       0x04u
#define FM11_FIFO_IRQ_FULL      0x02u
#define FM11_FIFO_IRQ_EMPTY     0x01u

// AUX_IRQ error bits
#define FM11_AUX_IRQ_PARITY_ERR 0x20u
#define FM11_AUX_IRQ_CRC_ERR    0x10u
#define FM11_AUX_IRQ_FRAME_ERR  0x08u

// IRQ masks: 0 = enabled, 1 = masked
// Enable RfPower(7), Active(6), RxStart(5), RxDone(4), Fifo(1); mask TxDone(3), Arbit(2), Aux(0)
#define FM11_MAIN_IRQ_MASK_VAL  0x0Du
// Enable WaterLevel(3) and Overflow(2)
#define FM11_FIFO_IRQ_MASK_VAL  0xF3u
#define FM11_AUX_IRQ_MASK_VAL   0xFFu

#define FM11_RF_TXEN_SEND       0x55u
#define FM11_RF_TXEN_IDLE_RX    0x77u

#define T4T_FILE_NONE           0
#define T4T_FILE_CC             1
#define T4T_FILE_NDEF           2

static const uint8_t nfc_type2_cc[4] = {0xE1, 0x10, 0x6D, 0x00};

// NFC Forum Type 4 Tag v2.0 NDEF Application AID
static const uint8_t t4t_ndef_aid[7] = {0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01};

// Capability Container (E103): 15 bytes, MLe=255, MLc=255, NDEF File=E104 (480B max), read-only
static const uint8_t t4t_cc_file[15] = {
    0x00, 0x0F,
    0x20,
    0x00, 0xFF,
    0x00, 0xFF,
    0x04, 0x06, 0xE1, 0x04, 0x01, 0xE0, 0x00, 0xFF
};

// Default fallback NDEF Text record ("Stellar-M3N") if both Flash and EEPROM are blank
static const uint8_t t4t_default_ndef[] = {
    0xD1, 0x01, 0x0E, 0x54, 0x02, 'e', 'n',
    'S', 't', 'e', 'l', 'l', 'a', 'r', '-', 'M', '3', 'N'
};

// Small retention state preserved across Deep Retention Sleep (~22 bytes total)
static RAM uint8_t nfc_session_active = 0;
static RAM uint8_t nfc_tap_counted_session = 0;
static RAM uint8_t nfc_pad_wakeup_blocked = 0;
static RAM uint8_t nfc_eeprom_dirty = 0;
static RAM uint32_t nfc_dirty_sec = 0;
static RAM uint32_t nfc_session_start_tick = 0;
static RAM uint32_t nfc_session_last_tick = 0;
static RAM uint32_t nfc_boot_guard_sec = 0;
static RAM uint32_t nfc_last_tap_sec = 0;

// Non-retention working buffers (cost 0 bytes of retention SRAM; held active during session via SUSPEND_DISABLE)
static uint8_t nfc_tlv_buf[NFC_T4T_BUF_MAX];
static uint8_t t4t_ndef_buf[NFC_T4T_BUF_MAX];
static uint16_t t4t_ndef_len = 0;
static uint8_t t4t_ndef_loaded = 0;
static uint8_t t4t_app_selected = 0;
static uint8_t t4t_selected_file = T4T_FILE_NONE;

static uint8_t rx_pkt_buf[264];
static uint16_t rx_pkt_len = 0;
static uint8_t rx_in_progress = 0;

static uint8_t apdu_rx_buf[264];
static uint16_t apdu_rx_len = 0;

static uint8_t apdu_tx_buf[264];
static uint16_t apdu_tx_len = 0;
static uint16_t apdu_tx_off = 0;
static uint16_t apdu_tx_last_off = 0;
static uint16_t apdu_tx_last_len = 0;

static uint16_t current_frame_size = 128;
static uint8_t iso_block_num = 1;
static uint8_t iso_has_cid = 0;
static uint8_t iso_cid = 0;
static uint8_t cs_is_low = 0;

static void fm11_cs_acquire(void)
{
    if (!cs_is_low)
    {
        gpio_write(NFC_CS, 0);
        sleep_us(300);
        cs_is_low = 1;
    }
}

static void fm11_cs_release(void)
{
    if (cs_is_low)
    {
        gpio_write(NFC_CS, 1);
        cs_is_low = 0;
    }
}

static uint8_t fm11_read_reg(uint16_t reg)
{
    uint8_t val = 0;
    i2c_read_reg16(NFC_I2C_ADDR, reg, &val, 1);
    return val;
}

static void fm11_write_reg(uint16_t reg, uint8_t val)
{
    i2c_write_reg16(NFC_I2C_ADDR, reg, &val, 1);
}

static void fm11_configure_volatile_regs(bool force_idle_rx)
{
    uint8_t cfg0 = fm11_read_reg(FM11_REG_USER_CFG0);
    if (cfg0 != 0xFF && (cfg0 & 0x11u) != 0x11u)
    {
        // Bit 4 = active-LOW IRQ mode, Bit 0 = NC channel pass-through mode
        fm11_write_reg(FM11_REG_USER_CFG0, (uint8_t)(cfg0 | 0x11u));
    }

    uint8_t cfg1 = fm11_read_reg(FM11_REG_USER_CFG1);
    if (cfg1 != 0xFF && (cfg1 & 0x0Cu) != 0x00u)
    {
        // Bits [3:2] = 00 -> ISO 14443-4 mode
        fm11_write_reg(FM11_REG_USER_CFG1, (uint8_t)(cfg1 & (uint8_t)~0x0Cu));
    }

    fm11_write_reg(FM11_REG_MAIN_IRQ_MASK, FM11_MAIN_IRQ_MASK_VAL);
    fm11_write_reg(FM11_REG_FIFO_IRQ_MASK, FM11_FIFO_IRQ_MASK_VAL);
    fm11_write_reg(FM11_REG_AUX_IRQ_MASK, FM11_AUX_IRQ_MASK_VAL);

    if (force_idle_rx)
    {
        fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
        fm11_write_reg(FM11_REG_RF_TXEN, FM11_RF_TXEN_IDLE_RX);
        (void)fm11_read_reg(FM11_REG_MAIN_IRQ);
        (void)fm11_read_reg(FM11_REG_FIFO_IRQ);
        (void)fm11_read_reg(FM11_REG_AUX_IRQ);
    }
}

static uint16_t fsdi_to_frame_size(uint8_t fsdi)
{
    switch (fsdi & 0x0Fu)
    {
    case 0: return 16;
    case 1: return 24;
    case 2: return 32;
    case 3: return 40;
    case 4: return 48;
    case 5: return 64;
    case 6: return 96;
    case 7: return 128;
    default: return 256;
    }
}

static uint8_t parse_type2_tlv_to_ndef(const uint8_t *tlv, uint16_t max_len, uint8_t *out_ndef, uint16_t max_ndef, uint16_t *out_len)
{
    if (!tlv || !out_ndef || !out_len)
        return 0;

    uint16_t i = 0;
    while (i < max_len)
    {
        uint8_t tag = tlv[i++];
        if (tag == 0x00)
            continue; // NULL TLV
        if (tag == 0xFE || tag == 0xFF)
            break; // Terminator TLV or blank memory
        if (i >= max_len)
            break;

        uint16_t vlen = tlv[i++];
        if (vlen == 0xFF)
        {
            if (i + 2 > max_len)
                break;
            vlen = ((uint16_t)tlv[i] << 8) | tlv[i + 1];
            i += 2;
        }

        if ((uint32_t)i + vlen > max_len)
            break;

        if (tag == 0x03 && vlen > 0)
        {
            if (vlen > max_ndef)
                vlen = max_ndef;
            memcpy(out_ndef, &tlv[i], vlen);
            *out_len = vlen;
            return 1;
        }
        i += vlen;
    }
    return 0;
}

static void nfc_backup_user_area(const uint8_t *buf, uint16_t len)
{
    if (!buf || len == 0 || len > NFC_T4T_BUF_MAX)
        return;
    flash_erase_sector(NFC_FLASH_BACKUP_ADDR);
    for (uint16_t off = 0; off < len; off += 256)
    {
        uint16_t chunk = (len - off > 256) ? 256 : (len - off);
        flash_write_page(NFC_FLASH_BACKUP_ADDR + off, chunk, (uint8_t *)(buf + off));
    }
}

static uint16_t nfc_read_tlv_from_eeprom(uint8_t *dst, uint16_t max_len)
{
    if (!dst || max_len < 32)
        return 0;

    i2c_read_reg16(NFC_I2C_ADDR, NFC_NDEF_TLV_ADDR, dst, 32);
    wd_clear();

    // Estimate exact TLV length from header to avoid reading all 480 bytes over I2C when unnecessary
    uint16_t needed = 32;
    uint16_t idx = 0;
    while (idx < 32)
    {
        uint8_t tag = dst[idx++];
        if (tag == 0x00)
            continue;
        if (tag == 0xFE || tag == 0xFF)
            break;
        if (idx >= 32)
        {
            needed = max_len;
            break;
        }
        uint16_t vlen = dst[idx++];
        if (vlen == 0xFF)
        {
            if (idx + 2 > 32)
            {
                needed = max_len;
                break;
            }
            vlen = ((uint16_t)dst[idx] << 8) | dst[idx + 1];
            idx += 2;
        }
        if (tag == 0x03)
        {
            needed = (uint16_t)(idx + vlen + 1);
            if (needed > max_len)
                needed = max_len;
            break;
        }
        if (idx + vlen >= 32)
        {
            needed = max_len;
            break;
        }
        idx += vlen;
    }

    uint16_t pos = 32;
    while (pos < needed)
    {
        uint16_t chunk = needed - pos;
        if (chunk > 32)
            chunk = 32;
        i2c_read_reg16(NFC_I2C_ADDR, (uint16_t)(NFC_NDEF_TLV_ADDR + pos), dst + pos, chunk);
        wd_clear();
        pos += chunk;
    }
    return pos;
}

static void t4t_ensure_ndef_loaded(void)
{
    if (t4t_ndef_loaded)
        return;

    if (!nfc_eeprom_dirty)
    {
        flash_read_page(NFC_FLASH_BACKUP_ADDR, sizeof(nfc_tlv_buf), nfc_tlv_buf);
        if (parse_type2_tlv_to_ndef(nfc_tlv_buf, sizeof(nfc_tlv_buf), t4t_ndef_buf, NFC_T4T_BUF_MAX - 2, &t4t_ndef_len))
        {
            t4t_ndef_loaded = 1;
            return;
        }
    }

    uint16_t read_len = nfc_read_tlv_from_eeprom(nfc_tlv_buf, sizeof(nfc_tlv_buf));
    if (read_len > 0 && parse_type2_tlv_to_ndef(nfc_tlv_buf, read_len, t4t_ndef_buf, NFC_T4T_BUF_MAX - 2, &t4t_ndef_len))
    {
        t4t_ndef_loaded = 1;
        return;
    }

    memcpy(t4t_ndef_buf, t4t_default_ndef, sizeof(t4t_default_ndef));
    t4t_ndef_len = sizeof(t4t_default_ndef);
    t4t_ndef_loaded = 1;
}

static void nfc_trigger_pet_tap(uint32_t now_sec)
{
    if (nfc_tap_counted_session)
        return;
    if (now_sec < nfc_boot_guard_sec)
        return;
    if (nfc_last_tap_sec != 0 && (now_sec - nfc_last_tap_sec) < 5u)
        return;

    nfc_tap_counted_session = 1;
    nfc_last_tap_sec = now_sec;
    pet_action_nfc_tap();
}

static void fm11_send_packet(const uint8_t *buf, uint16_t len)
{
    if (!buf || len == 0)
        return;

    // Wait briefly if previous RF TX hasn't drained
    uint32_t t0 = clock_time();
    while ((fm11_read_reg(FM11_REG_RF_STATUS) & 0x01u) && !clock_time_exceed(t0, 10 * 1000))
    {
        wd_clear();
    }

    if ((fm11_read_reg(FM11_REG_FIFO_WORDCNT) & 0x3Fu) != 0)
    {
        fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
    }

    uint16_t first = (len > 32) ? 32 : len;
    i2c_write_reg16(NFC_I2C_ADDR, FM11_REG_FIFO_ACCESS, buf, first);
    fm11_write_reg(FM11_REG_RF_TXEN, FM11_RF_TXEN_SEND);

    uint16_t sent = first;
    t0 = clock_time();
    while (sent < len)
    {
        wd_clear();
        if (clock_time_exceed(t0, 60 * 1000))
            break;

        uint8_t wc = fm11_read_reg(FM11_REG_FIFO_WORDCNT) & 0x3Fu;
        if (wc <= 8)
        {
            uint16_t chunk = len - sent;
            if (chunk > 24)
                chunk = 24;
            i2c_write_reg16(NFC_I2C_ADDR, FM11_REG_FIFO_ACCESS, buf + sent, chunk);
            sent += chunk;
        }
    }
}

static void iso_send_ack(void)
{
    uint8_t pkt[2];
    uint16_t len = 1;
    pkt[0] = (uint8_t)(0xA2u | (iso_block_num & 0x01u));
    if (iso_has_cid)
    {
        pkt[0] |= 0x08u;
        pkt[1] = iso_cid;
        len = 2;
    }
    fm11_send_packet(pkt, len);
}

static void iso_send_iblock_slice(uint16_t offset, uint16_t data_len, uint8_t more_chaining)
{
    uint8_t frame[256];
    uint16_t idx = 0;

    uint8_t pcb = (uint8_t)(0x02u | (iso_block_num & 0x01u));
    if (iso_has_cid)
        pcb |= 0x08u;
    if (more_chaining)
        pcb |= 0x10u;

    frame[idx++] = pcb;
    if (iso_has_cid)
        frame[idx++] = iso_cid;

    if (data_len > 0)
    {
        uint16_t avail = (uint16_t)(sizeof(frame) - idx);
        if (data_len > avail)
            data_len = avail;
        memcpy(&frame[idx], &apdu_tx_buf[offset], data_len);
        idx += data_len;
    }

    fm11_send_packet(frame, idx);
}

static void iso_start_tx_response(void)
{
    uint16_t hdr_len = iso_has_cid ? 2 : 1;
    uint16_t fsc = (current_frame_size >= 16) ? current_frame_size : 16;
    uint16_t max_info = (fsc > (uint16_t)(2 + hdr_len)) ? (uint16_t)(fsc - 2 - hdr_len) : 12;

    uint16_t rem = (apdu_tx_len > apdu_tx_off) ? (uint16_t)(apdu_tx_len - apdu_tx_off) : 0;
    uint16_t chunk = (rem > max_info) ? max_info : rem;
    uint8_t chaining = (apdu_tx_off + chunk < apdu_tx_len) ? 1 : 0;

    apdu_tx_last_off = apdu_tx_off;
    apdu_tx_last_len = chunk;
    apdu_tx_off += chunk;

    iso_send_iblock_slice(apdu_tx_last_off, apdu_tx_last_len, chaining);
}

static void t4t_set_status(uint8_t sw1, uint8_t sw2)
{
    apdu_tx_buf[0] = sw1;
    apdu_tx_buf[1] = sw2;
    apdu_tx_len = 2;
    apdu_tx_off = 0;
}

static void t4t_process_apdu(const uint8_t *apdu, uint16_t len, uint32_t now_sec)
{
    if (!apdu || len < 4)
    {
        t4t_set_status(0x67, 0x00); // Wrong length
        return;
    }

    uint8_t cla = apdu[0];
    uint8_t ins = apdu[1];
    uint8_t p1 = apdu[2];
    uint8_t p2 = apdu[3];

    if (cla != 0x00)
    {
        t4t_set_status(0x6E, 0x00); // CLA not supported
        return;
    }

    if (ins == 0xA4) // SELECT
    {
        if (len < 5)
        {
            t4t_set_status(0x67, 0x00);
            return;
        }
        uint8_t lc = apdu[4];
        if ((uint16_t)(5 + lc) > len)
        {
            t4t_set_status(0x67, 0x00);
            return;
        }
        const uint8_t *data = &apdu[5];

        if (p1 == 0x04)
        {
            // SELECT by DF Name / AID
            if (lc == sizeof(t4t_ndef_aid) && memcmp(data, t4t_ndef_aid, sizeof(t4t_ndef_aid)) == 0)
            {
                t4t_app_selected = 1;
                t4t_selected_file = T4T_FILE_NONE;
                nfc_trigger_pet_tap(now_sec);
                t4t_set_status(0x90, 0x00);
            }
            else
            {
                t4t_set_status(0x6A, 0x82); // File/App not found
            }
            return;
        }
        else if (p1 == 0x00 || p1 == 0x02)
        {
            // SELECT Elementary File (MF/DF or current DF)
            if (lc == 2 && data[0] == 0xE1 && data[1] == 0x03)
            {
                t4t_app_selected = 1;
                t4t_selected_file = T4T_FILE_CC;
                nfc_trigger_pet_tap(now_sec);
                t4t_set_status(0x90, 0x00);
            }
            else if (lc == 2 && data[0] == 0xE1 && data[1] == 0x04)
            {
                t4t_app_selected = 1;
                t4t_selected_file = T4T_FILE_NDEF;
                t4t_ensure_ndef_loaded();
                nfc_trigger_pet_tap(now_sec);
                t4t_set_status(0x90, 0x00);
            }
            else
            {
                t4t_set_status(0x6A, 0x82); // File not found
            }
            return;
        }

        t4t_set_status(0x6A, 0x86); // Incorrect P1-P2
        return;
    }

    if (ins == 0xB0) // READ BINARY
    {
        if (t4t_selected_file == T4T_FILE_NONE)
        {
            t4t_set_status(0x69, 0x86); // Command not allowed (no current EF)
            return;
        }
        if ((p1 & 0x80u) != 0)
        {
            t4t_set_status(0x6B, 0x00);
            return;
        }

        uint16_t offset = ((uint16_t)p1 << 8) | p2;
        uint16_t le = 0;
        if (len == 5)
        {
            le = (apdu[4] == 0) ? 256 : apdu[4];
        }
        else if (len == 7 && apdu[4] == 0x00)
        {
            le = ((uint16_t)apdu[5] << 8) | apdu[6];
            if (le == 0)
                le = 256;
        }
        else if (len == 4)
        {
            le = 0;
        }
        else
        {
            t4t_set_status(0x67, 0x00);
            return;
        }

        uint16_t total_file_len = 0;
        if (t4t_selected_file == T4T_FILE_CC)
        {
            total_file_len = sizeof(t4t_cc_file);
        }
        else
        {
            t4t_ensure_ndef_loaded();
            total_file_len = (uint16_t)(2 + t4t_ndef_len);
        }

        if (offset > total_file_len)
        {
            t4t_set_status(0x6B, 0x00); // Wrong P1-P2
            return;
        }

        uint16_t avail = (uint16_t)(total_file_len - offset);
        uint16_t to_read = (le > avail) ? avail : le;
        if (to_read > sizeof(apdu_tx_buf) - 2)
            to_read = (uint16_t)(sizeof(apdu_tx_buf) - 2);

        if (t4t_selected_file == T4T_FILE_CC)
        {
            if (to_read > 0)
                memcpy(apdu_tx_buf, &t4t_cc_file[offset], to_read);
        }
        else
        {
            uint8_t nlen_hdr[2] = {
                (uint8_t)(t4t_ndef_len >> 8),
                (uint8_t)(t4t_ndef_len & 0xFF)
            };
            for (uint16_t k = 0; k < to_read; k++)
            {
                uint16_t fpos = (uint16_t)(offset + k);
                apdu_tx_buf[k] = (fpos < 2) ? nlen_hdr[fpos] : t4t_ndef_buf[fpos - 2];
            }
        }

        apdu_tx_buf[to_read] = 0x90;
        apdu_tx_buf[to_read + 1] = 0x00;
        apdu_tx_len = (uint16_t)(to_read + 2);
        apdu_tx_off = 0;
        return;
    }

    if (ins == 0xD6) // UPDATE BINARY
    {
        t4t_set_status(0x69, 0x82); // Read-only T4T tag
        return;
    }

    t4t_set_status(0x6D, 0x00); // Instruction not supported
}

static void iso_reset_protocol(void)
{
    apdu_rx_len = 0;
    apdu_tx_len = 0;
    apdu_tx_off = 0;
    apdu_tx_last_off = 0;
    apdu_tx_last_len = 0;
    iso_block_num = 1; // ISO 14443-4 Rule C: PICC block number initialized to 1
    iso_has_cid = 0;
    iso_cid = 0;
    t4t_app_selected = 0;
    t4t_selected_file = T4T_FILE_NONE;
}

static void nfc_end_session(void)
{
    if (cs_is_low)
    {
        fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
        (void)fm11_read_reg(FM11_REG_MAIN_IRQ);
        (void)fm11_read_reg(FM11_REG_FIFO_IRQ);
        (void)fm11_read_reg(FM11_REG_AUX_IRQ);
        fm11_write_reg(FM11_REG_MAIN_IRQ_MASK, FM11_MAIN_IRQ_MASK_VAL);
        fm11_write_reg(FM11_REG_FIFO_IRQ_MASK, FM11_FIFO_IRQ_MASK_VAL);
        fm11_cs_release();
    }
    nfc_session_active = 0;
    nfc_tap_counted_session = 0;
    rx_pkt_len = 0;
    rx_in_progress = 0;
    iso_reset_protocol();
}

// Returns 1 if DESELECT requested immediate session end
static uint8_t iso_handle_frame(const uint8_t *frame, uint16_t len, uint32_t now_sec)
{
    if (!frame || len == 0)
        return 0;

    uint8_t pcb = frame[0];
    uint16_t off = 1;

    if ((pcb & 0x08u) != 0)
    {
        if (len < 2)
            return 0;
        iso_has_cid = 1;
        iso_cid = frame[1];
        off = 2;
    }
    else
    {
        iso_has_cid = 0;
        iso_cid = 0;
    }

    if ((pcb & 0xC2u) == 0x02u)
    {
        // I-Block
        if ((pcb & 0x04u) != 0) // NAD present
        {
            if (off >= len)
                return 0;
            off++;
        }

        uint16_t info_len = (len > off) ? (uint16_t)(len - off) : 0;
        if (info_len > sizeof(apdu_rx_buf) - apdu_rx_len)
            info_len = (uint16_t)(sizeof(apdu_rx_buf) - apdu_rx_len);

        if (info_len > 0)
        {
            memcpy(&apdu_rx_buf[apdu_rx_len], &frame[off], info_len);
            apdu_rx_len += info_len;
        }

        // ISO 14443-4 Rule D: toggle PICC block number on receiving I-block
        iso_block_num ^= 1u;

        if ((pcb & 0x10u) != 0)
        {
            // More chaining I-blocks coming from reader
            iso_send_ack();
        }
        else
        {
            t4t_process_apdu(apdu_rx_buf, apdu_rx_len, now_sec);
            apdu_rx_len = 0;
            iso_start_tx_response();
        }
        return 0;
    }

    if ((pcb & 0xE2u) == 0xA2u)
    {
        // R-Block (ACK: bit4==0, NAK: bit4==1)
        uint8_t pcd_blk = pcb & 0x01u;
        uint8_t is_ack = ((pcb & 0x10u) == 0) ? 1 : 0;

        if (pcd_blk == iso_block_num)
        {
            // Rule 11: retransmit last block
            if (apdu_tx_last_len > 0 || apdu_tx_len > 0)
            {
                uint8_t more = (apdu_tx_off < apdu_tx_len) ? 1 : 0;
                iso_send_iblock_slice(apdu_tx_last_off, apdu_tx_last_len, more);
            }
            else
            {
                iso_send_ack();
            }
        }
        else if (!is_ack)
        {
            // Rule 12: R(NAK) with opposite block number -> respond with R(ACK)
            iso_send_ack();
        }
        else
        {
            // Rule 13 + Rule E: R(ACK) -> toggle and send next chained frame
            iso_block_num ^= 1u;
            if (apdu_tx_off < apdu_tx_len)
            {
                iso_start_tx_response();
            }
            else
            {
                iso_send_ack();
            }
        }
        return 0;
    }

    if ((pcb & 0xC0u) == 0xC0u)
    {
        // S-Block
        if ((pcb & 0x30u) == 0x00u)
        {
            // S(DESELECT) -> echo DESELECT and close session after RF TX finishes
            uint8_t resp[2];
            uint16_t rlen = 1;
            resp[0] = (uint8_t)(0xC2u | (iso_has_cid ? 0x08u : 0x00u));
            if (iso_has_cid)
            {
                resp[1] = iso_cid;
                rlen = 2;
            }
            fm11_send_packet(resp, rlen);
            sleep_us(1500);
            iso_reset_protocol();
            return 1;
        }
        // S(WTX) grant (0x30) -> no reply needed
    }

    return 0;
}

static void fm11_drain_once(uint32_t now_sec, uint8_t *out_deselect)
{
    uint8_t main_irq = fm11_read_reg(FM11_REG_MAIN_IRQ);
    uint8_t fifo_irq = (main_irq & FM11_MAIN_IRQ_FIFO) ? fm11_read_reg(FM11_REG_FIFO_IRQ) : 0;
    uint8_t aux_irq = (main_irq & FM11_MAIN_IRQ_AUX) ? fm11_read_reg(FM11_REG_AUX_IRQ) : 0;

    if (main_irq & (FM11_MAIN_IRQ_RFPOWER | FM11_MAIN_IRQ_ACTIVE | FM11_MAIN_IRQ_RX_START | FM11_MAIN_IRQ_RX_DONE))
    {
        nfc_session_last_tick = clock_time();
        if (main_irq & FM11_MAIN_IRQ_RFPOWER)
        {
            fm11_configure_volatile_regs(false);
        }
    }

    if (main_irq & FM11_MAIN_IRQ_ACTIVE)
    {
        rx_pkt_len = 0;
        rx_in_progress = 0;
        iso_reset_protocol();
    }

    if (main_irq & FM11_MAIN_IRQ_RX_START)
    {
        rx_pkt_len = 0;
        rx_in_progress = 1;
        uint8_t rats = fm11_read_reg(FM11_REG_RF_RATS);
        current_frame_size = fsdi_to_frame_size((uint8_t)(rats >> 4));
    }

    if (fifo_irq & FM11_FIFO_IRQ_OVF)
    {
        fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
        rx_pkt_len = 0;
        rx_in_progress = 0;
        return;
    }

    uint8_t count = fm11_read_reg(FM11_REG_FIFO_WORDCNT) & 0x3Fu;

    if (main_irq & FM11_MAIN_IRQ_RX_DONE)
    {
        if (count > 0 && (uint16_t)(rx_pkt_len + count) <= sizeof(rx_pkt_buf))
        {
            i2c_read_reg16(NFC_I2C_ADDR, FM11_REG_FIFO_ACCESS, &rx_pkt_buf[rx_pkt_len], count);
            rx_pkt_len += count;
        }
        else if (count > 0)
        {
            fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
            rx_pkt_len = 0;
        }

        rx_in_progress = 0;

        if (!(main_irq & FM11_MAIN_IRQ_AUX))
            aux_irq = fm11_read_reg(FM11_REG_AUX_IRQ);

        if (aux_irq & (FM11_AUX_IRQ_PARITY_ERR | FM11_AUX_IRQ_CRC_ERR | FM11_AUX_IRQ_FRAME_ERR))
        {
            fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
            rx_pkt_len = 0;
            return;
        }

        if (rx_pkt_len > 2)
        {
            uint16_t frame_len = (uint16_t)(rx_pkt_len - 2); // Strip 2-byte RF CRC
            rx_pkt_len = 0;
            if (iso_handle_frame(rx_pkt_buf, frame_len, now_sec))
            {
                *out_deselect = 1;
            }
        }
        else
        {
            rx_pkt_len = 0;
        }
        return;
    }

    // Drain intermediate FIFO chunks while receiving frames > 32 bytes
    if ((fifo_irq & FM11_FIFO_IRQ_WL) || (rx_in_progress && count >= 24))
    {
        uint8_t rf_st = fm11_read_reg(FM11_REG_RF_STATUS);
        if ((rf_st & 0x01u) == 0 && count > 0)
        {
            uint8_t chunk = (count > 24) ? 24 : count;
            if ((uint16_t)(rx_pkt_len + chunk) <= sizeof(rx_pkt_buf))
            {
                i2c_read_reg16(NFC_I2C_ADDR, FM11_REG_FIFO_ACCESS, &rx_pkt_buf[rx_pkt_len], chunk);
                rx_pkt_len += chunk;
            }
            else
            {
                fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
                rx_pkt_len = 0;
                rx_in_progress = 0;
            }
        }
    }
}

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

    cs_is_low = 0;
}

void init_nfc(void)
{
    gpio_setup_up_down_resistor(NFC_CS, PM_PIN_PULLUP_10K);
    gpio_setup_up_down_resistor(NFC_IRQ, PM_PIN_PULLUP_10K);
    nfc_restore_gpio();
    cpu_set_gpio_wakeup(NFC_IRQ, Level_Low, 1);

    fm11_cs_acquire();
    sleep_us(200);

    // Ensure generous FWI=10 (~309ms Frame Waiting Time) in EEPROM ATS TB without wearing EEPROM every boot
    uint8_t ats_tb = fm11_read_reg(FM11_EEPROM_ATS_TB_ADDR);
    if (ats_tb != FM11_ATS_TB_FWI10)
    {
        fm11_write_reg(FM11_EEPROM_ATS_TB_ADDR, FM11_ATS_TB_FWI10);
        wd_clear();
        sleep_us(6000);
    }

    fm11_configure_volatile_regs(true);
    fm11_cs_release();

    nfc_session_active = 0;
    nfc_tap_counted_session = 0;
    nfc_pad_wakeup_blocked = 0;
    nfc_eeprom_dirty = 0;
    nfc_last_tap_sec = 0;
    nfc_boot_guard_sec = get_unix_time() + 3u;
    t4t_ndef_loaded = 0;
    iso_reset_protocol();
}

bool nfc_write_bytes(uint16_t offset, const uint8_t *data, uint16_t len)
{
    if (!data || len == 0 || (uint32_t)offset + (uint32_t)len > NFC_EEPROM_SIZE)
        return false;

    uint8_t was_cs_low = cs_is_low;
    uint16_t pos = 0;
    while (pos < len)
    {
        uint16_t cur_addr = (uint16_t)(offset + pos);
        uint16_t page_rem = (uint16_t)(NFC_PAGE_SIZE - (cur_addr & (NFC_PAGE_SIZE - 1)));
        uint16_t chunk = len - pos;
        if (chunk > page_rem)
            chunk = page_rem;

        gpio_write(NFC_CS, 0);
        sleep_us(250);
        i2c_write_reg16(NFC_I2C_ADDR, cur_addr, data + pos, chunk);
        gpio_write(NFC_CS, 1);
        wd_clear();
        sleep_us(5000); // EEPROM internal write cycle

        pos += chunk;
    }

    if (was_cs_low)
    {
        gpio_write(NFC_CS, 0);
        sleep_us(200);
    }

    if (offset < (NFC_NDEF_TLV_ADDR + NFC_T4T_BUF_MAX) && (offset + len) > NFC_NDEF_TLV_ADDR)
    {
        nfc_eeprom_dirty = 1;
        nfc_dirty_sec = get_unix_time();
        t4t_ndef_loaded = 0;
    }

    return true;
}

bool nfc_read_bytes(uint16_t offset, uint8_t *data, uint16_t len)
{
    if (!data || len == 0 || (uint32_t)offset + (uint32_t)len > NFC_EEPROM_SIZE)
        return false;

    uint8_t was_cs_low = cs_is_low;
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

    if (was_cs_low)
    {
        gpio_write(NFC_CS, 0);
        sleep_us(200);
    }
    return true;
}

bool nfc_write_ndef_uri(uint8_t uri_prefix_code, const char *uri, uint16_t uri_len)
{
    if (!uri && uri_len > 0)
        return false;

    if (uri_len > 450)
        uri_len = 450;

    uint8_t *tlv = nfc_tlv_buf;
    uint16_t payload_len = (uint16_t)(1 + uri_len);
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
        tlv[tlv_idx++] = 0x01;
        tlv[tlv_idx++] = (uint8_t)payload_len;
        tlv[tlv_idx++] = 0x55; // 'U'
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
        tlv[tlv_idx++] = 0x55; // 'U'
    }

    tlv[tlv_idx++] = uri_prefix_code;
    if (uri_len > 0)
    {
        memcpy(&tlv[tlv_idx], uri, uri_len);
        tlv_idx += uri_len;
    }
    tlv[tlv_idx++] = 0xFE;

    if (!nfc_write_bytes(NFC_NDEF_CC_ADDR, nfc_type2_cc, sizeof(nfc_type2_cc)))
        return false;
    if (!nfc_write_bytes(NFC_NDEF_TLV_ADDR, tlv, tlv_idx))
        return false;

    nfc_backup_user_area(tlv, tlv_idx);
    nfc_eeprom_dirty = 0;
    t4t_ndef_loaded = 0;
    return true;
}

bool nfc_write_ndef_text(const char *text, uint16_t text_len)
{
    if (!text && text_len > 0)
        return false;

    if (text_len > 440)
        text_len = 440;

    uint8_t *tlv = nfc_tlv_buf;
    uint16_t payload_len = (uint16_t)(3 + text_len);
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
        tlv[tlv_idx++] = 0xD1;
        tlv[tlv_idx++] = 0x01;
        tlv[tlv_idx++] = (uint8_t)payload_len;
        tlv[tlv_idx++] = 0x54; // 'T'
    }
    else
    {
        ndef_len = (uint16_t)(7 + payload_len);
        tlv[tlv_idx++] = 0xFF;
        tlv[tlv_idx++] = (uint8_t)(ndef_len >> 8);
        tlv[tlv_idx++] = (uint8_t)(ndef_len & 0xFF);
        tlv[tlv_idx++] = 0xC1;
        tlv[tlv_idx++] = 0x01;
        tlv[tlv_idx++] = 0x00;
        tlv[tlv_idx++] = 0x00;
        tlv[tlv_idx++] = (uint8_t)(payload_len >> 8);
        tlv[tlv_idx++] = (uint8_t)(payload_len & 0xFF);
        tlv[tlv_idx++] = 0x54; // 'T'
    }

    tlv[tlv_idx++] = 0x02;
    tlv[tlv_idx++] = 'e';
    tlv[tlv_idx++] = 'n';
    if (text_len > 0)
    {
        memcpy(&tlv[tlv_idx], text, text_len);
        tlv_idx += text_len;
    }
    tlv[tlv_idx++] = 0xFE;

    if (!nfc_write_bytes(NFC_NDEF_CC_ADDR, nfc_type2_cc, sizeof(nfc_type2_cc)))
        return false;
    if (!nfc_write_bytes(NFC_NDEF_TLV_ADDR, tlv, tlv_idx))
        return false;

    nfc_backup_user_area(tlv, tlv_idx);
    nfc_eeprom_dirty = 0;
    t4t_ndef_loaded = 0;
    return true;
}

uint8_t nfc_is_debouncing(void)
{
    return nfc_session_active ? 1 : 0;
}

uint8_t nfc_can_pad_wakeup(void)
{
    if (nfc_pad_wakeup_blocked || nfc_session_active)
        return 0;
    return gpio_read(NFC_IRQ) ? 1 : 0;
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

    uint8_t irq_high = gpio_read(NFC_IRQ) ? 1 : 0;

    // Clear stuck-low fault guard once pin returns HIGH
    if (nfc_pad_wakeup_blocked)
    {
        if (irq_high)
        {
            nfc_pad_wakeup_blocked = 0;
        }
        else
        {
            return;
        }
    }

    // Lazily mirror raw 0x20 EEPROM writes (e.g. Wi-Fi config) into Flash backup 2s after last write
    if (!nfc_session_active && irq_high && nfc_eeprom_dirty &&
        now_sec >= nfc_dirty_sec && (now_sec - nfc_dirty_sec) >= 2u &&
        !epd_state_handler() && !epd_ble_is_busy() && !ble_get_ota_started())
    {
        fm11_cs_acquire();
        uint16_t rlen = nfc_read_tlv_from_eeprom(nfc_tlv_buf, sizeof(nfc_tlv_buf));
        fm11_cs_release();
        if (rlen > 0)
        {
            nfc_backup_user_area(nfc_tlv_buf, rlen);
        }
        nfc_eeprom_dirty = 0;
        t4t_ndef_loaded = 0;
    }

    if (!nfc_session_active)
    {
        if (irq_high)
            return;

        // Rising edge of an RF session (NFC_IRQ asserted LOW)
        nfc_session_active = 1;
        nfc_tap_counted_session = 0;
        nfc_session_start_tick = clock_time();
        nfc_session_last_tick = nfc_session_start_tick;
        rx_pkt_len = 0;
        rx_in_progress = 0;
        iso_reset_protocol();

        fm11_cs_acquire();
        fm11_configure_volatile_regs(false);
    }

    uint8_t deselect_end = 0;
    if (!gpio_read(NFC_IRQ))
    {
        fm11_cs_acquire();
        fm11_drain_once(now_sec, &deselect_end);

        // If a multi-FIFO-chunk RX frame is in flight, drain tightly on IRQ to avoid 32B FIFO overflow
        uint32_t rx_t0 = clock_time();
        while (rx_in_progress && !deselect_end && !clock_time_exceed(rx_t0, 15 * 1000))
        {
            wd_clear();
            if (!gpio_read(NFC_IRQ))
            {
                fm11_drain_once(now_sec, &deselect_end);
            }
        }
        if (rx_in_progress)
        {
            rx_in_progress = 0;
            rx_pkt_len = 0;
            fm11_write_reg(FM11_REG_FIFO_FLUSH, 0xFF);
        }
    }

    if (deselect_end)
    {
        nfc_end_session();
        return;
    }

    // Fallback tap count if NFC RF field stays active >= 15ms even without T4T NDEF reads (e.g. phone proximity wake)
    if (!nfc_tap_counted_session && clock_time_exceed(nfc_session_start_tick, 15 * 1000))
    {
        fm11_cs_acquire();
        uint8_t rf_st = fm11_read_reg(FM11_REG_RF_STATUS);
        if ((rf_st & 0xF0u) != 0 || !gpio_read(NFC_IRQ))
        {
            nfc_trigger_pet_tap(now_sec);
        }
    }

    // Hard fault guard: never hold MCU awake > 1500ms continuously on a stuck IRQ pin
    if (clock_time_exceed(nfc_session_start_tick, 1500 * 1000))
    {
        nfc_end_session();
        if (!gpio_read(NFC_IRQ))
        {
            nfc_pad_wakeup_blocked = 1;
        }
        return;
    }

    // Normal session inactivity timeout (350ms after last RF IRQ/packet)
    if (clock_time_exceed(nfc_session_last_tick, 350 * 1000))
    {
        fm11_cs_acquire();
        uint8_t rf_st = fm11_read_reg(FM11_REG_RF_STATUS);
        if ((rf_st & 0xF0u) == 0 || clock_time_exceed(nfc_session_last_tick, 600 * 1000))
        {
            nfc_end_session();
        }
    }
}
