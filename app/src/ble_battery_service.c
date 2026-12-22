/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <zephyr/bluetooth/att.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>

#include "battery_service.h"
#include "ble_battery_service.h"
#include "btsig/battery_level.h"
#include "btsig/battery_level_status.h"
#include "btsig/descriptors/client_characteristic_configuration.h"
#include "btsig/enumerations.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/types/uuid.h"

LOG_MODULE_REGISTER(ble_battery_service, CONFIG_LOG_DEFAULT_LEVEL);

extern const struct bt_gatt_service_static bas_svc;

#define BAS_LEVEL_WIRE_LEN 1U
#define BAS_BLS_WIRE_MAX   7U
#define BAS_CCC_WIRE_LEN   2U

/* BAS 1.5 defines Low and Critical qualitatively. These percentages are the
 * product mapping used to fill the Battery Charge Level bits.
 */
static const uint8_t BATTERY_GOOD_THRESHOLD = 75U;
static const uint8_t BATTERY_LOW_THRESHOLD = 25U;
static const uint8_t BATTERY_LEVEL_MAX = 100U;
static const uint32_t BLE_STACK_READY_DELAY_MS = 100U;

/* GSS 3.31.2 Wireless External Power Source Connected: 0 = No. The generated
 * enumerations header does not emit a wireless-specific enum.
 */
static const int32_t BAS_WIRELESS_POWER_NOT_CONNECTED = 0;

enum bas_attr_idx {
	BAS_ATTR_IDX_LEVEL = 2,
	BAS_ATTR_IDX_BLS = 5,
};

static struct k_work_delayable battery_poll_work;
static uint32_t connected_count;

static struct {
	uint8_t level;
	bool charging;
	bool fault;
	bool service_required;
	bool level_known;
	bool level_notify_enabled;
	bool bls_notify_enabled;
	bool initialized;
	uint8_t level_wire[BAS_LEVEL_WIRE_LEN];
	uint8_t level_len;
	uint8_t bls_wire[BAS_BLS_WIRE_MAX];
	uint8_t bls_len;
} ble_battery_state;

static btsig_uuid bas_uuid16(uint16_t value)
{
	btsig_uuid uuid = {
		.kind = BTSIG_UUID_KIND_16,
	};

	uuid.as.u16 = value;
	return uuid;
}

static bool bas_membership_permits(uint16_t characteristic_uuid)
{
	btsig_uuid service = bas_uuid16(BT_UUID_BAS_VAL);
	btsig_uuid characteristic = bas_uuid16(characteristic_uuid);
	btsig_error err = btsig_service_permits_characteristic(&service, &characteristic);

	return err.status == BTSIG_OK;
}

static ssize_t bas_att_error_from_errno(int err)
{
	if (err == -ERANGE) {
		return BT_GATT_ERR(BT_ATT_ERR_OUT_OF_RANGE);
	}

	return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
}

static int32_t charge_level_from_percent(uint8_t level)
{
	if (level > BATTERY_GOOD_THRESHOLD) {
		return BTSIG_BATTERY_CHARGE_LEVEL_GOOD;
	}
	if (level > BATTERY_LOW_THRESHOLD) {
		return BTSIG_BATTERY_CHARGE_LEVEL_LOW;
	}

	return BTSIG_BATTERY_CHARGE_LEVEL_CRITICAL;
}

static int encode_level_wire(uint8_t level, uint8_t *wire, size_t wire_size, size_t *written)
{
	btsig_battery_level value = {
		.battery_level = level,
	};
	btsig_error err = btsig_encode_battery_level(&value, wire, wire_size, written);

	if (err.status == BTSIG_OUT_OF_RANGE) {
		return -ERANGE;
	}
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	return 0;
}

