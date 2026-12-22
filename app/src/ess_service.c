/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <errno.h>
#include <math.h>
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
#include <zephyr/sys/byteorder.h>

#include "btsig/descriptors/characteristic_user_description.h"
#include "btsig/descriptors/client_characteristic_configuration.h"
#include "btsig/descriptors/es_measurement.h"
#include "btsig/descriptors/es_trigger_setting.h"
#include "btsig/descriptors/valid_range.h"
#include "btsig/humidity.h"
#include "btsig/pressure.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/temperature.h"
#include "btsig/types/uuid.h"
#include "ble_advertiser.h"
#include "ess_encode.h"
#include "ess_service.h"
#include "sensor_manager.h"

LOG_MODULE_REGISTER(ess_service, CONFIG_LOG_DEFAULT_LEVEL);

#define ESS_TEMP_WIRE_LEN    2U
#define ESS_HUM_WIRE_LEN     2U
#define ESS_PRESS_WIRE_LEN   4U
#define ESS_MEAS_WIRE_LEN    11U
#define ESS_RANGE_U16_LEN    4U
#define ESS_RANGE_U32_LEN    8U
#define ESS_TRIGGER_WIRE_LEN 8U
#define ESS_CUD_WIRE_LEN     32U
#define ESS_CCC_WIRE_LEN     2U
#define ESS_CHAR_WIRE_MAX    4U

/* SIG allowed ranges for Temperature and Humidity. Pressure uses the LPS22HB
 * operating window; Pressure YAML defines no allowed range.
 */
#define ESS_TEMP_MIN_C    (-273.15f)
#define ESS_TEMP_MAX_C    327.67f
#define ESS_HUM_MIN_PCT   0.0f
#define ESS_HUM_MAX_PCT   100.0f
#define ESS_PRESS_MIN_KPA 26.0f
#define ESS_PRESS_MAX_KPA 126.0f
#define ESS_PRESS_MIN_PA  26000.0
#define ESS_PRESS_MAX_PA  126000.0

struct ess_sensor {
	uint8_t wire[ESS_CHAR_WIRE_MAX];
	uint8_t wire_len;
	uint8_t meas_wire[ESS_MEAS_WIRE_LEN];
	uint8_t meas_len;
	uint8_t range_wire[ESS_RANGE_U32_LEN];
	uint8_t range_len;
	uint8_t trigger_wire[ESS_TRIGGER_WIRE_LEN];
	uint8_t trigger_len;
	uint8_t cud_wire[ESS_CUD_WIRE_LEN];
	uint8_t cud_len;
	enum ess_trigger_condition condition;
	int32_t ref_val;
	bool notify_enabled;
	bool value_known;
};

static const float ess_log_press_kpa_to_hpa = 10.0f;

static struct ess_sensor temperature_sensor = {
	.condition = ESS_TRIGGER_VALUE_CHANGED,
};
static struct ess_sensor humidity_sensor = {
	.condition = ESS_TRIGGER_VALUE_CHANGED,
};
static struct ess_sensor pressure_sensor = {
	.condition = ESS_TRIGGER_VALUE_CHANGED,
};

static bool ess_initialized;

enum ess_char_attr_idx {
	ESS_ATTR_IDX_TEMPERATURE = 1,
	ESS_ATTR_IDX_HUMIDITY = 8,
	ESS_ATTR_IDX_PRESSURE = 15,
};

static btsig_uuid ess_uuid16(uint16_t value)
{
	btsig_uuid uuid = {
		.kind = BTSIG_UUID_KIND_16,
	};

	uuid.as.u16 = value;
	return uuid;
}

static bool ess_membership_permits(uint16_t characteristic_uuid)
{
	btsig_uuid service = ess_uuid16(BT_UUID_ESS_VAL);
	btsig_uuid characteristic = ess_uuid16(characteristic_uuid);
	btsig_error err = btsig_service_permits_characteristic(&service, &characteristic);

	return err.status == BTSIG_OK;
}

