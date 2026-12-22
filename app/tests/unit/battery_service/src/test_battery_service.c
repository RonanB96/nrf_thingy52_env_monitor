/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <errno.h>
#include <string.h>

#include <zephyr/bluetooth/gatt.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/logging/log.h>
#include <zephyr/ztest.h>

#include "ble_battery_service.h"
#include "bt_gatt.h"
#include "btsig/battery_level.h"
#include "btsig/battery_level_status.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/types/uuid.h"
#include "mock_battery_service.h"

LOG_MODULE_REGISTER(test_battery_service, CONFIG_LOG_DEFAULT_LEVEL);

extern const struct bt_gatt_service_static bas_svc;

#define BAS_VAL_LEVEL 2
#define BAS_VAL_BLS   5

static ssize_t capture_attr_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				 uint16_t buf_len, uint16_t offset, const void *value,
				 uint16_t value_len)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);

	if (buf != NULL && value != NULL) {
		uint16_t copy_len = MIN(buf_len, value_len);
		memcpy(buf, value, copy_len);
	}
	return (ssize_t)value_len;
}

static void before_each(void *f)
{
	ARG_UNUSED(f);
	BATTERY_SERVICE_FFF_FAKES_LIST(RESET_FAKE);
	BT_GATT_FFF_FAKES_LIST(RESET_FAKE);
	bt_gatt_attr_read_fake.custom_fake = capture_attr_read;
	battery_service_get_level_fake.return_val = -ENODATA;
	battery_service_is_charging_fake.return_val = false;
}

static bool table_has_uuid16(uint16_t uuid)
{
	size_t i;

	for (i = 0; i < bas_svc.attr_count; i++) {
		if (bas_svc.attrs[i].uuid != NULL &&
		    bas_svc.attrs[i].uuid->type == BT_UUID_TYPE_16 &&
		    BT_UUID_16(bas_svc.attrs[i].uuid)->val == uuid) {
			return true;
		}
	}

	return false;
}

static void seed_hardware(int level, bool charging)
{
	battery_service_get_level_fake.return_val = level;
	battery_service_is_charging_fake.return_val = charging;
}

static ssize_t read_level(uint8_t *buf, uint16_t len)
{
	const struct bt_gatt_attr *attr = &bas_svc.attrs[BAS_VAL_LEVEL];

	return attr->read(NULL, attr, buf, len, 0);
}

static ssize_t read_bls(uint8_t *buf, uint16_t len)
{
	const struct bt_gatt_attr *attr = &bas_svc.attrs[BAS_VAL_BLS];

	return attr->read(NULL, attr, buf, len, 0);
}

static void decode_level(const uint8_t *buf, size_t len, btsig_battery_level *out)
{
	btsig_bytes input = {
		.data = buf,
		.size = len,
	};

	zassert_equal(btsig_decode_battery_level(input, NULL, out).status, BTSIG_OK);
}

static void decode_bls(const uint8_t *buf, size_t len, btsig_battery_level_status *out)
{
	btsig_bytes input = {
		.data = buf,
		.size = len,
	};

	zassert_equal(btsig_decode_battery_level_status(input, NULL, out).status, BTSIG_OK);
}

ZTEST_SUITE(battery_service, NULL, NULL, before_each, NULL, NULL);

ZTEST(battery_service, test_a_guard_update_manual_not_initialized)
{
	int ret = ble_battery_service_update_manual(50, false);

	zassert_equal(ret, -ENODEV, "Expected -ENODEV before init, got %d", ret);
}

ZTEST(battery_service, test_a_guard_update_not_initialized)
{
	int ret = ble_battery_service_update();

	zassert_equal(ret, -ENODEV, "Expected -ENODEV before init, got %d", ret);
}

ZTEST(battery_service, test_a_guard_set_fault_not_initialized)
{
	int ret = ble_battery_service_set_fault(true);

	zassert_equal(ret, -ENODEV, "Expected -ENODEV before init, got %d", ret);
}

ZTEST(battery_service, test_a_guard_set_service_required_not_initialized)
{
	int ret = ble_battery_service_set_service_required(true);

	zassert_equal(ret, -ENODEV, "Expected -ENODEV before init, got %d", ret);
}

ZTEST(battery_service, test_a_get_level_not_initialized_returns_zero)
{
	zassert_equal(ble_battery_service_get_level(), 0, "Cached level must be 0 before init");
}

