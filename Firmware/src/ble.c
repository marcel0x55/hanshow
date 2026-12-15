#include <stdint.h>
#include "tl_common.h"
#include "main.h"
#include "drivers.h"
#include "vendor/common/user_config.h"
#include "app_config.h"
#include "drivers/8258/gpio_8258.h"
#include "stack/ble/ble.h"
#include "vendor/common/blt_common.h"
#include "ota.h"

#include "ble.h"
#include "cmd_parser.h"
#include "flash.h"
#include "etime.h"
#include "rf_scanner.h"
#include "epd_ble_service.h"
#include "pet.h"

RAM uint8_t ble_connected = 0;
RAM uint8_t ota_started = 0;
extern uint8_t my_tempVal[2];
extern uint8_t my_batVal[1];

RAM uint8_t blt_rxfifo_b[64 * 8] = {0};
RAM my_fifo_t blt_rxfifo = {
	64,
	8,
	0,
	0,
	blt_rxfifo_b,
};

RAM uint8_t blt_txfifo_b[40 * 16] = {0};
RAM my_fifo_t blt_txfifo = {
	40,
	16,
	0,
	0,
	blt_txfifo_b,
};

RAM uint8_t ble_name[] = {11, 0x09, 'S', '2', '4', '_', '0', '0', '0', '0', '0', '0'};

RAM uint8_t advertising_data[] = {
	/*Description*/ 16, 0x16, 0x1a, 0x18,
	/*MAC*/ 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
	/*Temp*/ 0xaa, 0xaa,
	/*Humi*/ 0xbb,
	/*BatL*/ 0xcc,
	/*BatM*/ 0xdd, 0xdd,
	/*Counter*/ 0x00,
	/*Playdate Cat Signature (len=4, type=0xFF, id=0x71CA, stage)*/ 0x04, 0xFF, 0xCA, 0x71, 0x00};

RAM uint8_t mac_public[6];

RAM uint8_t PUB_KEY[28] = {
    0x49,0x88,0x0,0x7a,0x27,0xac,0x38,0xb7,0x16,0x55,0x3c,0xc8,0x57,0x62,0x93,0xc3,0x95,0xef,0x3f,0x63,0x70,0xb2,0xa3,0x96,0x6d,0x4c,0x1a,0x7d
};

RAM uint8_t air_tag_adv_data[31] = {
    0x1e,
    0xff,
    0x4c, 0x00,
    0x12, 0x19,
    0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00,
    0x00,
};

RAM uint8_t AIR_TAG_OPEN = 0;
static uint8_t scan_module_ready = 0;

_attribute_ram_code_ int ble_hci_event_handler(u32 h, u8 *para, int n)
{
	if ((h & HCI_FLAG_EVENT_BT_STD) && ((h & 0xFF) == HCI_EVT_LE_META))
	{
		if (para && n >= 12 && para[0] == HCI_SUB_EVT_LE_ADVERTISING_REPORT)
		{
			event_adv_report_t *pa = (event_adv_report_t *)para;
			uint8_t adv_len = pa->len;
			int8_t rssi = -80;
			if ((11 + adv_len) < n)
			{
				rssi = (int8_t)pa->data[adv_len];
			}
			if (adv_len > 31 || (11 + (int)adv_len) > n)
			{
				adv_len = (n > 11) ? (uint8_t)(n - 11) : 0;
				if (adv_len > 31)
				{
					adv_len = 31;
				}
			}
			rf_scanner_on_adv_report(pa->mac, pa->adr_type, pa->event_type, pa->data, adv_len, rssi);
		}
	}
	return 0;
}

_attribute_ram_code_ void ble_init_deepRetn(void)
{
	// LL scanning callbacks/state in liblt_8258.a live in .bss and are zeroed by deep-retention wakeup
	blc_ll_initScanning_module(mac_public);
	blc_hci_le_setEventMask_cmd(HCI_LE_EVT_MASK_ADVERTISING_REPORT);
	blc_hci_registerControllerEventHandler(ble_hci_event_handler);
	scan_module_ready = 1;
}

_attribute_ram_code_ void ble_ensure_scan_ready(void)
{
	if (!scan_module_ready || !blc_ll_procScanPktCb || !blc_ll_procScanDatCb)
	{
		ble_init_deepRetn();
	}
}

