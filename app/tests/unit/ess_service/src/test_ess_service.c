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
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "bt_gatt.h"
#include "btsig/descriptors/characteristic_user_description.h"
#include "btsig/descriptors/es_measurement.h"
#include "btsig/descriptors/es_trigger_setting.h"
#include "btsig/descriptors/valid_range.h"
#include "btsig/humidity.h"
#include "btsig/pressure.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/temperature.h"
#include "btsig/types/uuid.h"
#include "ess_service.h"
#include "sensor_manager.h"
#include "sensor_manager_mock.h"

LOG_MODULE_REGISTER(test_ess_service, CONFIG_LOG_DEFAULT_LEVEL);

extern const struct bt_gatt_service_static ess_svc;

#define ESS_VAL_TEMPERATURE 2
#define ESS_VAL_HUMIDITY    9
#define ESS_VAL_PRESSURE    16
#define ESS_DESC_TEMP_MEAS  3
#define ESS_DESC_TEMP_CUD   4
#define ESS_DESC_TEMP_RANGE 5
#define ESS_DESC_TEMP_TRIG  6

static uint8_t last_value_buf[32];
static uint16_t last_value_len;
static struct sensor_data fake_sensor_snapshot;
static int fake_sensor_get_data_ret;

static ssize_t capture_attr_read(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				 uint16_t buf_len, uint16_t offset, const void *value,
				 uint16_t value_len)
{
	ARG_UNUSED(conn);
	ARG_UNUSED(attr);
	ARG_UNUSED(offset);

	last_value_len = MIN(value_len, (uint16_t)sizeof(last_value_buf));
	if (value != NULL) {
		memcpy(last_value_buf, value, last_value_len);
	}
	if (buf != NULL && value != NULL) {
		uint16_t copy_len = MIN(buf_len, value_len);
		memcpy(buf, value, copy_len);
	}
	return (ssize_t)value_len;
}

static int copy_sensor_snapshot(struct sensor_data *data)
{
	if (fake_sensor_get_data_ret != 0) {
		return fake_sensor_get_data_ret;
	}

	if (data != NULL) {
		*data = fake_sensor_snapshot;
	}

	return 0;
}

static void before_each(void *f)
{
	ARG_UNUSED(f);
	BT_GATT_FFF_FAKES_LIST(RESET_FAKE);
	SENSOR_MANAGER_FFF_FAKES_LIST(RESET_FAKE);
	bt_gatt_attr_read_fake.custom_fake = capture_attr_read;
	sensor_manager_get_data_fake.custom_fake = copy_sensor_snapshot;
	memset(last_value_buf, 0, sizeof(last_value_buf));
	last_value_len = 0;
	memset(&fake_sensor_snapshot, 0, sizeof(fake_sensor_snapshot));
	fake_sensor_get_data_ret = 0;
}

static bool table_has_uuid16(uint16_t uuid)
{
	size_t i;

	for (i = 0; i < ess_svc.attr_count; i++) {
		if (ess_svc.attrs[i].uuid != NULL &&
		    ess_svc.attrs[i].uuid->type == BT_UUID_TYPE_16 &&
		    BT_UUID_16(ess_svc.attrs[i].uuid)->val == uuid) {
			return true;
		}
	}

	return false;
}

ZTEST_SUITE(ess_service, NULL, NULL, before_each, NULL, NULL);

ZTEST(ess_service, test_a_update_returns_enodev_before_init)
{
	struct sensor_data data = {.valid_mask = SENSOR_TEMPERATURE};
	int ret = ess_service_update(&data);

	zassert_equal(ret, -ENODEV, "Expected -ENODEV before init, got %d", ret);
}

ZTEST(ess_service, test_init_registers_sensor_callback)
{
	int ret = ess_service_init();

	zassert_equal(ret, 0, "init must succeed, got %d", ret);
	zassert_true(sensor_manager_register_callback_fake.call_count >= 1,
		     "init must register a sensor-manager callback");
	zassert_not_null(sensor_manager_register_callback_fake.arg0_val,
			 "registered callback must be non-NULL");
}

ZTEST(ess_service, test_gatt_table_omits_co2_and_voc)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");
	zassert_true(table_has_uuid16(BT_UUID_TEMPERATURE_VAL), "Temperature must be on ESS");
	zassert_true(table_has_uuid16(BT_UUID_HUMIDITY_VAL), "Humidity must be on ESS");
	zassert_true(table_has_uuid16(BT_UUID_PRESSURE_VAL), "Pressure must be on ESS");
	zassert_true(table_has_uuid16(BT_UUID_ES_TRIGGER_SETTING_VAL),
		     "notified ESS characteristics must expose ES Trigger Setting");
	zassert_false(table_has_uuid16(BT_UUID_GATT_CO2CONC_VAL), "CO2 must not be on ESS");
	zassert_false(table_has_uuid16(BT_UUID_GATT_VOCCONC_VAL), "VOC must not be on ESS");
	zassert_false(table_has_uuid16(BT_UUID_ES_CONFIGURATION_VAL),
		      "one ES Trigger Setting keeps ES Configuration off");
}

