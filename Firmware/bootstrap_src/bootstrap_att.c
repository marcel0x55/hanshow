#include "tl_common.h"
#include "main.h"
#include "stack/ble/ble.h"
#include "ota.h"

typedef struct
{
	u16 intervalMin;
	u16 intervalMax;
	u16 latency;
	u16 timeout;
} gap_periConnectParams_t;

extern u8 bootstrap_dev_name[10];

static const u16 clientCharacterCfgUUID = GATT_UUID_CLIENT_CHAR_CFG;
static const u16 serviceChangeUUID = GATT_UUID_SERVICE_CHANGE;
static const u16 my_primaryServiceUUID = GATT_UUID_PRIMARY_SERVICE;
static const u16 my_characterUUID = GATT_UUID_CHARACTER;
static const u16 my_devNameUUID = GATT_UUID_DEVICE_NAME;
static const u16 my_gapServiceUUID = SERVICE_UUID_GENERIC_ACCESS;
static const u16 my_appearanceUIID = GATT_UUID_APPEARANCE;
static const u16 my_periConnParamUUID = GATT_UUID_PERI_CONN_PARAM;
static const u16 my_appearance = GAP_APPEARE_UNKNOWN;
static const u16 my_gattServiceUUID = SERVICE_UUID_GENERIC_ATTRIBUTE;
static const gap_periConnectParams_t my_periConnParameters = {6, 12, 0, 1000};

static u16 serviceChangeVal[2] = {0};
static u8 serviceChangeCCC[2] = {0, 0};

// Battery Service (0x180F)
static const u16 my_batServiceUUID = SERVICE_UUID_BATTERY;
static const u16 my_batCharUUID = CHARACTERISTIC_UUID_BATTERY_LEVEL;
static u8 batteryValueInCCC[2] = {0, 0};
RAM u8 my_batVal[1] = {100};

// Temp placeholder keeps ATT handle numbers aligned with src/app_config.h so src/ota.c compiles unchanged
static const u16 my_tempServiceUUID = 0x181A;
static const u16 my_tempCharUUID = 0x2A1F;
static u8 tempValueInCCC[2] = {0, 0};
RAM u8 my_tempVal[2] = {0, 0};

// OTA Service (0x221F / 0x331F)
static const u16 my_OtaServiceUUID = 0x221f;
static const u16 my_OtaUUID = 0x331f;
static u8 my_OtaData = 0x00;
static u8 my_OtaCCC[2] = {0, 0};

static const u8 my_devNameCharVal[5] = {
	CHAR_PROP_READ | CHAR_PROP_NOTIFY,
	U16_LO(GenericAccess_DeviceName_DP_H), U16_HI(GenericAccess_DeviceName_DP_H),
	U16_LO(GATT_UUID_DEVICE_NAME), U16_HI(GATT_UUID_DEVICE_NAME)
};
static const u8 my_appearanceCharVal[5] = {
	CHAR_PROP_READ,
	U16_LO(GenericAccess_Appearance_DP_H), U16_HI(GenericAccess_Appearance_DP_H),
	U16_LO(GATT_UUID_APPEARANCE), U16_HI(GATT_UUID_APPEARANCE)
};
static const u8 my_periConnParamCharVal[5] = {
	CHAR_PROP_READ,
	U16_LO(CONN_PARAM_DP_H), U16_HI(CONN_PARAM_DP_H),
	U16_LO(GATT_UUID_PERI_CONN_PARAM), U16_HI(GATT_UUID_PERI_CONN_PARAM)
};
static const u8 my_serviceChangeCharVal[5] = {
	CHAR_PROP_INDICATE,
	U16_LO(GenericAttribute_ServiceChanged_DP_H), U16_HI(GenericAttribute_ServiceChanged_DP_H),
	U16_LO(GATT_UUID_SERVICE_CHANGE), U16_HI(GATT_UUID_SERVICE_CHANGE)
};
static const u8 my_batCharVal[5] = {
	CHAR_PROP_READ | CHAR_PROP_NOTIFY,
	U16_LO(BATT_LEVEL_INPUT_DP_H), U16_HI(BATT_LEVEL_INPUT_DP_H),
	U16_LO(CHARACTERISTIC_UUID_BATTERY_LEVEL), U16_HI(CHARACTERISTIC_UUID_BATTERY_LEVEL)
};
static const u8 my_tempCharVal[5] = {
	CHAR_PROP_READ | CHAR_PROP_NOTIFY,
	U16_LO(TEMP_LEVEL_INPUT_DP_H), U16_HI(TEMP_LEVEL_INPUT_DP_H),
	U16_LO(0x2A1F), U16_HI(0x2A1F)
};
static const u8 my_OtaCharVal[5] = {
	CHAR_PROP_NOTIFY | CHAR_PROP_WRITE,
	U16_LO(OTA_CMD_OUT_DP_H), U16_HI(OTA_CMD_OUT_DP_H),
	U16_LO(0x331f), U16_HI(0x331f)
};

