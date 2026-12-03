#pragma once

#include <stdint.h>
#include "tl_common.h"

void init_i2c(void);
void send_i2c(uint8_t device_id, uint8_t *buffer, int dataLen);
uint8_t test_i2c_device(uint8_t address);
void i2c_write_reg16(uint8_t device_id, uint16_t reg_addr, const uint8_t *buffer, uint16_t dataLen);
void i2c_read_reg16(uint8_t device_id, uint16_t reg_addr, uint8_t *buffer, uint16_t dataLen);