ZTEST(ess_service, test_membership_rejects_co2_and_voc_on_ess)
{
	btsig_uuid ess = {.kind = BTSIG_UUID_KIND_16};
	btsig_uuid co2 = {.kind = BTSIG_UUID_KIND_16};
	btsig_uuid voc = {.kind = BTSIG_UUID_KIND_16};

	ess.as.u16 = BT_UUID_ESS_VAL;
	co2.as.u16 = BT_UUID_GATT_CO2CONC_VAL;
	voc.as.u16 = BT_UUID_GATT_VOCCONC_VAL;

	zassert_equal(btsig_service_permits_characteristic(&ess, &co2).status, BTSIG_OUT_OF_RANGE);
	zassert_equal(btsig_service_permits_characteristic(&ess, &voc).status, BTSIG_OUT_OF_RANGE);
}

ZTEST(ess_service, test_getters_return_enodata_until_first_valid_update)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	zassert_equal(ess_service_get_temperature(), -ENODATA,
		      "temperature must not expose a fabricated startup value");
	zassert_equal(ess_service_get_humidity(), -ENODATA,
		      "humidity must not expose a fabricated startup value");
	zassert_equal(ess_service_get_pressure(), -ENODATA,
		      "pressure must not expose a fabricated startup value");
}

ZTEST(ess_service, test_update_null_data_returns_einval)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	int ret = ess_service_update(NULL);

	zassert_equal(ret, -EINVAL, "Expected -EINVAL for NULL data, got %d", ret);
}

ZTEST(ess_service, test_update_temperature_propagates_to_getter)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	struct sensor_data data = {
		.valid_mask = SENSOR_TEMPERATURE,
		.temperature = 21.50f,
	};
	int ret = ess_service_update(&data);

	zassert_equal(ret, 0, "update must succeed");
	zassert_equal(ess_service_get_temperature(), 2150,
		      "temperature getter must reflect encoded update, got %d",
		      ess_service_get_temperature());
}

ZTEST(ess_service, test_update_humidity_propagates_to_getter)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	struct sensor_data data = {
		.valid_mask = SENSOR_HUMIDITY,
		.humidity = 42.0f,
	};
	zassert_equal(ess_service_update(&data), 0, "update must succeed");
	zassert_equal(ess_service_get_humidity(), 4200, "humidity getter mismatch, got %d",
		      ess_service_get_humidity());
}

ZTEST(ess_service, test_update_pressure_propagates_to_getter)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	struct sensor_data data = {
		.valid_mask = SENSOR_PRESSURE,
		.pressure = 101.325f,
	};
	zassert_equal(ess_service_update(&data), 0, "update must succeed");

	int p = ess_service_get_pressure();
	zassert_within(p, 1013250, 5, "pressure getter %d not within tolerance", p);
}

ZTEST(ess_service, test_failed_temperature_update_encodes_not_known)
{
	uint8_t buf[2] = {0};
	btsig_temperature decoded = {0};
	btsig_bytes input;
	const struct bt_gatt_attr *attr;

	zassert_equal(ess_service_init(), 0, "init prerequisite");

	struct sensor_data data = {
		.valid_mask = 0,
	};
	zassert_equal(ess_service_update(&data), 0, "failed temperature is encoded, not rejected");

	sensor_manager_update_selective_fake.return_val = 0;
	fake_sensor_snapshot.valid_mask = 0;
	attr = &ess_svc.attrs[ESS_VAL_TEMPERATURE];
	zassert_equal(attr->read(NULL, attr, buf, sizeof(buf), 0), (ssize_t)sizeof(buf));

	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_temperature(input, NULL, &decoded).status, BTSIG_NOT_KNOWN);
}

ZTEST(ess_service, test_failed_pressure_read_does_not_invent_sentinel)
{
	const struct bt_gatt_attr *attr;
	uint8_t buf[4] = {0};
	ssize_t n;

	zassert_equal(ess_service_init(), 0, "init prerequisite");
	sensor_manager_update_selective_fake.return_val = 0;
	fake_sensor_snapshot.valid_mask = 0;

	attr = &ess_svc.attrs[ESS_VAL_PRESSURE];
	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_true(n < 0, "failed pressure read must not invent a not-known sentinel, got %zd",
		     n);
}

