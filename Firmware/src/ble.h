#pragma once

#include "tl_common.h"
#include <stdint.h>

void init_ble(void);
void ble_init_deepRetn(void);
void ble_ensure_scan_ready(void);
void set_adv_data(int16_t temp, uint8_t battery_level, uint16_t battery_mv);
void set_air_tag_adv_data(void);
bool ble_get_connected(void);
bool ble_get_ota_started(void);
void ble_send_temp(int16_t temp);
void ble_send_battery(uint8_t value);
void ble_send_rxtx_notify(const uint8_t *data, uint8_t len);
void blt_pm_proc(void);

int RxTxWrite(void *p);
int otaWritePre(void *p);
void ble_set_connection_speed(uint16_t speed);