_attribute_ram_code_ void app_switch_to_indirect_adv(uint8_t e, uint8_t *p, int n)
{
	bls_ll_setAdvParam(ADVERTISING_INTERVAL, ADVERTISING_INTERVAL + 50, ADV_TYPE_CONNECTABLE_UNDIRECTED, OWN_ADDRESS_PUBLIC, 0, NULL, BLT_ENABLE_ADV_ALL, ADV_FP_NONE);
	bls_ll_setAdvEnable(1);
}

_attribute_ram_code_ void ble_disconnect_callback(uint8_t e, uint8_t *p, int n)
{
	if (rf_scanner_get_stats()->scanning_active)
	{
		rf_scanner_stop_window(get_unix_time());
	}
	ble_connected = 0;
	ota_started = 0;
	epd_ble_reset_transfer();
#if (UART_PRINT_DEBUG_ENABLE)
	printf("BLE disconnected\r\n");
#endif
}

_attribute_ram_code_ void user_set_rf_power(uint8_t e, uint8_t *p, int n)
{
	rf_set_power_level_index(RF_POWER_P0p04dBm);
}

_attribute_ram_code_ void ble_connect_callback(uint8_t e, uint8_t *p, int n)
{
	if (rf_scanner_get_stats()->scanning_active)
	{
		rf_scanner_stop_window(get_unix_time());
	}
	ble_connected = 1;
	ota_started = 0;
	ble_set_connection_speed(200);
#if (UART_PRINT_DEBUG_ENABLE)
	printf("BLE connected\r\n");
#endif
}

_attribute_ram_code_ void ble_set_connection_speed(uint16_t speed)
{
	uint16_t latency = (speed >= 100u) ? 4u : 0u;
	bls_l2cap_requestConnParamUpdate(speed, speed + 2, latency, 2000);
}

_attribute_ram_code_ int otaWritePre(void *p)
{
	if (ota_started == 0)
	{
		ota_started = 1;
		ble_set_connection_speed(6);
	}
	return custom_otaWrite(p);
}

_attribute_ram_code_ int RxTxWrite(void *p)
{
	cmd_parser(p);
	return 0;
}

_attribute_ram_code_ static void app_wakeup_low_power_cb(int wake_type)
{
	(void)wake_type;
}

_attribute_ram_code_ void blt_pm_proc(void)
{
	bls_pm_setSuspendMask(SUSPEND_ADV | DEEPSLEEP_RETENTION_ADV | SUSPEND_CONN | DEEPSLEEP_RETENTION_CONN);
}