static ssize_t ess_att_error_from_errno(int err)
{
	if (err == -ERANGE) {
		return BT_GATT_ERR(BT_ATT_ERR_OUT_OF_RANGE);
	}

	return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
}

static bool ess_temperature_in_range(float temp_celsius)
{
	return isfinite(temp_celsius) && temp_celsius >= ESS_TEMP_MIN_C &&
	       temp_celsius <= ESS_TEMP_MAX_C;
}

static bool ess_humidity_in_range(float humidity_percent)
{
	return isfinite(humidity_percent) && humidity_percent >= ESS_HUM_MIN_PCT &&
	       humidity_percent <= ESS_HUM_MAX_PCT;
}

static bool ess_pressure_in_range(float pressure_kpa)
{
	return isfinite(pressure_kpa) && pressure_kpa >= ESS_PRESS_MIN_KPA &&
	       pressure_kpa <= ESS_PRESS_MAX_KPA;
}

static int encode_user_description(const char *text, struct ess_sensor *sensor)
{
	btsig_characteristic_user_description value = {0};
	btsig_error err;
	size_t written = 0;
	size_t len = strlen(text);

	if (len > sizeof(value.characteristic_user_description.data)) {
		return -EINVAL;
	}

	value.characteristic_user_description.size = (uint16_t)len;
	memcpy(value.characteristic_user_description.data, text, len);
	err = btsig_encode_characteristic_user_description(&value, sensor->cud_wire,
							   sizeof(sensor->cud_wire), &written);
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	sensor->cud_len = (uint8_t)written;
	return 0;
}

static int encode_es_measurement(struct ess_sensor *sensor)
{
	btsig_es_measurement value = {
		.flags = 0,
		.sampling_function = BTSIG_SAMPLING_FUNCTION_INSTANTANEOUS,
		.measurement_period = 0,
		.update_interval = 0,
		.application = BTSIG_APPLICATION_INDOOR,
		.measurement_uncertainty = 0.0,
	};
	btsig_error err;
	size_t written = 0;

	err = btsig_encode_sentinel_es_measurement(BTSIG_NOT_AVAILABLE, &value, sensor->meas_wire,
						   sizeof(sensor->meas_wire), &written);
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	sensor->meas_len = (uint8_t)written;
	return 0;
}

static int encode_valid_range(struct ess_sensor *sensor,
			      const btsig_characteristic_descriptor *attached, double lower,
			      double upper)
{
	btsig_context context = {
		.attached = attached,
	};
	btsig_valid_range value = {
		.lower_inclusive_value =
			{
				.kind = BTSIG_VALUE_DOUBLE,
				.as.real = lower,
			},
		.upper_inclusive_value =
			{
				.kind = BTSIG_VALUE_DOUBLE,
				.as.real = upper,
			},
	};
	btsig_error err;
	size_t written = 0;

	err = btsig_encode_valid_range(&value, &context, sensor->range_wire,
				       sizeof(sensor->range_wire), &written);
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	sensor->range_len = (uint8_t)written;
	return 0;
}

static int encode_trigger_setting(struct ess_sensor *sensor,
				  const btsig_characteristic_descriptor *attached)
{
	btsig_context context = {
		.attached = attached,
	};
	btsig_es_trigger_setting value = {
		.condition = (int32_t)sensor->condition,
	};
	btsig_error err;
	size_t written = 0;

	err = btsig_encode_es_trigger_setting(&value, &context, sensor->trigger_wire,
					      sizeof(sensor->trigger_wire), &written);
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	sensor->trigger_len = (uint8_t)written;
	return 0;
}