ZTEST(battery_service, test_membership_permits_battery_characteristics)
{
	btsig_uuid bas = {.kind = BTSIG_UUID_KIND_16};
	btsig_uuid level = {.kind = BTSIG_UUID_KIND_16};
	btsig_uuid status = {.kind = BTSIG_UUID_KIND_16};
	btsig_uuid co2 = {.kind = BTSIG_UUID_KIND_16};

	bas.as.u16 = BT_UUID_BAS_VAL;
	level.as.u16 = BT_UUID_BAS_BATTERY_LEVEL_VAL;
	status.as.u16 = BT_UUID_BAS_BATTERY_LEVEL_STATUS_VAL;
	co2.as.u16 = BT_UUID_GATT_CO2CONC_VAL;

	zassert_equal(btsig_service_permits_characteristic(&bas, &level).status, BTSIG_OK);
	zassert_equal(btsig_service_permits_characteristic(&bas, &status).status, BTSIG_OK);
	zassert_equal(btsig_service_permits_characteristic(&bas, &co2).status, BTSIG_OUT_OF_RANGE);
}

ZTEST(battery_service, test_init_valid_battery)
{
	seed_hardware(80, false);

	int ret = ble_battery_service_init();

	zassert_equal(ret, 0, "Init must succeed");

	ret = ble_battery_service_on_connected();
	zassert_equal(ret, 0, "Connect handler must succeed");
	zassert_equal(ble_battery_service_get_level(), 80, "Level must be 80 after connect");
	zassert_false(ble_battery_service_is_charging(), "Must not be charging");
}

ZTEST(battery_service, test_init_deferred_when_hardware_not_ready)
{
	int ret = ble_battery_service_init();

	zassert_equal(ret, 0, "Deferred init must still return 0");
	zassert_equal(ble_battery_service_get_level(), 0,
		      "Unknown hardware must not invent a Battery Level");
	zassert_equal(battery_service_register_charging_callback_fake.call_count, 1,
		      "Charging callback must be registered on deferred init");
	zassert_not_null(battery_service_register_charging_callback_fake.arg0_val,
			 "Registered callback must not be NULL");
}

ZTEST(battery_service, test_gatt_table_exposes_level_and_status_without_cpf)
{
	const struct bt_uuid *service_uuid;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	zassert_not_null(bas_svc.attrs[0].user_data, "primary service value must be present");
	service_uuid = bas_svc.attrs[0].user_data;
	zassert_equal(service_uuid->type, BT_UUID_TYPE_16, "Battery Service UUID must be 16-bit");
	zassert_equal(BT_UUID_16(service_uuid)->val, BT_UUID_BAS_VAL,
		      "Battery Service UUID must be 0x180F");
	zassert_true(table_has_uuid16(BT_UUID_BAS_BATTERY_LEVEL_VAL),
		     "Battery Level must be on Battery Service");
	zassert_true(table_has_uuid16(BT_UUID_BAS_BATTERY_LEVEL_STATUS_VAL),
		     "Battery Level Status must be on Battery Service");
	zassert_true(table_has_uuid16(BT_UUID_GATT_CCC_VAL), "Notify requires CCC");
	zassert_false(table_has_uuid16(BT_UUID_GATT_CPF_VAL),
		      "one Battery Service instance omits Characteristic Presentation Format");
	zassert_false(table_has_uuid16(BT_UUID_ES_MEASUREMENT_VAL),
		      "Battery Service must not expose ESS descriptors");
	zassert_false(table_has_uuid16(BT_UUID_GATT_CO2CONC_VAL),
		      "CO2 must not be on Battery Service");
}

ZTEST(battery_service, test_read_battery_level_decodes_with_library)
{
	uint8_t buf[1] = {0};
	btsig_battery_level decoded = {0};
	ssize_t n;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(67, false);

	n = read_level(buf, sizeof(buf));
	zassert_equal(n, 1, "Battery Level must be one octet, got %zd", n);
	decode_level(buf, sizeof(buf), &decoded);
	zassert_equal(decoded.battery_level, 67U);
	zassert_true(decoded.battery_level <= 100U, "Battery Level must be in the YAML range");
}

