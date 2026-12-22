/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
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
#include <zephyr/sys/byteorder.h>

#include "btsig/co2_concentration.h"
#include "btsig/descriptors/characteristic_user_description.h"
#include "btsig/descriptors/client_characteristic_configuration.h"
#include "btsig/descriptors/valid_range.h"
#include "btsig/voc_concentration.h"
#include "sensor_manager.h"
#include "vendor_aq_encode.h"
#include "vendor_aq_service.h"

LOG_MODULE_REGISTER(vendor_aq_service, CONFIG_LOG_DEFAULT_LEVEL);

#define VENDOR_AQ_CHAR_WIRE_LEN  2U
#define VENDOR_AQ_RANGE_WIRE_LEN 4U
#define VENDOR_AQ_CUD_WIRE_LEN   32U
#define VENDOR_AQ_CCC_WIRE_LEN   2U

/* GSS allowed range for CO2 Concentration and VOC Concentration. */
static const uint16_t VENDOR_AQ_RANGE_MIN = 0U;
static const uint16_t VENDOR_AQ_RANGE_MAX = 65533U;

#define BT_UUID_VENDOR_AQ_SERVICE                                                                  \
	BT_UUID_DECLARE_128(BT_UUID_128_ENCODE(                                                    \
		BT_UUID_VENDOR_AQ_SERVICE_VAL_W32, BT_UUID_VENDOR_AQ_SERVICE_VAL_W1,               \
		BT_UUID_VENDOR_AQ_SERVICE_VAL_W2, BT_UUID_VENDOR_AQ_SERVICE_VAL_W3,                \
		BT_UUID_VENDOR_AQ_SERVICE_VAL_W48))

struct vendor_aq_sensor {
	uint8_t wire[VENDOR_AQ_CHAR_WIRE_LEN];
	uint8_t wire_len;
	uint8_t range_wire[VENDOR_AQ_RANGE_WIRE_LEN];
	uint8_t range_len;
	uint8_t cud_wire[VENDOR_AQ_CUD_WIRE_LEN];
	uint8_t cud_len;
	bool notify_enabled;
	bool value_known;
};

static struct vendor_aq_sensor co2_sensor;
static struct vendor_aq_sensor voc_sensor;
static bool vendor_aq_initialized;

enum vendor_aq_attr_idx {
	VENDOR_AQ_ATTR_IDX_CO2 = 1,
	VENDOR_AQ_ATTR_IDX_VOC = 6,
};

static ssize_t vendor_aq_att_error_from_errno(int err)
{
	if (err == -ERANGE) {
		return BT_GATT_ERR(BT_ATT_ERR_OUT_OF_RANGE);
	}

	return BT_GATT_ERR(BT_ATT_ERR_VALUE_NOT_ALLOWED);
}

static int encode_user_description(const char *text, struct vendor_aq_sensor *sensor)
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