static void fill_bls_value(btsig_battery_level_status *value)
{
	memset(value, 0, sizeof(*value));

	value->power_state = BTSIG_POWER_STATE_BATTERY_PRESENT;
	value->wired_external_power_source_connected =
		ble_battery_state.charging ? BTSIG_WIRED_EXTERNAL_POWER_SOURCE_CONNECTED_YES
					   : BTSIG_WIRED_EXTERNAL_POWER_SOURCE_CONNECTED_NO;
	value->wireless_external_power_source_connected = BAS_WIRELESS_POWER_NOT_CONNECTED;
	value->battery_charge_state = ble_battery_state.charging
					      ? BTSIG_BATTERY_CHARGE_STATE_CHARGING
					      : BTSIG_BATTERY_CHARGE_STATE_DISCHARGING_ACTIVE;
	value->battery_charge_level = ble_battery_state.level_known
					      ? charge_level_from_percent(ble_battery_state.level)
					      : BTSIG_BATTERY_CHARGE_LEVEL_UNKNOWN;
	value->charging_type = BTSIG_CHARGING_TYPE_UNKNOWN_OR_NOT_CHARGING;
	value->flags = BTSIG_BATTERY_LEVEL_STATUS_FLAGS_ADDITIONAL_STATUS_PRESENT;
	if (ble_battery_state.level_known) {
		value->flags |= BTSIG_BATTERY_LEVEL_STATUS_FLAGS_BATTERY_LEVEL_PRESENT;
		value->battery_level = ble_battery_state.level;
	}
	value->additional_status =
		ble_battery_state.fault ? BTSIG_ADDITIONAL_STATUS_BATTERY_FAULT : 0U;
	value->service_required = ble_battery_state.service_required
					  ? BTSIG_SERVICE_REQUIRED_TRUE_VALUE
					  : BTSIG_SERVICE_REQUIRED_FALSE_VALUE;
}

static int encode_bls_wire(uint8_t *wire, size_t wire_size, size_t *written)
{
	btsig_battery_level_status value;
	btsig_error err;

	fill_bls_value(&value);
	err = btsig_encode_battery_level_status(&value, wire, wire_size, written);
	if (err.status == BTSIG_OUT_OF_RANGE) {
		return -ERANGE;
	}
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	return 0;
}

static int cache_encoded_state(void)
{
	uint8_t level_wire[BAS_LEVEL_WIRE_LEN];
	uint8_t bls_wire[BAS_BLS_WIRE_MAX];
	size_t level_written = 0;
	size_t bls_written = 0;
	int ret;

	if (ble_battery_state.level_known) {
		ret = encode_level_wire(ble_battery_state.level, level_wire, sizeof(level_wire),
					&level_written);
		if (ret != 0) {
			return ret;
		}
	}

	ret = encode_bls_wire(bls_wire, sizeof(bls_wire), &bls_written);
	if (ret != 0) {
		return ret;
	}

	if (ble_battery_state.level_known) {
		memcpy(ble_battery_state.level_wire, level_wire, level_written);
		ble_battery_state.level_len = (uint8_t)level_written;
	}
	memcpy(ble_battery_state.bls_wire, bls_wire, bls_written);
	ble_battery_state.bls_len = (uint8_t)bls_written;
	return 0;
}

static int decode_bls(const uint8_t *wire, uint8_t wire_len, btsig_battery_level_status *out)
{
	btsig_bytes input = {
		.data = wire,
		.size = wire_len,
	};
	btsig_error err = btsig_decode_battery_level_status(input, NULL, out);

	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	return 0;
}

static bool power_state_changed(const btsig_battery_level_status *old_status,
				const btsig_battery_level_status *new_status)
{
	return old_status->power_state != new_status->power_state ||
	       old_status->wired_external_power_source_connected !=
		       new_status->wired_external_power_source_connected ||
	       old_status->wireless_external_power_source_connected !=
		       new_status->wireless_external_power_source_connected ||
	       old_status->battery_charge_state != new_status->battery_charge_state ||
	       old_status->battery_charge_level != new_status->battery_charge_level ||
	       old_status->charging_type != new_status->charging_type ||
	       old_status->charging_fault_reason != new_status->charging_fault_reason;
}