static int encode_static_descriptors(void)
{
	int ret;

	ret = encode_es_measurement(&temperature_sensor);
	if (ret != 0) {
		return ret;
	}
	ret = encode_es_measurement(&humidity_sensor);
	if (ret != 0) {
		return ret;
	}
	ret = encode_es_measurement(&pressure_sensor);
	if (ret != 0) {
		return ret;
	}

	ret = encode_valid_range(&temperature_sensor, btsig_characteristic_descriptor_temperature(),
				 (double)ESS_TEMP_MIN_C, (double)ESS_TEMP_MAX_C);
	if (ret != 0) {
		return ret;
	}
	ret = encode_valid_range(&humidity_sensor, btsig_characteristic_descriptor_humidity(),
				 (double)ESS_HUM_MIN_PCT, (double)ESS_HUM_MAX_PCT);
	if (ret != 0) {
		return ret;
	}
	ret = encode_valid_range(&pressure_sensor, btsig_characteristic_descriptor_pressure(),
				 ESS_PRESS_MIN_PA, ESS_PRESS_MAX_PA);
	if (ret != 0) {
		return ret;
	}

	ret = encode_trigger_setting(&temperature_sensor,
				     btsig_characteristic_descriptor_temperature());
	if (ret != 0) {
		return ret;
	}
	ret = encode_trigger_setting(&humidity_sensor, btsig_characteristic_descriptor_humidity());
	if (ret != 0) {
		return ret;
	}
	ret = encode_trigger_setting(&pressure_sensor, btsig_characteristic_descriptor_pressure());
	if (ret != 0) {
		return ret;
	}

	ret = encode_user_description("Temperature", &temperature_sensor);
	if (ret != 0) {
		return ret;
	}
	ret = encode_user_description("Humidity", &humidity_sensor);
	if (ret != 0) {
		return ret;
	}

	return encode_user_description("Pressure", &pressure_sensor);
}

static void store_wire(struct ess_sensor *sensor, const uint8_t *wire, size_t written, bool known)
{
	memcpy(sensor->wire, wire, written);
	sensor->wire_len = (uint8_t)written;
	sensor->value_known = known;
}

static int cache_temperature(float temp_celsius, bool failed)
{
	uint8_t wire[ESS_TEMP_WIRE_LEN];
	size_t written = 0;
	int ret;

	if (failed) {
		ret = ess_encode_temperature_not_known(wire, sizeof(wire), &written);
	} else {
		ret = ess_encode_temperature(temp_celsius, wire, sizeof(wire), &written);
	}
	if (ret != 0) {
		return ret;
	}

	store_wire(&temperature_sensor, wire, written, !failed);
	return 0;
}

static int cache_humidity(float humidity_percent, bool failed)
{
	uint8_t wire[ESS_HUM_WIRE_LEN];
	size_t written = 0;
	int ret;

	if (failed) {
		ret = ess_encode_humidity_not_known(wire, sizeof(wire), &written);
	} else {
		ret = ess_encode_humidity(humidity_percent, wire, sizeof(wire), &written);
	}
	if (ret != 0) {
		return ret;
	}

	store_wire(&humidity_sensor, wire, written, !failed);
	return 0;
}

static int cache_pressure(float pressure_kpa)
{
	uint8_t wire[ESS_PRESS_WIRE_LEN];
	size_t written = 0;
	int ret = ess_encode_pressure(pressure_kpa, wire, sizeof(wire), &written);

	if (ret != 0) {
		return ret;
	}

	store_wire(&pressure_sensor, wire, written, true);
	return 0;
}

static int32_t wire_as_i32(const struct ess_sensor *sensor)
{
	if (sensor->wire_len == ESS_PRESS_WIRE_LEN) {
		return (int32_t)sys_get_le32(sensor->wire);
	}
	if (sensor == &temperature_sensor) {
		return (int32_t)(int16_t)sys_get_le16(sensor->wire);
	}

	return (int32_t)sys_get_le16(sensor->wire);
}