static int encode_valid_range(struct vendor_aq_sensor *sensor,
			      const btsig_characteristic_descriptor *attached)
{
	btsig_context context = {
		.attached = attached,
	};
	btsig_valid_range value = {
		.lower_inclusive_value =
			{
				.kind = BTSIG_VALUE_UINT16,
				.as.unsigned16 = VENDOR_AQ_RANGE_MIN,
			},
		.upper_inclusive_value =
			{
				.kind = BTSIG_VALUE_UINT16,
				.as.unsigned16 = VENDOR_AQ_RANGE_MAX,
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

static int encode_static_descriptors(void)
{
	int ret;

	ret = encode_valid_range(&co2_sensor, btsig_characteristic_descriptor_co2_concentration());
	if (ret != 0) {
		return ret;
	}
	ret = encode_valid_range(&voc_sensor, btsig_characteristic_descriptor_voc_concentration());
	if (ret != 0) {
		return ret;
	}

	ret = encode_user_description("CO2 Concentration", &co2_sensor);
	if (ret != 0) {
		return ret;
	}

	return encode_user_description("VOC Concentration", &voc_sensor);
}

static void store_wire(struct vendor_aq_sensor *sensor, const uint8_t *wire, size_t written,
		       bool known)
{
	memcpy(sensor->wire, wire, written);
	sensor->wire_len = (uint8_t)written;
	sensor->value_known = known;
}

static int cache_co2(uint16_t ppm, bool failed)
{
	uint8_t wire[VENDOR_AQ_CHAR_WIRE_LEN];
	size_t written = 0;
	int ret;

	if (failed) {
		ret = vendor_aq_encode_co2_not_known(wire, sizeof(wire), &written);
	} else {
		ret = vendor_aq_encode_co2(ppm, wire, sizeof(wire), &written);
	}
	if (ret != 0) {
		return ret;
	}

	store_wire(&co2_sensor, wire, written, !failed);
	return 0;
}

static int cache_voc(uint16_t ppb, bool failed)
{
	uint8_t wire[VENDOR_AQ_CHAR_WIRE_LEN];
	size_t written = 0;
	int ret;

	if (failed) {
		ret = vendor_aq_encode_voc_not_known(wire, sizeof(wire), &written);
	} else {
		ret = vendor_aq_encode_voc(ppb, wire, sizeof(wire), &written);
	}
	if (ret != 0) {
		return ret;
	}

	store_wire(&voc_sensor, wire, written, !failed);
	return 0;
}

static bool air_quality_valid(const struct sensor_data *data)
{
	return data != NULL && SENSOR_DATA_IS_VALID(data, SENSOR_AIR_QUALITY);
}

static int cache_from_sensor_data(const struct sensor_data *data)
{
	bool valid = air_quality_valid(data);
	int ret;

	ret = cache_co2(valid ? data->eco2 : 0U, !valid);
	if (ret != 0) {
		return ret;
	}

	return cache_voc(valid ? data->tvoc : 0U, !valid);
}

static void notify_latest(struct vendor_aq_sensor *sensor, const struct bt_gatt_attr *chrc_attr,
			  const uint8_t *old_wire, uint8_t old_len)
{
	int ret;

	if (!sensor->notify_enabled || sensor->wire_len == 0U) {
		return;
	}
	if (old_len == sensor->wire_len && memcmp(old_wire, sensor->wire, sensor->wire_len) == 0) {
		return;
	}

	ret = bt_gatt_notify(NULL, chrc_attr, sensor->wire, sensor->wire_len);
	if (ret) {
		LOG_WRN("Failed to send vendor air-quality notification: %d", ret);
	}
}

static ssize_t read_cached_wire(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset,
				const struct vendor_aq_sensor *sensor)
{
	if (sensor->wire_len == 0U) {
		return vendor_aq_att_error_from_errno(-ENODATA);
	}

	return bt_gatt_attr_read(conn, attr, buf, len, offset, sensor->wire, sensor->wire_len);
}

static int refresh_air_quality(void)
{
	struct sensor_data fresh_data;
	int ret;

	sensor_manager_update_air_quality_for_ble();
	ret = sensor_manager_get_data(&fresh_data);
	if (ret != 0) {
		LOG_WRN("Failed to fetch air-quality data: %d", ret);
		return cache_from_sensor_data(NULL);
	}

	return cache_from_sensor_data(&fresh_data);
}

static ssize_t read_co2(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			uint16_t len, uint16_t offset)
{
	int ret = refresh_air_quality();

	if (ret != 0) {
		return vendor_aq_att_error_from_errno(ret);
	}

	return read_cached_wire(conn, attr, buf, len, offset, &co2_sensor);
}

static ssize_t read_voc(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
			uint16_t len, uint16_t offset)
{
	int ret = refresh_air_quality();

	if (ret != 0) {
		return vendor_aq_att_error_from_errno(ret);
	}

	return read_cached_wire(conn, attr, buf, len, offset, &voc_sensor);
}

static ssize_t read_descriptor_bytes(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				     void *buf, uint16_t len, uint16_t offset, const uint8_t *wire,
				     uint8_t wire_len)
{
	return bt_gatt_attr_read(conn, attr, buf, len, offset, wire, wire_len);
}

static ssize_t read_valid_range(struct bt_conn *conn, const struct bt_gatt_attr *attr, void *buf,
				uint16_t len, uint16_t offset)
{
	const struct vendor_aq_sensor *sensor = attr->user_data;
	btsig_valid_range decoded = {0};
	btsig_context context;
	btsig_bytes input = {
		.data = sensor->range_wire,
		.size = sensor->range_len,
	};
	btsig_error err;

	if (sensor == &co2_sensor) {
		context.attached = btsig_characteristic_descriptor_co2_concentration();
	} else {
		context.attached = btsig_characteristic_descriptor_voc_concentration();
	}

	err = btsig_decode_valid_range(input, &context, &decoded);
	if (err.status != BTSIG_OK) {
		return vendor_aq_att_error_from_errno(-EINVAL);
	}

	return read_descriptor_bytes(conn, attr, buf, len, offset, sensor->range_wire,
				     sensor->range_len);
}

static ssize_t read_user_description(struct bt_conn *conn, const struct bt_gatt_attr *attr,
				     void *buf, uint16_t len, uint16_t offset)
{
	const struct vendor_aq_sensor *sensor = attr->user_data;

	return read_descriptor_bytes(conn, attr, buf, len, offset, sensor->cud_wire,
				     sensor->cud_len);
}

static bool ccc_notify_enabled(uint16_t zephyr_ccc_value)
{
	btsig_client_characteristic_configuration encoded = {0};
	btsig_client_characteristic_configuration decoded = {0};
	uint8_t wire[VENDOR_AQ_CCC_WIRE_LEN];
	size_t written = 0;
	btsig_bytes input;
	btsig_error err;

	if (zephyr_ccc_value == BT_GATT_CCC_NOTIFY) {
		encoded.characteristic_configuration_bits =
			BTSIG_CHARACTERISTIC_CONFIGURATION_BITS_NOTIFICATION;
	}

	err = btsig_encode_client_characteristic_configuration(&encoded, wire, sizeof(wire),
							       &written);
	if (err.status != BTSIG_OK || written != VENDOR_AQ_CCC_WIRE_LEN) {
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

static void co2_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	co2_sensor.notify_enabled = ccc_notify_enabled(value);
	LOG_INF("CO2 notifications %s", co2_sensor.notify_enabled ? "enabled" : "disabled");
}

static void voc_ccc_cfg_changed(const struct bt_gatt_attr *attr, uint16_t value)
{
	(void)attr;
	voc_sensor.notify_enabled = ccc_notify_enabled(value);
	LOG_INF("VOC notifications %s", voc_sensor.notify_enabled ? "enabled" : "disabled");
}

BT_GATT_SERVICE_DEFINE(vendor_aq_svc, BT_GATT_PRIMARY_SERVICE(BT_UUID_VENDOR_AQ_SERVICE),

		       BT_GATT_CHARACTERISTIC(BT_UUID_GATT_CO2CONC,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
					      BT_GATT_PERM_READ, read_co2, NULL, NULL),
		       BT_GATT_DESCRIPTOR(BT_UUID_GATT_CUD, BT_GATT_PERM_READ,
					  read_user_description, NULL, &co2_sensor),
		       BT_GATT_DESCRIPTOR(BT_UUID_VALID_RANGE, BT_GATT_PERM_READ, read_valid_range,
					  NULL, &co2_sensor),
		       BT_GATT_CCC(co2_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE),

		       BT_GATT_CHARACTERISTIC(BT_UUID_GATT_VOCCONC,
					      BT_GATT_CHRC_READ | BT_GATT_CHRC_NOTIFY,
					      BT_GATT_PERM_READ, read_voc, NULL, NULL),
		       BT_GATT_DESCRIPTOR(BT_UUID_GATT_CUD, BT_GATT_PERM_READ,
					  read_user_description, NULL, &voc_sensor),
		       BT_GATT_DESCRIPTOR(BT_UUID_VALID_RANGE, BT_GATT_PERM_READ, read_valid_range,
					  NULL, &voc_sensor),
		       BT_GATT_CCC(voc_ccc_cfg_changed, BT_GATT_PERM_READ | BT_GATT_PERM_WRITE), );

int vendor_aq_service_init(void)
{
	int ret;

	LOG_INF("Initializing vendor air-quality GATT service");

	ret = encode_static_descriptors();
	if (ret != 0) {
		LOG_ERR("Failed to encode vendor air-quality descriptors: %d", ret);
		return ret;
	}

	ret = cache_co2(0U, true);
	if (ret != 0) {
		return ret;
	}
	ret = cache_voc(0U, true);
	if (ret != 0) {
		return ret;
	}

	vendor_aq_initialized = true;
	LOG_INF("Vendor air-quality service initialized with CO2 and VOC");
	return 0;
}

int vendor_aq_service_update(const struct sensor_data *data)
{
	uint8_t old_co2[VENDOR_AQ_CHAR_WIRE_LEN];
	uint8_t old_voc[VENDOR_AQ_CHAR_WIRE_LEN];
	uint8_t old_co2_len;
	uint8_t old_voc_len;
	int ret;

	if (!vendor_aq_initialized) {
		LOG_ERR("Vendor air-quality service not initialized");
		return -ENODEV;
	}

	if (!data) {
		LOG_ERR("Invalid sensor data");
		return -EINVAL;
	}

	old_co2_len = co2_sensor.wire_len;
	old_voc_len = voc_sensor.wire_len;
	memcpy(old_co2, co2_sensor.wire, old_co2_len);
	memcpy(old_voc, voc_sensor.wire, old_voc_len);

	ret = cache_from_sensor_data(data);
	if (ret != 0) {
		return ret;
	}

	notify_latest(&co2_sensor, &vendor_aq_svc.attrs[VENDOR_AQ_ATTR_IDX_CO2 + 1], old_co2,
		      old_co2_len);
	notify_latest(&voc_sensor, &vendor_aq_svc.attrs[VENDOR_AQ_ATTR_IDX_VOC + 1], old_voc,
		      old_voc_len);

	LOG_INF("Vendor air-quality updated: CO2=%s VOC=%s",
		co2_sensor.value_known ? "known" : "not known",
		voc_sensor.value_known ? "known" : "not known");
	return 0;
}

static const uint8_t vendor_aq_value_attr_idx[VENDOR_AQ_CHAR_COUNT] = {
	[VENDOR_AQ_CHAR_CO2] = VENDOR_AQ_ATTR_IDX_CO2 + 1,
	[VENDOR_AQ_CHAR_VOC] = VENDOR_AQ_ATTR_IDX_VOC + 1,
};

static struct vendor_aq_sensor *vendor_aq_sensor_from_id(enum vendor_aq_char_id id)
{
	switch (id) {
	case VENDOR_AQ_CHAR_CO2:
		return &co2_sensor;
	case VENDOR_AQ_CHAR_VOC:
		return &voc_sensor;
	default:
		return NULL;
	}
}

ssize_t vendor_aq_service_local_read(enum vendor_aq_char_id id, void *buf, uint16_t len)
{
	const struct bt_gatt_attr *attr;

	if (id >= VENDOR_AQ_CHAR_COUNT || buf == NULL) {
		return -EINVAL;
	}

	attr = &vendor_aq_svc.attrs[vendor_aq_value_attr_idx[id]];
	if (attr->read == NULL) {
		return -ENOTSUP;
	}

	return attr->read(NULL, attr, buf, len, 0);
}

int vendor_aq_service_local_ccc(enum vendor_aq_char_id id, bool notify)
{
	uint16_t value = notify ? BT_GATT_CCC_NOTIFY : 0;

	switch (id) {
	case VENDOR_AQ_CHAR_CO2:
		co2_ccc_cfg_changed(NULL, value);
		return 0;
	case VENDOR_AQ_CHAR_VOC:
		voc_ccc_cfg_changed(NULL, value);
		return 0;
	default:
		return -EINVAL;
	}
}

int vendor_aq_service_get_char_status(enum vendor_aq_char_id id, struct vendor_aq_char_status *out)
{
	const struct vendor_aq_sensor *sensor;

	if (out == NULL) {
		return -EINVAL;
	}

	sensor = vendor_aq_sensor_from_id(id);
	if (sensor == NULL) {
		return -EINVAL;
	}

	out->value = (sensor->wire_len > 0U) ? sys_get_le16(sensor->wire) : 0U;
	out->notify_enabled = sensor->notify_enabled;
	out->value_known = sensor->value_known;
	return 0;
}