static uint8_t abs_level_delta(uint8_t old_level, uint8_t new_level)
{
	return (old_level > new_level) ? (uint8_t)(old_level - new_level)
				       : (uint8_t)(new_level - old_level);
}

static void notify_attr(const struct bt_gatt_attr *attr, const uint8_t *wire, uint8_t wire_len)
{
	int ret = bt_gatt_notify(NULL, attr, wire, wire_len);

	if (ret) {
		LOG_WRN("Failed to send Battery Service notification: %d", ret);
	}
}

static void notify_after_update(const uint8_t *old_level_wire, uint8_t old_level_len,
				bool old_level_known, const uint8_t *old_bls_wire,
				uint8_t old_bls_len)
{
	btsig_battery_level_status old_bls = {0};
	btsig_battery_level_status new_bls = {0};
	bool level_changed;
	bool level_notified = false;
	bool bls_decoded;
	bool bls_shall_notify;
	bool bls_may_notify;

	level_changed = ble_battery_state.level_known &&
			(!old_level_known || old_level_len != ble_battery_state.level_len ||
			 memcmp(old_level_wire, ble_battery_state.level_wire,
				ble_battery_state.level_len) != 0);

	if (level_changed && ble_battery_state.level_notify_enabled) {
		notify_attr(&bas_svc.attrs[BAS_ATTR_IDX_LEVEL], ble_battery_state.level_wire,
			    ble_battery_state.level_len);
		level_notified = true;
	}

	if (!ble_battery_state.bls_notify_enabled || ble_battery_state.bls_len == 0U) {
		return;
	}

	bls_decoded =
		(old_bls_len > 0U && decode_bls(old_bls_wire, old_bls_len, &old_bls) == 0 &&
		 decode_bls(ble_battery_state.bls_wire, ble_battery_state.bls_len, &new_bls) == 0);
	if (!bls_decoded) {
		return;
	}

	bls_shall_notify =
		power_state_changed(&old_bls, &new_bls) ||
		old_bls.service_required != new_bls.service_required ||
		(level_notified &&
		 (new_bls.flags & BTSIG_BATTERY_LEVEL_STATUS_FLAGS_BATTERY_LEVEL_PRESENT) != 0U);
	bls_may_notify =
		((new_bls.flags & BTSIG_BATTERY_LEVEL_STATUS_FLAGS_BATTERY_LEVEL_PRESENT) != 0U) &&
		((old_bls.flags & BTSIG_BATTERY_LEVEL_STATUS_FLAGS_BATTERY_LEVEL_PRESENT) != 0U) &&
		abs_level_delta(old_bls.battery_level, new_bls.battery_level) >= 1U;

	if (bls_shall_notify || bls_may_notify) {
		notify_attr(&bas_svc.attrs[BAS_ATTR_IDX_BLS], ble_battery_state.bls_wire,
			    ble_battery_state.bls_len);
	}
}

static int apply_state(uint8_t level, bool charging, bool level_known)
{
	uint8_t old_level_wire[BAS_LEVEL_WIRE_LEN];
	uint8_t old_bls_wire[BAS_BLS_WIRE_MAX];
	uint8_t old_level_len = ble_battery_state.level_len;
	uint8_t old_bls_len = ble_battery_state.bls_len;
	bool old_level_known = ble_battery_state.level_known;
	int ret;

	if (level_known && level > BATTERY_LEVEL_MAX) {
		LOG_ERR("Battery level %u is outside the GSS range 0 to 100", level);
		return -ERANGE;
	}

	if (old_level_known == level_known && ble_battery_state.charging == charging &&
	    (!level_known || ble_battery_state.level == level) && old_bls_len > 0U) {
		return 0;
	}

	memcpy(old_level_wire, ble_battery_state.level_wire, old_level_len);
	memcpy(old_bls_wire, ble_battery_state.bls_wire, old_bls_len);

	ble_battery_state.charging = charging;
	if (level_known) {
		ble_battery_state.level = level;
		ble_battery_state.level_known = true;
	}

	ret = cache_encoded_state();
	if (ret != 0) {
		ble_battery_state.level_known = old_level_known;
		ble_battery_state.level_len = old_level_len;
		ble_battery_state.bls_len = old_bls_len;
		memcpy(ble_battery_state.level_wire, old_level_wire, old_level_len);
		memcpy(ble_battery_state.bls_wire, old_bls_wire, old_bls_len);
		return ret;
	}

	notify_after_update(old_level_wire, old_level_len, old_level_known, old_bls_wire,
			    old_bls_len);
	return 0;
}