static bool trigger_matches(const struct ess_sensor *sensor, const uint8_t *old_wire,
			    uint8_t old_len, bool old_known)
{
	int32_t old_val;
	int32_t new_val;

	if (sensor->wire_len == 0U) {
		return false;
	}

	new_val = wire_as_i32(sensor);
	if (!old_known || old_len == 0U) {
		return sensor->condition != ESS_TRIGGER_INACTIVE;
	}

	if (sensor->wire_len == ESS_PRESS_WIRE_LEN) {
		old_val = (int32_t)sys_get_le32(old_wire);
		return ess_should_notify_32(sensor->condition, old_val, new_val, sensor->ref_val);
	}

	old_val = (sensor == &temperature_sensor) ? (int32_t)(int16_t)sys_get_le16(old_wire)
						  : (int32_t)sys_get_le16(old_wire);
	return ess_should_notify_16(sensor->condition, (int16_t)old_val, (int16_t)new_val,
				    (int16_t)sensor->ref_val);
}

static bool notify_latest(struct ess_sensor *sensor, const struct bt_gatt_attr *chrc_attr,
			  const uint8_t *old_wire, uint8_t old_len, bool old_known)
{
	int ret;

	if (!trigger_matches(sensor, old_wire, old_len, old_known) || !sensor->notify_enabled) {
		return false;
	}

	ret = bt_gatt_notify(NULL, chrc_attr, sensor->wire, sensor->wire_len);
	if (ret) {
		LOG_WRN("Failed to send ESS notification: %d", ret);
	}

	return true;
}

static ssize_t read_cached_wire(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset, const struct ess_sensor *sensor)
{
	if (sensor->wire_len == 0U) {
		return ess_att_error_from_errno(-ENODATA);
	}

	return bt_gatt_attr_read(conn, attr, buf, len, offset, sensor->wire, sensor->wire_len);
}

static int refresh_temperature_humidity(bool reading_temperature)
{
	struct sensor_data fresh_data;
	int ret = sensor_manager_update_selective(SENSOR_TEMP_HUMIDITY);

	if (ret != 0) {
		LOG_WRN("Failed to trigger temp/humidity update: %d", ret);
		if (reading_temperature) {
			(void)cache_temperature(0.0f, true);
		} else {
			(void)cache_humidity(0.0f, true);
		}
		return 0;
	}

	ret = sensor_manager_get_data(&fresh_data);
	if (ret != 0) {
		LOG_WRN("Failed to fetch temp/humidity data: %d", ret);
		if (reading_temperature) {
			(void)cache_temperature(0.0f, true);
		} else {
			(void)cache_humidity(0.0f, true);
		}
		return 0;
	}

	if (SENSOR_DATA_IS_VALID(&fresh_data, SENSOR_TEMPERATURE) &&
	    ess_temperature_in_range(fresh_data.temperature)) {
		ret = cache_temperature(fresh_data.temperature, false);
		if (ret != 0 && reading_temperature) {
			return ret;
		}
	} else if (SENSOR_DATA_IS_VALID(&fresh_data, SENSOR_TEMPERATURE) &&
		   isfinite(fresh_data.temperature) && reading_temperature) {
		LOG_ERR("Temperature %.2f out of range", (double)fresh_data.temperature);
		return -ERANGE;
	} else {
		(void)cache_temperature(fresh_data.temperature, true);
	}

	if (SENSOR_DATA_IS_VALID(&fresh_data, SENSOR_HUMIDITY) &&
	    ess_humidity_in_range(fresh_data.humidity)) {
		ret = cache_humidity(fresh_data.humidity, false);
		if (ret != 0 && !reading_temperature) {
			return ret;
		}
	} else if (SENSOR_DATA_IS_VALID(&fresh_data, SENSOR_HUMIDITY) &&
		   isfinite(fresh_data.humidity) && !reading_temperature) {
		LOG_ERR("Humidity %.2f out of range", (double)fresh_data.humidity);
		return -ERANGE;
	} else {
		(void)cache_humidity(fresh_data.humidity, true);
	}

	LOG_DBG("Fresh temp/humidity update: T=%.2f°C, H=%.1f%%", (double)fresh_data.temperature,
		(double)fresh_data.humidity);
	return 0;
}

static ssize_t read_temperature(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset)
{
	int ret = refresh_temperature_humidity(true);

	if (ret != 0) {
		return ess_att_error_from_errno(ret);
	}

	return read_cached_wire(conn, attr, buf, len, offset, &temperature_sensor);
}