extern int bootstrap_ota_write(void *p);

static const attribute_t my_Attributes[] = {
	{OTA_CMD_OUT_DESC_H, 0, 0, 0, 0, 0},
	// 0001 - 0007 GAP
	{7, ATT_PERMISSIONS_READ, 2, 2, (u8 *)(&my_primaryServiceUUID), (u8 *)(&my_gapServiceUUID), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_devNameCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_devNameCharVal), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(bootstrap_dev_name), (u8 *)(&my_devNameUUID), (u8 *)(bootstrap_dev_name), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_appearanceCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_appearanceCharVal), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_appearance), (u8 *)(&my_appearanceUIID), (u8 *)(&my_appearance), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_periConnParamCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_periConnParamCharVal), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_periConnParameters), (u8 *)(&my_periConnParamUUID), (u8 *)(&my_periConnParameters), 0},
	// 0008 - 000B GATT
	{4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)(&my_primaryServiceUUID), (u8 *)(&my_gattServiceUUID), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_serviceChangeCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_serviceChangeCharVal), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(serviceChangeVal), (u8 *)(&serviceChangeUUID), (u8 *)(&serviceChangeVal), 0},
	{0, ATT_PERMISSIONS_RDWR, 2, sizeof(serviceChangeCCC), (u8 *)(&clientCharacterCfgUUID), (u8 *)(serviceChangeCCC), 0},
	// 000C - 000F Battery
	{4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)(&my_primaryServiceUUID), (u8 *)(&my_batServiceUUID), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_batCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_batCharVal), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_batVal), (u8 *)(&my_batCharUUID), (u8 *)(my_batVal), 0},
	{0, ATT_PERMISSIONS_RDWR, 2, sizeof(batteryValueInCCC), (u8 *)(&clientCharacterCfgUUID), (u8 *)(batteryValueInCCC), 0},
	// 0010 - 0013 Temp (handle alignment placeholder only)
	{4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)(&my_primaryServiceUUID), (u8 *)(&my_tempServiceUUID), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_tempCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_tempCharVal), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_tempVal), (u8 *)(&my_tempCharUUID), (u8 *)(my_tempVal), 0},
	{0, ATT_PERMISSIONS_RDWR, 2, sizeof(tempValueInCCC), (u8 *)(&clientCharacterCfgUUID), (u8 *)(tempValueInCCC), 0},
	// 0014 - 0017 OTA (OTA_CMD_OUT_DP_H == 22)
	{4, ATT_PERMISSIONS_READ, 2, 2, (u8 *)(&my_primaryServiceUUID), (u8 *)(&my_OtaServiceUUID), 0},
	{0, ATT_PERMISSIONS_READ, 2, sizeof(my_OtaCharVal), (u8 *)(&my_characterUUID), (u8 *)(my_OtaCharVal), 0},
	{0, ATT_PERMISSIONS_WRITE, 2, sizeof(my_OtaData), (u8 *)(&my_OtaUUID), (&my_OtaData), &bootstrap_ota_write},
	{0, ATT_PERMISSIONS_RDWR, 2, sizeof(my_OtaCCC), (u8 *)(&clientCharacterCfgUUID), (u8 *)(my_OtaCCC), 0},
};

void bootstrap_att_init(void)
{
	bls_att_setAttributeTable((u8 *)my_Attributes);
}