ZTEST(battery_service, test_read_battery_level_status_decodes_with_library)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(67, true);

	n = read_bls(buf, sizeof(buf));
	zassert_true(n > 0, "Battery Level Status read must succeed, got %zd", n);
	decode_bls(buf, (size_t)n, &decoded);
	zassert_true((decoded.flags & BTSIG_BATTERY_LEVEL_STATUS_FLAGS_BATTERY_LEVEL_PRESENT) !=
		     0U);
	zassert_equal(decoded.battery_level, 67U);
	zassert_equal(decoded.battery_charge_state, BTSIG_BATTERY_CHARGE_STATE_CHARGING);
	zassert_equal(decoded.wired_external_power_source_connected,
		      BTSIG_WIRED_EXTERNAL_POWER_SOURCE_CONNECTED_YES);
	zassert_equal(decoded.flags_reserved, 0U, "Flags RFU bits must be zero");
	zassert_equal(decoded.power_state_reserved, 0U, "Power State RFU bit must be zero");
	zassert_equal(decoded.additional_status_reserved, 0U,
		      "Additional Status RFU bits must be zero");
}

ZTEST(battery_service, test_charge_level_thresholds)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");

	seed_hardware(80, false);
	zassert_equal(ble_battery_service_update_manual(80, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_GOOD,
		      "80%% must be GOOD");

	seed_hardware(50, false);
	zassert_equal(ble_battery_service_update_manual(50, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_LOW,
		      "50%% must be LOW");

	seed_hardware(10, false);
	zassert_equal(ble_battery_service_update_manual(10, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_CRITICAL,
		      "10%% must be CRITICAL");
}

ZTEST(battery_service, test_charge_level_threshold_boundaries)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");

	seed_hardware(76, false);
	zassert_equal(ble_battery_service_update_manual(76, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_GOOD,
		      "76%% must be GOOD");

	seed_hardware(75, false);
	zassert_equal(ble_battery_service_update_manual(75, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_LOW,
		      "75%% must be LOW");

	seed_hardware(26, false);
	zassert_equal(ble_battery_service_update_manual(26, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_LOW,
		      "26%% must be LOW");

	seed_hardware(25, false);
	zassert_equal(ble_battery_service_update_manual(25, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_CRITICAL,
		      "25%% must be CRITICAL");
}

ZTEST(battery_service, test_update_manual_rejects_level_above_100)
{
	int ret;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(50, false);
	zassert_equal(ble_battery_service_update_manual(50, false), 0);

	ret = ble_battery_service_update_manual(150, false);

	zassert_equal(ret, -ERANGE, "Reserved Battery Level values must be rejected, got %d", ret);
	zassert_equal(ble_battery_service_get_level(), 50,
		      "Out-of-range update must not clamp or overwrite the cached level");
}

ZTEST(battery_service, test_update_manual_deduplication)
{
	uint8_t first[1] = {0};
	uint8_t second[1] = {0};

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(70, false);
	zassert_equal(ble_battery_service_update_manual(70, false), 0);
	zassert_equal(read_level(first, sizeof(first)), 1);

	zassert_equal(ble_battery_service_update_manual(70, false), 0);
	zassert_equal(read_level(second, sizeof(second)), 1);
	zassert_equal(first[0], second[0],
		      "Duplicate update must keep the same encoded Battery Level");
}

ZTEST(battery_service, test_charging_state_transitions)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");

	seed_hardware(50, true);
	zassert_equal(ble_battery_service_update_manual(50, true), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_state, BTSIG_BATTERY_CHARGE_STATE_CHARGING,
		      "Charging must set state to CHARGING");
	zassert_equal(decoded.wired_external_power_source_connected,
		      BTSIG_WIRED_EXTERNAL_POWER_SOURCE_CONNECTED_YES,
		      "Charging must set wired power CONNECTED");

	seed_hardware(50, false);
	zassert_equal(ble_battery_service_update_manual(50, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_state, BTSIG_BATTERY_CHARGE_STATE_DISCHARGING_ACTIVE,
		      "Discharging through the device load must be DISCHARGING_ACTIVE");
	zassert_equal(decoded.wired_external_power_source_connected,
		      BTSIG_WIRED_EXTERNAL_POWER_SOURCE_CONNECTED_NO,
		      "Not charging must set wired power NOT_CONNECTED");
}

ZTEST(battery_service, test_discharging_active_at_critical_level)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(10, false);
	zassert_equal(ble_battery_service_update_manual(10, false), 0);
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.battery_charge_level, BTSIG_BATTERY_CHARGE_LEVEL_CRITICAL);
	zassert_equal(decoded.battery_charge_state, BTSIG_BATTERY_CHARGE_STATE_DISCHARGING_ACTIVE,
		      "Critical charge level is not Discharging Inactive");
}

ZTEST(battery_service, test_update_reads_hardware_and_encodes_level)
{
	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(42, true);

	int ret = ble_battery_service_update();

	zassert_equal(ret, 0, "Live update must succeed, got %d", ret);
	zassert_equal(ble_battery_service_get_level(), 42, "Cached level must match hardware");
	zassert_true(ble_battery_service_is_charging(), "Cached charging flag must match hardware");
}

ZTEST(battery_service, test_update_propagates_hardware_read_error)
{
	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(50, false);
	zassert_equal(ble_battery_service_update(), 0);

	battery_service_get_level_fake.return_val = -EIO;

	int ret = ble_battery_service_update();

	zassert_equal(ret, -EIO, "Update must propagate hardware read error, got %d", ret);
	zassert_equal(ble_battery_service_get_level(), 50,
		      "Failed hardware read must keep the last known level");
}

ZTEST(battery_service, test_init_does_not_require_hardware_level)
{
	int ret = ble_battery_service_init();

	zassert_equal(ret, 0, "Init must succeed, got %d", ret);
	zassert_equal(ble_battery_service_get_level(), 0,
		      "Init must not invent a Battery Level before a successful sample");
}

ZTEST(battery_service, test_charging_callback_updates_state)
{
	battery_charging_cb_t cb;

	seed_hardware(50, false);
	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	zassert_equal(ble_battery_service_on_connected(), 0, "connect prerequisite");

	cb = battery_service_register_charging_callback_fake.arg0_val;
	zassert_not_null(cb, "Charging callback must be registered during init");

	seed_hardware(51, true);
	cb(true);
	zassert_true(ble_battery_service_is_charging(),
		     "Cached charging flag must reflect the callback");

	seed_hardware(52, false);
	cb(false);
	zassert_false(ble_battery_service_is_charging(),
		      "Cached charging flag must clear when callback fires false");
}

ZTEST(battery_service, test_set_fault_encodes_additional_status)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;
	int ret;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(50, false);
	zassert_equal(ble_battery_service_update_manual(50, false), 0);

	ret = ble_battery_service_set_fault(true);
	zassert_equal(ret, 0, "set_fault(true) must succeed");
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_true((decoded.additional_status & BTSIG_ADDITIONAL_STATUS_BATTERY_FAULT) != 0U,
		     "set_fault(true) must set the Battery Fault bit");

	ret = ble_battery_service_set_fault(false);
	zassert_equal(ret, 0, "set_fault(false) must succeed");
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.additional_status & BTSIG_ADDITIONAL_STATUS_BATTERY_FAULT, 0U,
		      "set_fault(false) must clear the Battery Fault bit");
}

ZTEST(battery_service, test_set_service_required_encodes_additional_status)
{
	uint8_t buf[8] = {0};
	btsig_battery_level_status decoded = {0};
	ssize_t n;
	int ret;

	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(50, false);
	zassert_equal(ble_battery_service_update_manual(50, false), 0);

	ret = ble_battery_service_set_service_required(true);
	zassert_equal(ret, 0, "set_service_required(true) must succeed");
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.service_required, BTSIG_SERVICE_REQUIRED_TRUE_VALUE);

	ret = ble_battery_service_set_service_required(false);
	zassert_equal(ret, 0, "set_service_required(false) must succeed");
	n = read_bls(buf, sizeof(buf));
	decode_bls(buf, (size_t)n, &decoded);
	zassert_equal(decoded.service_required, BTSIG_SERVICE_REQUIRED_FALSE_VALUE);
}

ZTEST(battery_service, test_level_notify_also_notifies_status_when_subscribed)
{
	zassert_equal(ble_battery_service_init(), 0, "init prerequisite");
	seed_hardware(40, false);
	zassert_equal(ble_battery_service_update_manual(40, false), 0);

	zassert_equal(ble_battery_service_local_ccc(false, true), 0);
	zassert_equal(ble_battery_service_local_ccc(true, true), 0);

	seed_hardware(41, false);
	zassert_equal(ble_battery_service_update_manual(41, false), 0);
	zassert_true(bt_gatt_notify_cb_fake.call_count >= 2U,
		     "Battery Level notify plus supported BLS Battery Level field must notify "
		     "both characteristics, got %u",
		     bt_gatt_notify_cb_fake.call_count);
}
