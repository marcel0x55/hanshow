#include <stdint.h>
#include "tl_common.h"
#include "main.h"
#include "drivers.h"
#include "vendor/common/user_config.h"
#include "app_config.h"
#include "drivers/8258/gpio_8258.h"
#include "i2c.h"

RAM bool i2c_sending;
static uint8_t i2c_ready_this_wake = 0;

void init_i2c(void)
{
	i2c_gpio_set(I2C_GPIO_GROUP_C0C1);
	i2c_master_init(0x78, (uint8_t)(CLOCK_SYS_CLOCK_HZ / (4 * 400000)));
	i2c_ready_this_wake = 1;
}

static void ensure_i2c_init(void)
{
	if (!i2c_ready_this_wake)
	{
		init_i2c();
	}
}

void send_i2c(uint8_t device_id, uint8_t *buffer, int dataLen)
{
	if (i2c_sending || !buffer || dataLen <= 0)
		return;
	ensure_i2c_init();
	i2c_sending = true;
	i2c_set_id(device_id);
	i2c_write_series(0, 0, (uint8_t *)buffer, dataLen);
	i2c_sending = false;
}

void i2c_write_reg16(uint8_t device_id, uint16_t reg_addr, const uint8_t *buffer, uint16_t dataLen)
{
	if (i2c_sending || !buffer || dataLen == 0)
		return;
	ensure_i2c_init();
	i2c_sending = true;
	i2c_set_id(device_id);
	i2c_write_series((unsigned int)reg_addr, 2, (uint8_t *)buffer, (int)dataLen);
	i2c_sending = false;
}

void i2c_read_reg16(uint8_t device_id, uint16_t reg_addr, uint8_t *buffer, uint16_t dataLen)
{
	if (i2c_sending || !buffer || dataLen == 0)
		return;
	ensure_i2c_init();
	i2c_sending = true;
	i2c_set_id(device_id);
	i2c_read_series((unsigned int)reg_addr, 2, (uint8_t *)buffer, (int)dataLen);
	i2c_sending = false;
}

uint8_t test_i2c_device(uint8_t address)
{
	ensure_i2c_init();
	reg_i2c_id = address << 1;
	reg_i2c_ctrl = FLD_I2C_CMD_START | FLD_I2C_CMD_ID;
	uint32_t t0 = clock_time();
	while ((reg_i2c_status & FLD_I2C_CMD_BUSY) && !clock_time_exceed(t0, 2000))
		;
	reg_i2c_ctrl = FLD_I2C_CMD_STOP;
	t0 = clock_time();
	while ((reg_i2c_status & FLD_I2C_CMD_BUSY) && !clock_time_exceed(t0, 2000))
		;

	return (reg_i2c_status & FLD_I2C_NAK) ? 0 : 1;
}