static int refresh_from_hardware(void)
{
	int bat_level;
	bool charging;

	if (!ble_battery_state.initialized) {
		return -ENODEV;
	}

	bat_level = battery_service_get_level();
	charging = battery_service_is_charging();
	if (bat_level < 0) {
		LOG_WRN("Battery read failed: %d", bat_level);
		if (ble_battery_state.level_known) {
			(void)apply_state(ble_battery_state.level, charging, true);
		} else {
			(void)apply_state(0U, charging, false);
		}
		return bat_level;
	}
	if (bat_level > (int)BATTERY_LEVEL_MAX) {
		LOG_ERR("Battery level %d is outside the GSS range 0 to 100", bat_level);
		return -ERANGE;
	}

	return apply_state((uint8_t)bat_level, charging, true);
}

static ssize_t read_cached_wire(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset, const uint8_t *wire,
				uint8_t wire_len)
{
	if (wire_len == 0U) {
		return bas_att_error_from_errno(-ENODATA);
	}

	return bt_gatt_attr_read(conn, attr, buf, len, offset, wire, wire_len);
}

static ssize_t read_battery_level(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				  uint16_t len, uint16_t offset)
{
	int ret = refresh_from_hardware();

	if (ret != 0 && !ble_battery_state.level_known) {
		return bas_att_error_from_errno(ret);
	}
	if (!ble_battery_state.level_known) {
		return bas_att_error_from_errno(-ENODATA);
	}

	return read_cached_wire(conn, attr, buf, len, offset, ble_battery_state.level_wire,
				ble_battery_state.level_len);
}

static ssize_t read_battery_level_status(struct bt_conn *conn, const struct bt_gatt_attr *attr,
					 void *buf, uint16_t len, uint16_t offset)
{
	int ret = refresh_from_hardware();

	if (ble_battery_state.bls_len == 0U) {
		return bas_att_error_from_errno(ret != 0 ? ret : -ENODATA);
	}

	return read_cached_wire(conn, attr, buf, len, offset, ble_battery_state.bls_wire,
				ble_battery_state.bls_len);
}

static bool ccc_notify_enabled(uint16_t zephyr_ccc_value)
{
	btsig_client_characteristic_configuration encoded = {0};
	btsig_client_characteristic_configuration decoded = {0};
	uint8_t wire[BAS_CCC_WIRE_LEN];
	size_t written = 0;
	btsig_bytes input;
	btsig_error err;

	if (zephyr_ccc_value == BT_GATT_CCC_NOTIFY) {
		encoded.characteristic_configuration_bits =
			BTSIG_CHARACTERISTIC_CONFIGURATION_BITS_NOTIFICATION;
	}

	err = btsig_encode_client_characteristic_configuration(&encoded, wire, sizeof(wire),
							       &written);
	if (err.status != BTSIG_OK || written != BAS_CCC_WIRE_LEN) {
		return false;
	}

	input.data = wire;
	input.size = written;
	err = btsig_decode_client_characteristic_configuration(input, NULL, &decoded);
	if (err.status != BTSIG_OK) {
		return false;
	}

	return (decoded.characteristic_configuration_bits &
		BTSIG_CHARACTERISTIC_CONFIGURATION_BITS_NOTIFICATION) != 0U;
}

