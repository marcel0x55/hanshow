#include <stdint.h>
#include "tl_common.h"
#include "drivers.h"
#include "stack/ble/ble.h"
#include "vendor/common/user_config.h"
#include "vendor/common/blt_common.h"
#include "app_config.h"
#include "drivers/8258/gpio_8258.h"
#include "main.h"
#include "battery.h"
#include "led.h"
#include "ota.h"

extern void bootstrap_att_init(void);
extern u8 my_batVal[1];

u8 bootstrap_dev_name[10] = {'O', 'T', 'A', '_', '0', '0', '0', '0', '0', '0'};

static u8 adv_name_pkt[] = {11, 0x09, 'O', 'T', 'A', '_', '0', '0', '0', '0', '0', '0'};
static const u8 adv_data[] = {
	2, 0x01, 0x06,            // Flags: LE General Discoverable, BR/EDR Not Supported
	3, 0x03, 0x1F, 0x22,      // Complete List of 16-bit Service UUIDs: OTA 0x221F
	5, 0xFF, 0xCA, 0x71, 0xFF, 0x01 // Bootstrap marker
};

static u8 mac_public[6];
static u8 ble_connected = 0;
static u8 ota_fast_mode = 0;
static u8 conn_blink_pending = 0;
static u32 last_blink_tick = 0;
static u32 last_batt_tick = 0;

static u8 blt_rxfifo_b[64 * 8] = {0};
my_fifo_t blt_rxfifo = {
	64,
	8,
	0,
	0,
	blt_rxfifo_b,
};

static u8 blt_txfifo_b[40 * 16] = {0};
my_fifo_t blt_txfifo = {
	40,
	16,
	0,
	0,
	blt_txfifo_b,
};

_attribute_ram_code_ void irq_handler(void)
{
	irq_blt_sdk_handler();
}

_attribute_ram_code_ static void bootstrap_set_rf_power(u8 e, u8 *p, int n)
{
	(void)e; (void)p; (void)n;
	rf_set_power_level_index(RF_POWER_P0p04dBm);
}

_attribute_ram_code_ static void bootstrap_on_connect(u8 e, u8 *p, int n)
{
	(void)e; (void)p; (void)n;
	ble_connected = 1;
	ota_fast_mode = 0;
	conn_blink_pending = 1;
	bls_l2cap_requestConnParamUpdate(6, 8, 0, 2000);
}

_attribute_ram_code_ static void bootstrap_on_disconnect(u8 e, u8 *p, int n)
{
	(void)e; (void)p; (void)n;
	ble_connected = 0;
	ota_fast_mode = 0;
	conn_blink_pending = 0;
}

_attribute_ram_code_ int bootstrap_ota_write(void *p)
{
	if (!ota_fast_mode)
	{
		ota_fast_mode = 1;
		bls_l2cap_requestConnParamUpdate(6, 8, 0, 2000);
	}
	return custom_otaWrite(p);
}

static void update_battery(void)
{
	u16 mv = get_battery_mv();
	u8 pct = get_battery_level(mv);
	my_batVal[0] = pct;
	if (ble_connected)
	{
		bls_att_pushNotifyData(BATT_LEVEL_INPUT_DP_H, my_batVal, 1);
	}
}

static void init_bootstrap_ble(void)
{
	u8 mac_random_static[6];
	blc_initMacAddress(CFG_ADR_MAC, mac_public, mac_random_static);

	static const char hex_ascii[] = "0123456789ABCDEF";
	bootstrap_dev_name[4] = hex_ascii[mac_public[2] >> 4];
	bootstrap_dev_name[5] = hex_ascii[mac_public[2] & 0x0F];
	bootstrap_dev_name[6] = hex_ascii[mac_public[1] >> 4];
	bootstrap_dev_name[7] = hex_ascii[mac_public[1] & 0x0F];
	bootstrap_dev_name[8] = hex_ascii[mac_public[0] >> 4];
	bootstrap_dev_name[9] = hex_ascii[mac_public[0] & 0x0F];
	memcpy(&adv_name_pkt[2], bootstrap_dev_name, sizeof(bootstrap_dev_name));

	blc_ll_initBasicMCU();
	blc_ll_initStandby_module(mac_public);
	blc_ll_initAdvertising_module(mac_public);
	blc_ll_initConnection_module();
	blc_ll_initSlaveRole_module();

	blc_gap_peripheral_init();
	bootstrap_att_init();
	blc_l2cap_register_handler(blc_l2cap_packet_receive);
	blc_smp_setSecurityLevel(No_Security);

	bls_ll_setAdvData((u8 *)adv_data, sizeof(adv_data));
	bls_ll_setScanRspData((u8 *)adv_name_pkt, sizeof(adv_name_pkt));
	// Fast 100 ms advertising so the OTA updater discovers and connects immediately
	bls_ll_setAdvParam(160, 200, ADV_TYPE_CONNECTABLE_UNDIRECTED, OWN_ADDRESS_PUBLIC, 0, NULL, BLT_ENABLE_ADV_ALL, ADV_FP_NONE);
	bls_ll_setAdvEnable(1);
	bootstrap_set_rf_power(0, 0, 0);

	bls_app_registerEventCallback(BLT_EV_FLAG_SUSPEND_EXIT, &bootstrap_set_rf_power);
	bls_app_registerEventCallback(BLT_EV_FLAG_CONNECT, &bootstrap_on_connect);
	bls_app_registerEventCallback(BLT_EV_FLAG_TERMINATE, &bootstrap_on_disconnect);

	blc_ll_initPowerManagement_module();
	bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN);
	blc_att_setRxMtuSize(250);
}

_attribute_ram_code_ int main(void)
{
	blc_pm_select_internal_32k_crystal();
	cpu_wakeup_init();
	(void)pm_is_MCU_deepRetentionWakeup();
	rf_drv_init(RF_MODE_BLE_1M);
	gpio_init(1);
	clock_init(SYS_CLK_24M_Crystal);
	blc_app_loadCustomizedParameters();

	random_generator_init();
	init_led();
	init_bootstrap_ble();
	update_battery();

	// Distinct 150 ms green boot blink confirms bootstrap firmware is running
	led_blink_pulse(LED_COLOR_GREEN, 50000);
	led_blink_pulse(LED_COLOR_GREEN, 50000);
	led_blink_pulse(LED_COLOR_GREEN, 50000);

	last_blink_tick = clock_time();
	last_batt_tick = last_blink_tick;

	wd_set_interval_ms(15000, CLOCK_SYS_CLOCK_1MS);
	wd_clear();
	wd_start();

	irq_enable();

	while (1)
	{
		wd_clear();
		blt_sdk_main_loop();

		if (conn_blink_pending)
		{
			conn_blink_pending = 0;
			led_blink_pulse(LED_COLOR_BLUE, 40000);
		}

		if (!ota_fast_mode && clock_time_exceed(last_batt_tick, 30u * 1000u * 1000u))
		{
			last_batt_tick = clock_time();
			update_battery();
		}

		// Gentle status blink every 3 s while idle (blue = advertising, green = connected)
		if (!ota_fast_mode && clock_time_exceed(last_blink_tick, 3u * 1000u * 1000u))
		{
			last_blink_tick = clock_time();
			led_blink_pulse(ble_connected ? LED_COLOR_GREEN : LED_COLOR_BLUE, 12000);
		}

		bls_pm_setSuspendMask(SUSPEND_ADV | SUSPEND_CONN);
		wd_clear();
	}
}