ZTEST(ess_service, test_update_no_notify_when_ccc_not_subscribed)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");
	zassert_equal(ess_service_local_ccc(ESS_CHAR_TEMPERATURE, false), 0);
	zassert_equal(ess_service_local_ccc(ESS_CHAR_HUMIDITY, false), 0);
	zassert_equal(ess_service_local_ccc(ESS_CHAR_PRESSURE, false), 0);

	struct sensor_data data = {
		.valid_mask = SENSOR_TEMPERATURE | SENSOR_HUMIDITY | SENSOR_PRESSURE,
		.temperature = 22.0f,
		.humidity = 55.0f,
		.pressure = 101.0f,
	};
	zassert_equal(ess_service_update(&data), 0, "update must succeed");
	zassert_equal(bt_gatt_notify_cb_fake.call_count, 0,
		      "no notifications expected without CCC subscribe, got %u",
		      bt_gatt_notify_cb_fake.call_count);
}

ZTEST(ess_service, test_read_temperature_triggers_temp_humidity_fetch)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");
	sensor_manager_update_selective_fake.return_val = 0;
	fake_sensor_snapshot.temperature = 19.75f;
	fake_sensor_snapshot.humidity = 33.0f;
	fake_sensor_snapshot.valid_mask = SENSOR_TEMP_HUMIDITY;

	const struct bt_gatt_attr *attr = &ess_svc.attrs[ESS_VAL_TEMPERATURE];
	uint8_t buf[2] = {0};
	btsig_temperature decoded = {0};
	btsig_bytes input;
	ssize_t n;

	zassert_not_null(attr->read, "temperature value attr must have read cb");
	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, (ssize_t)sizeof(uint16_t), "expected 2-byte read, got %zd", n);

	zassert_equal(sensor_manager_update_selective_fake.call_count, 1,
		      "must trigger one selective update");
	zassert_equal(sensor_manager_update_selective_fake.arg0_val,
		      (enum sensor_select)SENSOR_TEMP_HUMIDITY,
		      "must request TEMP+HUMIDITY together");

	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_temperature(input, NULL, &decoded).status, BTSIG_OK);
	zassert_within(decoded.temperature, 19.75, 0.001, "decoded temperature");
}

ZTEST(ess_service, test_read_pressure_triggers_pressure_fetch)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");
	sensor_manager_update_selective_fake.return_val = 0;
	fake_sensor_snapshot.pressure = 100.0f;
	fake_sensor_snapshot.valid_mask = SENSOR_PRESSURE;

	const struct bt_gatt_attr *attr = &ess_svc.attrs[ESS_VAL_PRESSURE];
	uint8_t buf[4] = {0};
	btsig_pressure decoded = {0};
	btsig_bytes input;
	ssize_t n;

	zassert_not_null(attr->read, "pressure value attr must have read cb");
	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, (ssize_t)sizeof(uint32_t), "expected 4-byte read, got %zd", n);

	zassert_equal(sensor_manager_update_selective_fake.call_count, 1,
		      "must trigger one selective update");
	zassert_equal(sensor_manager_update_selective_fake.arg0_val,
		      (enum sensor_select)SENSOR_PRESSURE, "must request PRESSURE only");

	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_pressure(input, NULL, &decoded).status, BTSIG_OK);
	zassert_within(decoded.pressure, 100000.0, 1.0, "100 kPa is 100000 Pa");
}

ZTEST(ess_service, test_read_es_measurement_decodes_with_library)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	const struct bt_gatt_attr *attr = &ess_svc.attrs[ESS_DESC_TEMP_MEAS];
	uint8_t buf[16] = {0};
	btsig_es_measurement decoded = {0};
	btsig_bytes input;
	ssize_t n;

	zassert_not_null(attr->read, "ES Measurement descriptor must have read cb");
	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, 11, "ES Measurement descriptor must be 11 bytes, got %zd", n);

	input.data = buf;
	input.size = (size_t)n;
	zassert_equal(btsig_decode_es_measurement(input, NULL, &decoded).status,
		      BTSIG_NOT_AVAILABLE);
	zassert_equal(buf[0], 0, "flags LSO RFU bits must be 0");
	zassert_equal(buf[1], 0, "flags MSO RFU bits must be 0");
	zassert_equal(buf[10], 0xFF, "uncertainty not-available sentinel must be 0xFF");
}

