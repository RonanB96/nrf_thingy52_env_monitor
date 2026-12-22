/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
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
#include "btsig/co2_concentration.h"
#include "btsig/descriptors/characteristic_user_description.h"
#include "btsig/descriptors/valid_range.h"
#include "btsig/voc_concentration.h"
#include "sensor_manager.h"
#include "sensor_manager_mock.h"
#include "vendor_aq_service.h"

LOG_MODULE_REGISTER(test_vendor_aq_service, CONFIG_LOG_DEFAULT_LEVEL);

extern const struct bt_gatt_service_static vendor_aq_svc;

#define VENDOR_AQ_VAL_CO2        2
#define VENDOR_AQ_DESC_CO2_CUD   3
#define VENDOR_AQ_DESC_CO2_RANGE 4
#define VENDOR_AQ_VAL_VOC        7
#define VENDOR_AQ_DESC_VOC_RANGE 9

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

	for (i = 0; i < vendor_aq_svc.attr_count; i++) {
		if (vendor_aq_svc.attrs[i].uuid != NULL &&
		    vendor_aq_svc.attrs[i].uuid->type == BT_UUID_TYPE_16 &&
		    BT_UUID_16(vendor_aq_svc.attrs[i].uuid)->val == uuid) {
			return true;
		}
	}

	return false;
}

ZTEST_SUITE(vendor_aq_service, NULL, NULL, before_each, NULL, NULL);

ZTEST(vendor_aq_service, test_a_update_returns_enodev_before_init)
{
	struct sensor_data data = {.valid_mask = SENSOR_AIR_QUALITY};
	int ret = vendor_aq_service_update(&data);

	zassert_equal(ret, -ENODEV, "Expected -ENODEV before init, got %d", ret);
}

ZTEST(vendor_aq_service, test_init_succeeds)
{
	zassert_equal(vendor_aq_service_init(), 0, "init must succeed");
}

ZTEST(vendor_aq_service, test_gatt_table_exposes_co2_voc_without_ess_descriptors)
{
	const struct bt_uuid *service_uuid;

	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");
	zassert_not_null(vendor_aq_svc.attrs[0].user_data, "primary service value must be present");
	service_uuid = vendor_aq_svc.attrs[0].user_data;
	zassert_equal(service_uuid->type, BT_UUID_TYPE_128, "vendor service UUID must be 128-bit");
	zassert_true(table_has_uuid16(BT_UUID_GATT_CO2CONC_VAL),
		     "CO2 must be on the vendor service");
	zassert_true(table_has_uuid16(BT_UUID_GATT_VOCCONC_VAL),
		     "VOC must be on the vendor service");
	zassert_true(table_has_uuid16(BT_UUID_GATT_CUD_VAL), "optional CUD may be exposed");
	zassert_true(table_has_uuid16(BT_UUID_VALID_RANGE_VAL),
		     "optional Valid Range may be exposed");
	zassert_false(table_has_uuid16(BT_UUID_ES_MEASUREMENT_VAL),
		      "vendor service must not expose ES Measurement");
	zassert_false(table_has_uuid16(BT_UUID_ES_TRIGGER_SETTING_VAL),
		      "vendor service must not expose ES Trigger Setting");
	zassert_false(table_has_uuid16(BT_UUID_ES_CONFIGURATION_VAL),
		      "vendor service must not expose ES Configuration");
	zassert_false(table_has_uuid16(BT_UUID_ESS_VAL), "vendor service is not ESS");
}