static ssize_t read_humidity(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			     uint16_t len, uint16_t offset)
{
	int ret = refresh_temperature_humidity(false);

	if (ret != 0) {
		return ess_att_error_from_errno(ret);
	}

	return read_cached_wire(conn, attr, buf, len, offset, &humidity_sensor);
}

static ssize_t read_pressure(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			     uint16_t len, uint16_t offset)
{
	struct sensor_data fresh_data;
	int ret = sensor_manager_update_selective(SENSOR_PRESSURE);

	if (ret != 0) {
		LOG_WRN("Failed to trigger pressure update: %d", ret);
		pressure_sensor.value_known = false;
		pressure_sensor.wire_len = 0;
		return ess_att_error_from_errno(ret);
	}

	ret = sensor_manager_get_data(&fresh_data);
	if (ret != 0 || !SENSOR_DATA_IS_VALID(&fresh_data, SENSOR_PRESSURE)) {
		LOG_WRN("Failed to fetch valid pressure data: %d", ret);
		pressure_sensor.value_known = false;
		pressure_sensor.wire_len = 0;
		return ess_att_error_from_errno(ret != 0 ? ret : -ENODATA);
	}

	if (!ess_pressure_in_range(fresh_data.pressure)) {
		LOG_ERR("Pressure %.3f kPa out of range", (double)fresh_data.pressure);
		pressure_sensor.value_known = false;
		pressure_sensor.wire_len = 0;
		return ess_att_error_from_errno(-ERANGE);
	}

	ret = cache_pressure(fresh_data.pressure);
	if (ret != 0) {
		pressure_sensor.value_known = false;
		pressure_sensor.wire_len = 0;
		return ess_att_error_from_errno(ret);
	}

	LOG_DBG("Fresh pressure update: P=%.3f kPa", (double)fresh_data.pressure);
	return read_cached_wire(conn, attr, buf, len, offset, &pressure_sensor);
}

static ssize_t read_descriptor_bytes(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				     void *buf, uint16_t len, uint16_t offset, const uint8_t *wire,
				     uint8_t wire_len)
{
	return bt_gatt_attr_read(conn, attr, buf, len, offset, wire, wire_len);
}

static ssize_t read_es_measurement(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				   uint16_t len, uint16_t offset)
{
	const struct ess_sensor *sensor = attr->user_data;

	return read_descriptor_bytes(conn, attr, buf, len, offset, sensor->meas_wire,
				     sensor->meas_len);
}

static ssize_t read_valid_range(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset)
{
	const struct ess_sensor *sensor = attr->user_data;

	return read_descriptor_bytes(conn, attr, buf, len, offset, sensor->range_wire,
				     sensor->range_len);
}

static ssize_t read_trigger_setting(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				    void *buf, uint16_t len, uint16_t offset)
{
	const struct ess_sensor *sensor = attr->user_data;
	btsig_es_trigger_setting decoded = {0};
	btsig_context context;
	btsig_bytes input = {
		.data = sensor->trigger_wire,
		.size = sensor->trigger_len,
	};
	btsig_error err;

	if (sensor == &temperature_sensor) {
		context.attached = btsig_characteristic_descriptor_temperature();
	} else if (sensor == &humidity_sensor) {
		context.attached = btsig_characteristic_descriptor_humidity();
	} else {
		context.attached = btsig_characteristic_descriptor_pressure();
	}

	err = btsig_decode_es_trigger_setting(input, &context, &decoded);
	if (err.status != BTSIG_OK) {
		return ess_att_error_from_errno(-EINVAL);
	}

	return read_descriptor_bytes(conn, attr, buf, len, offset, sensor->trigger_wire,
				     sensor->trigger_len);
}

static ssize_t read_user_description(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				     void *buf, uint16_t len, uint16_t offset)
{
	const struct ess_sensor *sensor = attr->user_data;

	return read_descriptor_bytes(conn, attr, buf, len, offset, sensor->cud_wire,
				     sensor->cud_len);
}