static void level_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	ble_battery_state.level_notify_enabled = ccc_notify_enabled(value);
	LOG_INF("Battery Level notifications %s",
		ble_battery_state.level_notify_enabled ? "enabled" : "disabled");
}

static void bls_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	ble_battery_state.bls_notify_enabled = ccc_notify_enabled(value);
	LOG_INF("Battery Level Status notifications %s",
		ble_battery_state.bls_notify_enabled ? "enabled" : "disabled");
}

BT_GATT_SERVICE_DEFINE(bas_svc, BT_GATT_PRIMARY_SERVICE(BT_UUID_BAS),

		       BT_GATT_CHARACTERISTIC(BT_UUID_BAS_BATTERY_LEVEL,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
					      BT_GATT_PERM_READ, read_battery_level, NULL, NULL),
		       BT_GATT_CCC(level_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

		       BT_GATT_CHARACTERISTIC(BT_UUID_BAS_BATTERY_LEVEL_STATUS,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
					      BT_GATT_PERM_READ, read_battery_level_status, NULL,
					      NULL),
		       BT_GATT_CCC(bls_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE), );

static void charging_status_changed(bool charging)
{
	if (!ble_battery_state.initialized || connected_count == 0U) {
		return;
	}

	ble_battery_state.charging = charging;
	(void)ble_battery_service_update();
}

static void battery_poll_work_handler(struct k_work *work)
{
	ARG_UNUSED(work);

	if (!ble_battery_state.initialized || connected_count == 0U) {
		return;
	}

	int ret = ble_battery_service_update();
	if (ret != 0 && ret != -ENODATA) {
		LOG_WRN("Periodic BLE battery update failed: %d", ret);
	}

#if IS_ENABLED(CONFIG_SENSOR_PERIODIC_SAMPLING)
	k_work_reschedule(&battery_poll_work, K_SECONDS(CONFIG_SENSOR_ENV_INTERVAL_SEC));
#endif
}

int ble_battery_service_init(void)
{
	int ret;

	LOG_INF("Initializing BLE Battery Service");
	k_work_init_delayable(&battery_poll_work, battery_poll_work_handler);
	k_msleep((int32_t)BLE_STACK_READY_DELAY_MS);

	if (!bas_membership_permits(BT_UUID_BAS_BATTERY_LEVEL_VAL) ||
	    !bas_membership_permits(BT_UUID_BAS_BATTERY_LEVEL_STATUS_VAL)) {
		LOG_ERR("Battery Service membership helper rejected Battery Level or Battery "
			"Level Status");
		return -ENOTSUP;
	}
	if (bas_membership_permits(BT_UUID_GATT_CO2CONC_VAL)) {
		LOG_ERR("CO2 membership on Battery Service is unexpected for this port");
		return -ENOTSUP;
	}

	memset(&ble_battery_state, 0, sizeof(ble_battery_state));
	ret = cache_encoded_state();
	if (ret != 0) {
		LOG_ERR("Failed to encode initial Battery Level Status: %d", ret);
		return ret;
	}

	battery_service_register_charging_callback(charging_status_changed);
	ble_battery_state.initialized = true;
	LOG_INF("BLE Battery Service initialized (updates on GATT connect)");
	return 0;
}

int ble_battery_service_on_connected(void)
{
	if (!ble_battery_state.initialized) {
		return -ENODEV;
	}

	connected_count++;
	LOG_INF("GATT client connected (count=%u): starting BAS updates",
		(unsigned int)connected_count);

	int ret = ble_battery_service_update();
	if (ret != 0 && ret != -ENODATA) {
		LOG_WRN("Initial BLE battery update on connect failed: %d", ret);
	}

#if IS_ENABLED(CONFIG_SENSOR_PERIODIC_SAMPLING)
	k_work_reschedule(&battery_poll_work, K_SECONDS(CONFIG_SENSOR_ENV_INTERVAL_SEC));
#endif
	return 0;
}

void ble_battery_service_on_disconnected(void)
{
	if (connected_count == 0U) {
		LOG_WRN("on_disconnected with no tracked connections");
		return;
	}

	connected_count--;
	LOG_INF("GATT client disconnected (count=%u)", (unsigned int)connected_count);

	if (connected_count == 0U) {
#if IS_ENABLED(CONFIG_SENSOR_PERIODIC_SAMPLING)
		k_work_cancel_delayable(&battery_poll_work);
#endif
	}
}

int ble_battery_service_update(void)
{
	if (!ble_battery_state.initialized) {
		LOG_ERR("BLE Battery service not initialized");
		return -ENODEV;
	}

	return refresh_from_hardware();
}

int ble_battery_service_update_manual(uint8_t level, bool charging)
{
	if (!ble_battery_state.initialized) {
		LOG_ERR("BLE Battery service not initialized");
		return -ENODEV;
	}

	return apply_state(level, charging, true);
}

uint8_t ble_battery_service_get_level(void)
{
	if (!ble_battery_state.initialized || !ble_battery_state.level_known) {
		return 0;
	}

	return ble_battery_state.level;
}

bool ble_battery_service_is_charging(void)
{
	return ble_battery_state.charging;
}

int ble_battery_service_set_fault(bool fault_present)
{
	int ret;

	if (!ble_battery_state.initialized) {
		LOG_ERR("BLE Battery service not initialized");
		return -ENODEV;
	}

	if (ble_battery_state.fault == fault_present) {
		return 0;
	}

	ble_battery_state.fault = fault_present;
	ret = cache_encoded_state();
	if (ret != 0) {
		ble_battery_state.fault = !fault_present;
		return ret;
	}

	/* BAS 1.1 shall notify BLS only for Power State, Service Required, or a
	 * Battery Level characteristic notify. Battery Fault is not listed.
	 */
	LOG_INF("BLE Battery fault status set to: %s", fault_present ? "fault" : "no fault");
	return 0;
}

int ble_battery_service_set_service_required(bool required)
{
	uint8_t old_level_wire[BAS_LEVEL_WIRE_LEN];
	uint8_t old_bls_wire[BAS_BLS_WIRE_MAX];
	uint8_t old_level_len;
	uint8_t old_bls_len;
	bool old_level_known;
	int ret;

	if (!ble_battery_state.initialized) {
		LOG_ERR("BLE Battery service not initialized");
		return -ENODEV;
	}

	if (ble_battery_state.service_required == required) {
		return 0;
	}

	old_level_len = ble_battery_state.level_len;
	old_bls_len = ble_battery_state.bls_len;
	old_level_known = ble_battery_state.level_known;
	memcpy(old_level_wire, ble_battery_state.level_wire, old_level_len);
	memcpy(old_bls_wire, ble_battery_state.bls_wire, old_bls_len);

	ble_battery_state.service_required = required;
	ret = cache_encoded_state();
	if (ret != 0) {
		ble_battery_state.service_required = !required;
		return ret;
	}

	notify_after_update(old_level_wire, old_level_len, old_level_known, old_bls_wire,
			    old_bls_len);
	LOG_INF("BLE Battery service required status set to: %s",
		required ? "required" : "not required");
	return 0;
}

int ble_battery_service_local_ccc(bool status_characteristic, bool notify)
{
	uint16_t value = notify ? BT_GATT_CCC_NOTIFY : 0;

	if (!ble_battery_state.initialized) {
		return -ENODEV;
	}

	if (status_characteristic) {
		bls_ccc_cfg_changed(NULL, value);
	} else {
		level_ccc_cfg_changed(NULL, value);
	}

	return 0;
}
