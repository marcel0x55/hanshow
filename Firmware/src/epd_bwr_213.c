#include <stdint.h>
#include "tl_common.h"
#include "main.h"
#include "epd.h"
#include "epd_spi.h"
#include "epd_bwr_213.h"
#include "drivers.h"
#include "stack/ble/ble.h"

// SSD1675 mixed with SSD1680 EPD Controller

#define BWR_213_PhaseA 48
#define BWR_213_PhaseB 6
#define BWR_213_Settle 2
const uint8_t LUT_bwr_213_part[] = {

0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // LUT0: (0,0) Old=B, New=B -> 0V Hold Black (prevents over-saturation)
0xA0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // LUT1: (0,1) Old=B, New=W -> VSL in Phase A+B (54f @ 50Hz = 1.08s clean erase)
0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // LUT2: (1,0) Old=W, New=B -> VSH1 in Phase A (48f @ 50Hz = 0.96s crisp black)
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // LUT3: (1,1) Old=W, New=W -> 0V Hold White & untouched RED
0x0C, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, // LUT4: VCOM = VCOM_DC in A/B, Floating (HiZ) in Phase C settle

BWR_213_PhaseA, BWR_213_PhaseB, BWR_213_Settle, 0x00, 0x00, 0x00, 0x00,
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
0x22, 0x22, 0x22, 0x22, 0x22, 0x22, // 50Hz frame rate (matches factory SSD1680 partial timing, ~1.12s total)
0x00, 0x00, 0x00, 

};

#define EPD_BWR_213_test_pattern 0xA5
_attribute_ram_code_ uint8_t EPD_BWR_213_detect(void)
{
    // SW Reset
    EPD_WriteCmd(0x12);
    WaitMs(10);

    EPD_WriteCmd(0x32);
    int i;
    for (i = 0; i < 153; i++)// This model has a 159 bytes LUT storage so we test for that
    {
        EPD_WriteData(EPD_BWR_213_test_pattern);
    }
    EPD_WriteCmd(0x33);
    for (i = 0; i < 153; i++)
    {
        if(EPD_SPI_read() != EPD_BWR_213_test_pattern)
            return 0;
    }
    return 1;
}

_attribute_ram_code_ uint8_t EPD_BWR_213_read_temp(void)
{
    uint8_t epd_temperature = 0 ;
    
    // SW Reset
    EPD_WriteCmd(0x12);

    EPD_CheckStatus_inverted(1000);

    // Set Analog Block control
    EPD_WriteCmd(0x74);
    EPD_WriteData(0x54);
    // Set Digital Block control
    EPD_WriteCmd(0x7E);
    EPD_WriteData(0x3B);

    // Booster soft start
    EPD_WriteCmd(0x0C);
    EPD_WriteData(0x8B);
    EPD_WriteData(0x9C);
    EPD_WriteData(0x96);
    EPD_WriteData(0x0F);

    // Driver output control (296 gates = 0x0127 + 1)
    EPD_WriteCmd(0x01);
    EPD_WriteData(0x27);
    EPD_WriteData(0x01);
    EPD_WriteData(0x01);

    // Data entry mode setting
    EPD_WriteCmd(0x11);
    EPD_WriteData(0x01);

    // Set RAM X- Address Start/End (16 bytes = 128 px)
    EPD_WriteCmd(0x44);
    EPD_WriteData(0x00);
    EPD_WriteData(0x0F);

    // Set RAM Y- Address Start/End (295 down to 46 = exact 250 cols)
    EPD_WriteCmd(0x45);
    EPD_WriteData(0x27);
    EPD_WriteData(0x01);
    EPD_WriteData(0x2E);
    EPD_WriteData(0x00);

    // Border waveform control
    EPD_WriteCmd(0x3C);
    EPD_WriteData(0x05);

    // Display update control
    EPD_WriteCmd(0x21);
    EPD_WriteData(0x00);
    EPD_WriteData(0x80);

    // Temperature sensor control
    EPD_WriteCmd(0x18);
    EPD_WriteData(0x80);

    // Display update control
    EPD_WriteCmd(0x22);
    EPD_WriteData(0xB1);
    
    // Master Activation
    EPD_WriteCmd(0x20);

    EPD_CheckStatus_inverted(1000);

    // Temperature sensor read from register
    EPD_WriteCmd(0x1B);
    epd_temperature = EPD_SPI_read();    
    EPD_SPI_read();

    WaitMs(5);
    
    // deep sleep
    EPD_WriteCmd(0x10);
    EPD_WriteData(0x01);

    return epd_temperature;
}