void init_ble(void)
{
	uint8_t mac_random_static[6];

    if (AIR_TAG_OPEN) {
        mac_public[5] = PUB_KEY[0] | 0b11000000;
        mac_public[4] = PUB_KEY[1];
        mac_public[3] = PUB_KEY[2];
        mac_public[2] = PUB_KEY[3];
        mac_public[1] = PUB_KEY[4];
        mac_public[0] = PUB_KEY[5];

        blc_setMacAddress(CFG_ADR_MAC, mac_public);
    } else {
        blc_initMacAddress(CFG_ADR_MAC, mac_public, mac_random_static);
    }

	const char *hex_ascii = {"0123456789ABCDEF"};
	ble_name[6] = hex_ascii[mac_public[2] >> 4];
	ble_name[7] = hex_ascii[mac_public[2] & 0x0f];
	ble_name[8] = hex_ascii[mac_public[1] >> 4];
	ble_name[9] = hex_ascii[mac_public[1] & 0x0f];
	ble_name[10] = hex_ascii[mac_public[0] >> 4];
	ble_name[11] = hex_ascii[mac_public[0] & 0x0f];

	advertising_data[4] = mac_public[5];
	advertising_data[5] = mac_public[4];
	advertising_data[6] = mac_public[3];
	advertising_data[7] = mac_public[2];
	advertising_data[8] = mac_public[1];
	advertising_data[9] = mac_public[0];

	////// Controller Initialization //////////
	blc_ll_initBasicMCU();
	blc_ll_initStandby_module(mac_public);
	blc_ll_initAdvertising_module(mac_public);
	blc_ll_initScanning_module(mac_public);
	blc_ll_initConnection_module();
	blc_ll_initSlaveRole_module();

	////// Host Initialization //////////
	blc_gap_peripheral_init();
	extern void my_att_init();
	my_att_init();
	blc_l2cap_register_handler(blc_l2cap_packet_receive);
	blc_smp_setSecurityLevel(No_Security);

	////// Passive Scanner / HCI Events //////////
	blc_hci_le_setEventMask_cmd(HCI_LE_EVT_MASK_ADVERTISING_REPORT);
	blc_hci_registerControllerEventHandler(ble_hci_event_handler);
	scan_module_ready = 1;

	////// USER application initialization //////////
	bls_ll_setScanRspData((uint8_t *)ble_name, sizeof(ble_name));
	bls_ll_setAdvParam(ADVERTISING_INTERVAL, ADVERTISING_INTERVAL + 50, ADV_TYPE_CONNECTABLE_UNDIRECTED, OWN_ADDRESS_PUBLIC, 0, NULL, BLT_ENABLE_ADV_ALL, ADV_FP_NONE);
	bls_ll_setAdvEnable(1);
	user_set_rf_power(0, 0, 0);
	bls_app_registerEventCallback(BLT_EV_FLAG_SUSPEND_EXIT, &user_set_rf_power);
	bls_app_registerEventCallback(BLT_EV_FLAG_CONNECT, &ble_connect_callback);
	bls_app_registerEventCallback(BLT_EV_FLAG_TERMINATE, &ble_disconnect_callback);

	////// Power Management initialization //////////
	blc_ll_initPowerManagement_module();
	bls_pm_registerAppWakeupLowPowerCb(app_wakeup_low_power_cb);
	bls_pm_setSuspendMask(SUSPEND_ADV | DEEPSLEEP_RETENTION_ADV | SUSPEND_CONN | DEEPSLEEP_RETENTION_CONN);
	blc_pm_setDeepsleepRetentionThreshold(95, 95);
	blc_pm_setDeepsleepRetentionEarlyWakeupTiming(240);
	blc_pm_setDeepsleepRetentionType(DEEPSLEEP_MODE_RET_SRAM_LOW32K);
	blc_att_setRxMtuSize(250);
}

_attribute_ram_code_ bool ble_get_connected(void)
{
	return ble_connected;
}

_attribute_ram_code_ bool ble_get_ota_started(void)
{
	return ota_started;
}

_attribute_ram_code_ void set_adv_data(int16_t temp, uint8_t battery_level, uint16_t battery_mv)
{
	advertising_data[10] = temp >> 8;
	advertising_data[11] = temp & 0xff;

	advertising_data[13] = battery_level;

	advertising_data[14] = battery_mv >> 8;
	advertising_data[15] = battery_mv & 0xff;

	advertising_data[16]++;
	advertising_data[21] = pet_state.stage;

	bls_ll_setAdvData((uint8_t *)advertising_data, sizeof(advertising_data));
}

_attribute_ram_code_ void set_air_tag_adv_data(void)
{
    if (AIR_TAG_OPEN) {
        memcpy(&air_tag_adv_data[7], &PUB_KEY[6], 22);
        air_tag_adv_data[29] = PUB_KEY[0] >> 6;

        bls_ll_setAdvData((uint8_t *)air_tag_adv_data, sizeof(air_tag_adv_data));
    }
}

_attribute_ram_code_ void ble_send_temp(int16_t temp)
{
	my_tempVal[0] = temp & 0xFF;
	my_tempVal[1] = temp >> 8;
	if (ble_connected)
		bls_att_pushNotifyData(TEMP_LEVEL_INPUT_DP_H, my_tempVal, 2);
}

_attribute_ram_code_ void ble_send_battery(uint8_t value)
{
	my_batVal[0] = value;
	if (ble_connected)
		bls_att_pushNotifyData(BATT_LEVEL_INPUT_DP_H, (uint8_t *)my_batVal, 1);
}

void ble_send_rxtx_notify(const uint8_t *data, uint8_t len)
{
	if (ble_connected && data && len > 0)
	{
		bls_att_pushNotifyData(RxTx_CMD_OUT_DP_H, (uint8_t *)data, len);
	}
}