ZTEST(vendor_aq_service, test_failed_air_quality_encodes_not_known)
{
	uint8_t buf[2] = {0};
	btsig_co2_concentration co2 = {0};
	btsig_voc_concentration voc = {0};
	btsig_bytes input;
	const struct bt_gatt_attr *attr;

	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");

	struct sensor_data data = {
		.valid_mask = 0,
	};
	zassert_equal(vendor_aq_service_update(&data), 0, "failed AQ is encoded, not rejected");

	sensor_manager_get_data_fake.custom_fake = copy_sensor_snapshot;
	fake_sensor_snapshot.valid_mask = 0;
	attr = &vendor_aq_svc.attrs[VENDOR_AQ_VAL_CO2];
	zassert_equal(attr->read(NULL, attr, buf, sizeof(buf), 0), (ssize_t)sizeof(buf));
	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_co2_concentration(input, NULL, &co2).status, BTSIG_NOT_KNOWN);

	attr = &vendor_aq_svc.attrs[VENDOR_AQ_VAL_VOC];
	zassert_equal(attr->read(NULL, attr, buf, sizeof(buf), 0), (ssize_t)sizeof(buf));
	zassert_equal(btsig_decode_voc_concentration(input, NULL, &voc).status, BTSIG_NOT_KNOWN);
}

ZTEST(vendor_aq_service, test_read_co2_decodes_with_library)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");
	fake_sensor_snapshot.eco2 = 612U;
	fake_sensor_snapshot.tvoc = 31U;
	fake_sensor_snapshot.valid_mask = SENSOR_AIR_QUALITY;

	const struct bt_gatt_attr *attr = &vendor_aq_svc.attrs[VENDOR_AQ_VAL_CO2];
	uint8_t buf[2] = {0};
	btsig_co2_concentration decoded = {0};
	btsig_bytes input;
	ssize_t n;

	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, (ssize_t)sizeof(uint16_t), "expected 2-byte read, got %zd", n);
	zassert_equal(sensor_manager_update_air_quality_for_ble_fake.call_count, 1,
		      "CO2 read must refresh air quality");

	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_co2_concentration(input, NULL, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.co2_concentration, 612U);
}

ZTEST(vendor_aq_service, test_read_voc_decodes_with_library)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");
	fake_sensor_snapshot.eco2 = 612U;
	fake_sensor_snapshot.tvoc = 31U;
	fake_sensor_snapshot.valid_mask = SENSOR_AIR_QUALITY;

	const struct bt_gatt_attr *attr = &vendor_aq_svc.attrs[VENDOR_AQ_VAL_VOC];
	uint8_t buf[2] = {0};
	btsig_voc_concentration decoded = {0};
	btsig_bytes input;
	ssize_t n;

	n = attr->read(NULL, attr, buf, sizeof(buf), 0);
	zassert_equal(n, (ssize_t)sizeof(uint16_t), "expected 2-byte read, got %zd", n);

	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_voc_concentration(input, NULL, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.voc_concentration, 31U);
}

ZTEST(vendor_aq_service, test_read_valid_range_is_four_bytes)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");

	const struct bt_gatt_attr *co2_attr = &vendor_aq_svc.attrs[VENDOR_AQ_DESC_CO2_RANGE];
	const struct bt_gatt_attr *voc_attr = &vendor_aq_svc.attrs[VENDOR_AQ_DESC_VOC_RANGE];
	uint8_t buf[8] = {0};
	btsig_valid_range decoded = {0};
	btsig_context co2_context = {
		.attached = btsig_characteristic_descriptor_co2_concentration(),
	};
	btsig_context voc_context = {
		.attached = btsig_characteristic_descriptor_voc_concentration(),
	};
	btsig_bytes input;
	ssize_t n;

	n = co2_attr->read(NULL, co2_attr, buf, sizeof(buf), 0);
	zassert_equal(n, 4, "CO2 Valid Range must be 4 bytes, got %zd", n);
	input.data = buf;
	input.size = (size_t)n;
	zassert_equal(btsig_decode_valid_range(input, &co2_context, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.lower_inclusive_value.kind, BTSIG_VALUE_UINT16);
	zassert_equal(decoded.lower_inclusive_value.as.unsigned16, 0U);
	zassert_equal(decoded.upper_inclusive_value.as.unsigned16, 65533U);

	n = voc_attr->read(NULL, voc_attr, buf, sizeof(buf), 0);
	zassert_equal(n, 4, "VOC Valid Range must be 4 bytes, got %zd", n);
	input.size = (size_t)n;
	zassert_equal(btsig_decode_valid_range(input, &voc_context, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.lower_inclusive_value.as.unsigned16, 0U);
	zassert_equal(decoded.upper_inclusive_value.as.unsigned16, 65533U);
}

ZTEST(vendor_aq_service, test_read_user_description_decodes_with_library)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");

	const struct bt_gatt_attr *attr = &vendor_aq_svc.attrs[VENDOR_AQ_DESC_CO2_CUD];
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
	zassert_equal(decoded.characteristic_user_description.size, 17);
	zassert_mem_equal(decoded.characteristic_user_description.data, "CO2 Concentration", 17);
}