ZTEST(ess_service, test_read_valid_range_decodes_with_library)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	const struct bt_gatt_attr *attr = &ess_svc.attrs[ESS_DESC_TEMP_RANGE];
	uint8_t buf[8] = {0};
	btsig_valid_range decoded = {0};
	btsig_context context = {
		.attached = btsig_characteristic_descriptor_temperature(),
	};
	btsig_bytes input;
	ssize_t n;

	zassert_not_null(attr->read, "valid range descriptor must have read cb");
	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, 4, "temperature valid range must be 4 bytes, got %zd", n);

	input.data = buf;
	input.size = (size_t)n;
	zassert_equal(btsig_decode_valid_range(input, &context, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.lower_inclusive_value.kind, BTSIG_VALUE_DOUBLE);
	zassert_within(decoded.lower_inclusive_value.as.real, -273.15, 0.001, "lower");
	zassert_within(decoded.upper_inclusive_value.as.real, 327.67, 0.001, "upper");
}

ZTEST(ess_service, test_read_trigger_setting_decodes_value_changed)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	const struct bt_gatt_attr *attr = &ess_svc.attrs[ESS_DESC_TEMP_TRIG];
	uint8_t buf[8] = {0};
	btsig_es_trigger_setting decoded = {0};
	btsig_context context = {
		.attached = btsig_characteristic_descriptor_temperature(),
	};
	btsig_bytes input;
	ssize_t n;

	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, 1, "value-changed trigger is one octet, got %zd", n);

	input.data = buf;
	input.size = (size_t)n;
	zassert_equal(btsig_decode_es_trigger_setting(input, &context, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.condition, BTSIG_CONDITION_VALUE_CHANGED);
}

ZTEST(ess_service, test_read_user_description_decodes_with_library)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");

	const struct bt_gatt_attr *attr = &ess_svc.attrs[ESS_DESC_TEMP_CUD];
	uint8_t buf[32] = {0};
	btsig_characteristic_user_description decoded = {0};
	btsig_bytes input;
	ssize_t n;

	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_true(n > 0, "CUD read must succeed, got %zd", n);

	input.data = buf;
	input.size = (size_t)n;
	zassert_equal(btsig_decode_characteristic_user_description(input, NULL, &decoded).status,
		      BTSIG_OK);
	zassert_equal(decoded.characteristic_user_description.size, 11);
	zassert_mem_equal(decoded.characteristic_user_description.data, "Temperature", 11);
}

ZTEST(ess_service, test_local_read_temperature_matches_attr_walk)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");
	sensor_manager_update_selective_fake.return_val = 0;
	fake_sensor_snapshot.temperature = 19.75f;
	fake_sensor_snapshot.humidity = 33.0f;
	fake_sensor_snapshot.valid_mask = SENSOR_TEMP_HUMIDITY;

	uint8_t buf[2] = {0};
	btsig_temperature decoded = {0};
	btsig_bytes input;
	ssize_t n = ess_service_local_read(ESS_CHAR_TEMPERATURE, buf, sizeof(buf));

	zassert_equal(n, (ssize_t)sizeof(uint16_t), "expected 2-byte read, got %zd", n);
	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_temperature(input, NULL, &decoded).status, BTSIG_OK);
	zassert_within(decoded.temperature, 19.75, 0.001, "decoded temperature");
}

ZTEST(ess_service, test_local_read_rejects_bad_id)
{
	uint8_t buf[2];

	zassert_equal(ess_service_local_read(ESS_CHAR_COUNT, buf, sizeof(buf)), -EINVAL);
	zassert_equal(ess_service_local_read(ESS_CHAR_TEMPERATURE, NULL, 2), -EINVAL);
}

ZTEST(ess_service, test_local_ccc_enables_notify_on_update)
{
	zassert_equal(ess_service_init(), 0, "init prerequisite");
	zassert_equal(ess_service_local_ccc(ESS_CHAR_TEMPERATURE, true), 0);

	struct ess_char_status st;
	zassert_equal(ess_service_get_char_status(ESS_CHAR_TEMPERATURE, &st), 0);
	zassert_true(st.notify_enabled, "CCC on must set notify_enabled");

	struct sensor_data data = {
		.valid_mask = SENSOR_TEMPERATURE,
		.temperature = 22.0f,
	};
	zassert_equal(ess_service_update(&data), 0, "update must succeed");
	zassert_true(bt_gatt_notify_cb_fake.call_count >= 1U,
		     "CCC-enabled update must attempt notify, got %u",
		     bt_gatt_notify_cb_fake.call_count);

	zassert_equal(ess_service_local_ccc(ESS_CHAR_TEMPERATURE, false), 0);
	zassert_equal(ess_service_get_char_status(ESS_CHAR_TEMPERATURE, &st), 0);
	zassert_false(st.notify_enabled, "CCC off must clear notify_enabled");
}

void ble_advertiser_on_ess_notification_pending(void)
{
}
