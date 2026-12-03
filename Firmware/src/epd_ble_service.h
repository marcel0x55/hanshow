#pragma once
#include "tl_common.h"

int epd_ble_handle_write(void *p);
bool epd_ble_is_busy(void);
void epd_ble_reset_transfer(void);