ZTEST(vendor_aq_service, test_local_read_matches_attr_walk)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");
	fake_sensor_snapshot.eco2 = 700U;
	fake_sensor_snapshot.tvoc = 40U;
	fake_sensor_snapshot.valid_mask = SENSOR_AIR_QUALITY;

	uint8_t buf[2] = {0};
	btsig_co2_concentration decoded = {0};
	btsig_bytes input;
	ssize_t n = vendor_aq_service_local_read(VENDOR_AQ_CHAR_CO2, buf, sizeof(buf));

	zassert_equal(n, (ssize_t)sizeof(uint16_t), "expected 2-byte read, got %zd", n);
	input.data = buf;
	input.size = sizeof(buf);
	zassert_equal(btsig_decode_co2_concentration(input, NULL, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.co2_concentration, 700U);
}

ZTEST(vendor_aq_service, test_local_read_rejects_bad_id)
{
	uint8_t buf[2];

	zassert_equal(vendor_aq_service_local_read(VENDOR_AQ_CHAR_COUNT, buf, sizeof(buf)),
		      -EINVAL);
	zassert_equal(vendor_aq_service_local_read(VENDOR_AQ_CHAR_CO2, NULL, 2), -EINVAL);
}

ZTEST(vendor_aq_service, test_local_ccc_enables_notify_on_update)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");
	zassert_equal(vendor_aq_service_local_ccc(VENDOR_AQ_CHAR_CO2, true), 0);

	struct vendor_aq_char_status st;
	zassert_equal(vendor_aq_service_get_char_status(VENDOR_AQ_CHAR_CO2, &st), 0);
	zassert_true(st.notify_enabled, "CCC on must set notify_enabled");

	struct sensor_data data = {
		.valid_mask = SENSOR_AIR_QUALITY,
		.eco2 = 800U,
		.tvoc = 20U,
	};
	zassert_equal(vendor_aq_service_update(&data), 0, "update must succeed");
	zassert_true(bt_gatt_notify_cb_fake.call_count >= 1U,
		     "CCC-enabled update must attempt notify, got %u",
		     bt_gatt_notify_cb_fake.call_count);

	zassert_equal(vendor_aq_service_local_ccc(VENDOR_AQ_CHAR_CO2, false), 0);
	zassert_equal(vendor_aq_service_get_char_status(VENDOR_AQ_CHAR_CO2, &st), 0);
	zassert_false(st.notify_enabled, "CCC off must clear notify_enabled");
}

ZTEST(vendor_aq_service, test_update_no_notify_when_ccc_not_subscribed)
{
	zassert_equal(vendor_aq_service_init(), 0, "init prerequisite");
	zassert_equal(vendor_aq_service_local_ccc(VENDOR_AQ_CHAR_CO2, false), 0);
	zassert_equal(vendor_aq_service_local_ccc(VENDOR_AQ_CHAR_VOC, false), 0);

	struct sensor_data data = {
		.valid_mask = SENSOR_AIR_QUALITY,
		.eco2 = 500U,
		.tvoc = 10U,
	};
	zassert_equal(vendor_aq_service_update(&data), 0, "update must succeed");
	zassert_equal(bt_gatt_notify_cb_fake.call_count, 0,
		      "no notifications expected without CCC subscribe, got %u",
		      bt_gatt_notify_cb_fake.call_count);
}