_attribute_ram_code_ uint8_t EPD_BWR_213_Display(unsigned char *image, unsigned char *red_image, int size, uint8_t full_or_partial)
{    
    uint8_t epd_temperature = 0;
    int i;
    
    // SW Reset
    EPD_WriteCmd(0x12);

    EPD_CheckStatus_inverted(1000);

    // Set Analog Block control
    EPD_WriteCmd(0x74);
    EPD_WriteData(0x54);
    // Set Digital Block control
    EPD_WriteCmd(0x7E);
    EPD_WriteData(0x3B);

    // Booster soft start
    EPD_WriteCmd(0x0C);
    EPD_WriteData(0x8B);
    EPD_WriteData(0x9C);
    EPD_WriteData(0x96);
    EPD_WriteData(0x0F);

    // Driver output control (296 gates = 0x0127 + 1)
    EPD_WriteCmd(0x01);
    EPD_WriteData(0x27);
    EPD_WriteData(0x01);
    EPD_WriteData(0x01);

    // Data entry mode setting
    EPD_WriteCmd(0x11);
    EPD_WriteData(0x01);

    // Set RAM X- Address Start/End (16 bytes = 128 px)
    EPD_WriteCmd(0x44);
    EPD_WriteData(0x00);
    EPD_WriteData(0x0F);

    // Set RAM Y- Address Start/End (295 down to 46 = exact 250 cols)
    EPD_WriteCmd(0x45);
    EPD_WriteData(0x27);
    EPD_WriteData(0x01);
    EPD_WriteData(0x2E);
    EPD_WriteData(0x00);

    // Border waveform control (0xC0 = true HiZ on partial updates to avoid border flash)
    EPD_WriteCmd(0x3C);
    EPD_WriteData(full_or_partial ? 0x05 : 0xC0);

    // Display update control
    EPD_WriteCmd(0x21);
    EPD_WriteData(0x00);
    EPD_WriteData(0x80);

    if (full_or_partial)
    {
        // Temperature sensor control (only needed when 0xF7 uses OTP temp-indexed LUT)
        EPD_WriteCmd(0x18);
        EPD_WriteData(0x80);

        // Display update control
        EPD_WriteCmd(0x22);
        EPD_WriteData(0xB1);

        // Master Activation
        EPD_WriteCmd(0x20);

        EPD_CheckStatus_inverted(1000);

        // Temperature sensor read from register
        EPD_WriteCmd(0x1B);
        epd_temperature = EPD_SPI_read();
        EPD_SPI_read();

        WaitMs(5);
    }

    // Set RAM X address
    EPD_WriteCmd(0x4E);
    EPD_WriteData(0x00);

    // Set RAM Y address (295)
    EPD_WriteCmd(0x4F);
    EPD_WriteData(0x27);
    EPD_WriteData(0x01);

    if (image != NULL)
    {
        EPD_LoadImage(image, size, 0x24);
    }
    else
    {
        EPD_WriteCmd(0x24);
        for (i = 0; i < size; i++)
        {
            EPD_WriteData(0xFF);
        }
    }

    // Set RAM X address
    EPD_WriteCmd(0x4E);
    EPD_WriteData(0x00);

    // Set RAM Y address (295)
    EPD_WriteCmd(0x4F);
    EPD_WriteData(0x27);
    EPD_WriteData(0x01);

    if (red_image != NULL)
    {
        EPD_LoadImage(red_image, size, 0x26);
    }
    else
    {
        EPD_WriteCmd(0x26);
        for (i = 0; i < size; i++)
        {
            EPD_WriteData(0x00);
        }
    }

    if (!full_or_partial)
    {
        EPD_WriteCmd(0x32);
        for (i = 0; i < sizeof(LUT_bwr_213_part); i++)
        {
            EPD_WriteData(LUT_bwr_213_part[i]);
        }
    }
    
    // Display update control (0xF7 loads temp+OTP LUT for full BWR refresh; 0xC7 runs custom 0x32 partial LUT)
    EPD_WriteCmd(0x22);
    EPD_WriteData(full_or_partial ? 0xF7 : 0xC7);
    
    // Master Activation
    EPD_WriteCmd(0x20);
    WaitMs(5);

    return epd_temperature;
}

_attribute_ram_code_ void EPD_BWR_213_set_sleep(void)
{
    // deep sleep
    EPD_WriteCmd(0x10);
    EPD_WriteData(0x01);

}