static bool ccc_notify_enabled(uint16_t zephyr_ccc_value)
{
	btsig_client_characteristic_configuration encoded = {0};
	btsig_client_characteristic_configuration decoded = {0};
	uint8_t wire[ESS_CCC_WIRE_LEN];
	size_t written = 0;
	btsig_bytes input;
	btsig_error err;

	if (zephyr_ccc_value == BT_GATT_CCC_NOTIFY) {
		encoded.characteristic_configuration_bits =
			BTSIG_CHARACTERISTIC_CONFIGURATION_BITS_NOTIFICATION;
	}

	err = btsig_encode_client_characteristic_configuration(&encoded, wire, sizeof(wire),
							       &written);
	if (err.status != BTSIG_OK || written != ESS_CCC_WIRE_LEN) {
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

static void temp_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	temperature_sensor.notify_enabled = ccc_notify_enabled(value);
	LOG_INF("Temperature notifications %s",
		temperature_sensor.notify_enabled ? "enabled" : "disabled");
}

static void humidity_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	humidity_sensor.notify_enabled = ccc_notify_enabled(value);
	LOG_INF("Humidity notifications %s",
		humidity_sensor.notify_enabled ? "enabled" : "disabled");
}

static void pressure_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	pressure_sensor.notify_enabled = ccc_notify_enabled(value);
	LOG_INF("Pressure notifications %s",
		pressure_sensor.notify_enabled ? "enabled" : "disabled");
}

BT_GATT_SERVICE_DEFINE(
	ess_svc, BT_GATT_PRIMARY_SERVICE(BT_UUID_ESS),

	BT_GATT_CHARACTERISTIC(BT_UUID_TEMPERATURE, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ, read_temperature, NULL, NULL),
	BT_GATT_DESCRIPTOR(BT_UUID_ES_MEASUREMENT, BT_GATT_PERM_READ, read_es_measurement, NULL,
			   &temperature_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_GATT_CUD, BT_GATT_PERM_READ, read_user_description, NULL,
			   &temperature_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_VALID_RANGE, BT_GATT_PERM_READ, read_valid_range, NULL,
			   &temperature_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_ES_TRIGGER_SETTING, BT_GATT_PERM_READ, read_trigger_setting,
			   NULL, &temperature_sensor),
	BT_GATT_CCC(temp_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

	BT_GATT_CHARACTERISTIC(BT_UUID_HUMIDITY, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ, read_humidity, NULL, NULL),
	BT_GATT_DESCRIPTOR(BT_UUID_ES_MEASUREMENT, BT_GATT_PERM_READ, read_es_measurement, NULL,
			   &humidity_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_GATT_CUD, BT_GATT_PERM_READ, read_user_description, NULL,
			   &humidity_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_VALID_RANGE, BT_GATT_PERM_READ, read_valid_range, NULL,
			   &humidity_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_ES_TRIGGER_SETTING, BT_GATT_PERM_READ, read_trigger_setting,
			   NULL, &humidity_sensor),
	BT_GATT_CCC(humidity_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

	BT_GATT_CHARACTERISTIC(BT_UUID_PRESSURE, BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
			       BT_GATT_PERM_READ, read_pressure, NULL, NULL),
	BT_GATT_DESCRIPTOR(BT_UUID_ES_MEASUREMENT, BT_GATT_PERM_READ, read_es_measurement, NULL,
			   &pressure_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_GATT_CUD, BT_GATT_PERM_READ, read_user_description, NULL,
			   &pressure_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_VALID_RANGE, BT_GATT_PERM_READ, read_valid_range, NULL,
			   &pressure_sensor),
	BT_GATT_DESCRIPTOR(BT_UUID_ES_TRIGGER_SETTING, BT_GATT_PERM_READ, read_trigger_setting,
			   NULL, &pressure_sensor),
	BT_GATT_CCC(pressure_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE), );

static void sensor_data_callback(const struct sensor_data *data)
{
	if (ess_initialized && data) {
		ess_service_update(data);
	}
}

int ess_service_init(void)
{
	int ret;

	LOG_INF("Initializing Environmental Sensing Service");

	if (!ess_membership_permits(BT_UUID_TEMPERATURE_VAL) ||
	    !ess_membership_permits(BT_UUID_HUMIDITY_VAL) ||
	    !ess_membership_permits(BT_UUID_PRESSURE_VAL)) {
		LOG_ERR("ESS membership helper rejected Temperature, Humidity, or Pressure");
		return -ENOTSUP;
	}

	if (ess_membership_permits(BT_UUID_GATT_CO2CONC_VAL) ||
	    ess_membership_permits(BT_UUID_GATT_VOCCONC_VAL)) {
		LOG_ERR("CO2 or VOC membership on ESS is unexpected for this port");
		return -ENOTSUP;
	}

	ret = encode_static_descriptors();
	if (ret != 0) {
		LOG_ERR("Failed to encode ESS descriptors: %d", ret);
		return ret;
	}

	ess_initialized = true;

	ret = sensor_manager_register_callback(sensor_data_callback);
	if (ret) {
		LOG_WRN("Failed to register sensor callback: %d", ret);
	} else {
		LOG_DBG("ESS registered for automatic sensor data updates");
	}

	LOG_INF("ESS initialized with 3 characteristics: Temperature, Humidity, Pressure");
	return 0;
}

int ess_service_update(const struct sensor_data *data)
{
	uint8_t old_wire[ESS_CHAR_WIRE_MAX];
	uint8_t old_len;
	bool old_known;
	bool notification_pending = false;
	int ret;

	if (!ess_initialized) {
		LOG_ERR("ESS service not initialized");
		return -ENODEV;
	}

	if (!data) {
		LOG_ERR("Invalid sensor data");
		return -EINVAL;
	}

	LOG_DBG("Updating ESS with sensor data");

	old_len = temperature_sensor.wire_len;
	old_known = temperature_sensor.value_known;
	memcpy(old_wire, temperature_sensor.wire, old_len);
	if ((data->valid_mask & SENSOR_TEMPERATURE) != 0 &&
	    ess_temperature_in_range(data->temperature)) {
		ret = cache_temperature(data->temperature, false);
		if (ret != 0) {
			return ret;
		}
	} else if ((data->valid_mask & SENSOR_TEMPERATURE) != 0 && isfinite(data->temperature) &&
		   !ess_temperature_in_range(data->temperature)) {
		LOG_ERR("Temperature %.2f out of range", (double)data->temperature);
		return -ERANGE;
	} else {
		ret = cache_temperature(data->temperature, true);
		if (ret != 0) {
			return ret;
		}
	}
	notification_pending |=
		notify_latest(&temperature_sensor, &ess_svc.attrs[ESS_ATTR_IDX_TEMPERATURE + 1],
			      old_wire, old_len, old_known);

	old_len = humidity_sensor.wire_len;
	old_known = humidity_sensor.value_known;
	memcpy(old_wire, humidity_sensor.wire, old_len);
	if ((data->valid_mask & SENSOR_HUMIDITY) != 0 && ess_humidity_in_range(data->humidity)) {
		ret = cache_humidity(data->humidity, false);
		if (ret != 0) {
			return ret;
		}
	} else if ((data->valid_mask & SENSOR_HUMIDITY) != 0 && isfinite(data->humidity) &&
		   !ess_humidity_in_range(data->humidity)) {
		LOG_ERR("Humidity %.2f out of range", (double)data->humidity);
		return -ERANGE;
	} else {
		ret = cache_humidity(data->humidity, true);
		if (ret != 0) {
			return ret;
		}
	}
	notification_pending |=
		notify_latest(&humidity_sensor, &ess_svc.attrs[ESS_ATTR_IDX_HUMIDITY + 1], old_wire,
			      old_len, old_known);

	old_len = pressure_sensor.wire_len;
	old_known = pressure_sensor.value_known;
	memcpy(old_wire, pressure_sensor.wire, old_len);
	if ((data->valid_mask & SENSOR_PRESSURE) != 0) {
		if (!ess_pressure_in_range(data->pressure)) {
			pressure_sensor.value_known = false;
			LOG_ERR("Pressure %.3f kPa out of range", (double)data->pressure);
			return -ERANGE;
		}
		ret = cache_pressure(data->pressure);
		if (ret != 0) {
			return ret;
		}
		notification_pending |=
			notify_latest(&pressure_sensor, &ess_svc.attrs[ESS_ATTR_IDX_PRESSURE + 1],
				      old_wire, old_len, old_known);
	} else {
		pressure_sensor.value_known = false;
	}

	if (notification_pending) {
		ble_advertiser_on_ess_notification_pending();
	}

	LOG_INF("ESS updated: T=%.2f°C, H=%.1f%%, P=%.3fkPa(%.2fhPa)", (double)data->temperature,
		(double)data->humidity, (double)data->pressure,
		(double)(data->pressure * ess_log_press_kpa_to_hpa));
	return 0;
}

int ess_service_get_temperature(void)
{
	return temperature_sensor.value_known ? wire_as_i32(&temperature_sensor) : -ENODATA;
}

int ess_service_get_humidity(void)
{
	return humidity_sensor.value_known ? wire_as_i32(&humidity_sensor) : -ENODATA;
}

int ess_service_get_pressure(void)
{
	return pressure_sensor.value_known ? wire_as_i32(&pressure_sensor) : -ENODATA;
}

static const uint8_t ess_value_attr_idx[ESS_CHAR_COUNT] = {
	[ESS_CHAR_TEMPERATURE] = ESS_ATTR_IDX_TEMPERATURE + 1,
	[ESS_CHAR_HUMIDITY] = ESS_ATTR_IDX_HUMIDITY + 1,
	[ESS_CHAR_PRESSURE] = ESS_ATTR_IDX_PRESSURE + 1,
};

static struct ess_sensor *ess_sensor_from_id(enum ess_char_id id)
{
	switch (id) {
	case ESS_CHAR_TEMPERATURE:
		return &temperature_sensor;
	case ESS_CHAR_HUMIDITY:
		return &humidity_sensor;
	case ESS_CHAR_PRESSURE:
		return &pressure_sensor;
	default:
		return NULL;
	}
}

ssize_t ess_service_local_read(enum ess_char_id id, void *buf, uint16_t len)
{
	const struct bt_gatt_attr *attr;

	if (id >= ESS_CHAR_COUNT || buf == NULL) {
		return -EINVAL;
	}

	attr = &ess_svc.attrs[ess_value_attr_idx[id]];
	if (attr->read == NULL) {
		return -ENOTSUP;
	}

	return attr->read(NULL, attr, buf, len, 0);
}

int ess_service_local_ccc(enum ess_char_id id, bool notify)
{
	uint16_t value = notify ? BT_GATT_CCC_NOTIFY : 0;

	switch (id) {
	case ESS_CHAR_TEMPERATURE:
		temp_ccc_cfg_changed(NULL, value);
		return 0;
	case ESS_CHAR_HUMIDITY:
		humidity_ccc_cfg_changed(NULL, value);
		return 0;
	case ESS_CHAR_PRESSURE:
		pressure_ccc_cfg_changed(NULL, value);
		return 0;
	default:
		return -EINVAL;
	}
}

int ess_service_get_char_status(enum ess_char_id id, struct ess_char_status *out)
{
	const struct ess_sensor *sensor;

	if (out == NULL) {
		return -EINVAL;
	}

	sensor = ess_sensor_from_id(id);
	if (sensor == NULL) {
		return -EINVAL;
	}

	out->value = (sensor->wire_len > 0U) ? wire_as_i32(sensor) : 0;
	out->notify_enabled = sensor->notify_enabled;
	out->value_known = sensor->value_known;
	return 0;
}
