/*
 * Copyright (c) 2026 Eaton
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * Unit test for app/src/ble_advertiser.c.
 *
 * Drives the public API against FFF fakes for bt_enable / bt_le_adv_*
 * and hwinfo_get_device_id. The default bt_enable fake invokes the
 * production module's ready callback synchronously so ble_advertiser_start
 * can take the bt_ready_sem without timing out.
 *
 * Advertising and scan-response payloads are reconstructed from the bt_data
 * arrays passed to Zephyr, then parsed with btsig_ad_parse_payload.
 */

#include <string.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/ztest.h>
#include <errno.h>

#include "ble_advertiser.h"
#include "btsig/ad/ad_types.h"
#include "btsig/ad/appearance.h"
#include "btsig/ad/complete_list_of_16_bit_service_or_service_class_uuids.h"
#include "btsig/ad/complete_local_name.h"
#include "btsig/ad/flags.h"
#include "btsig/ad/service_data_16_bit_uuid.h"
#include "btsig/advertising/parsed.h"
#include "btsig/service_data/environmental_sensing_service_data.h"
#include "mock_ble.h"

#define TEST_AD_ENTRY_CAPACITY   8U
#define TEST_AD_SCRATCH_SIZE     4096U
#define TEST_FLAGS_RFU_MASK      0xE0U
#define TEST_INDEX_RECENT_A      0x0004U
#define TEST_INDEX_RECENT_B      0x0001U
#define TEST_INDEX_RECENT_C      0x0002U
#define TEST_INDEX_CURRENT       0x0003U
#define TEST_INDEX_FRESH         0x00AAU
#define TEST_OLD_FALLBACK_TRIES  8U
#define TEST_COLLISION_DRAWS     (TEST_OLD_FALLBACK_TRIES + 1U)
#define TEST_HISTORY_UPDATES     3U
#define TEST_RAND_SEQ_CAPACITY   32U

static struct ble_sensor_data fake_sensor_data = {
	.temperature = 2050,
	.humidity = 4500,
	.pressure = 10130,
	.eco2 = 420,
	.tvoc = 5,
	.battery_level = 87,
	.battery_charging = 0,
};

struct parsed_ad {
	bool have_flags;
	bool have_name;
	bool have_uuids;
	bool have_appearance;
	bool have_service_data;
	bool have_ess_uuid;
	uint8_t flags_octet;
	uint16_t appearance;
	uint16_t change_index;
	char name[32];
};

static void test_setup(void *fixture)
{
	ARG_UNUSED(fixture);
	mock_ble_reset();
}

static void capture_payloads(bool from_update, uint8_t *ad, size_t *ad_len, uint8_t *sd,
			     size_t *sd_len)
{
	if (from_update) {
		*ad_len = mock_ble_serialise_bt_data(bt_le_adv_update_data_fake.arg0_val,
						     bt_le_adv_update_data_fake.arg1_val, ad,
						     MOCK_BLE_MAX_AD_OCTETS);
		*sd_len = mock_ble_serialise_bt_data(bt_le_adv_update_data_fake.arg2_val,
						     bt_le_adv_update_data_fake.arg3_val, sd,
						     MOCK_BLE_MAX_AD_OCTETS);
		return;
	}

	*ad_len = mock_ble_serialise_bt_data(bt_le_adv_start_fake.arg1_val,
					     bt_le_adv_start_fake.arg2_val, ad,
					     MOCK_BLE_MAX_AD_OCTETS);
	*sd_len = mock_ble_serialise_bt_data(bt_le_adv_start_fake.arg3_val,
					     bt_le_adv_start_fake.arg4_val, sd,
					     MOCK_BLE_MAX_AD_OCTETS);
}

static void parse_one_payload(const uint8_t *payload, size_t payload_len, struct parsed_ad *out)
{
	btsig_ad_decoded_entry entries[TEST_AD_ENTRY_CAPACITY];
	uint8_t scratch[TEST_AD_SCRATCH_SIZE];
	size_t entry_count = 0;
	btsig_bytes bytes = {
		.data = payload,
		.size = payload_len,
	};
	btsig_error err;
	size_t i;

	if (payload_len == 0U) {
		return;
	}

	err = btsig_ad_parse_payload(bytes, NULL, entries, ARRAY_SIZE(entries), scratch,
				     sizeof(scratch), &entry_count);
	zassert_equal(err.status, BTSIG_OK, "btsig_ad_parse_payload failed: %d", err.status);

	for (i = 0; i < entry_count; i++) {
		zassert_equal(entries[i].error.status, BTSIG_OK, "AD type 0x%02X decode failed: %d",
			      entries[i].type, entries[i].error.status);

		if (entries[i].type == BTSIG_AD_TYPE_FLAGS) {
			const btsig_flags *flags = entries[i].value;

			zassert_not_null(flags, "Flags typed value missing");
			zassert_true(flags->flags.count >= 1U, "Flags value empty");
			out->have_flags = true;
			out->flags_octet = flags->flags.data[0];
		} else if (entries[i].type == BTSIG_AD_TYPE_COMPLETE_LOCAL_NAME) {
			const btsig_complete_local_name *name = entries[i].value;
			size_t n;

			zassert_not_null(name, "Local Name typed value missing");
			n = name->complete_local_name.size;
			if (n >= sizeof(out->name)) {
				n = sizeof(out->name) - 1U;
			}
			memcpy(out->name, name->complete_local_name.data, n);
			out->name[n] = '\0';
			out->have_name = true;
		} else if (entries[i].type ==
			   BTSIG_AD_TYPE_COMPLETE_LIST_OF_16_BIT_SERVICE_OR_SERVICE_CLASS_UUIDS) {
			const btsig_complete_list_of_16_bit_service_or_service_class_uuids *uuids =
				entries[i].value;
			uint16_t u;

			zassert_not_null(uuids, "UUID list typed value missing");
			out->have_uuids = true;
			for (u = 0; u < uuids->service_or_service_class_uuids.count; u++) {
				if (uuids->service_or_service_class_uuids.data[u] ==
				    BT_UUID_ESS_VAL) {
					out->have_ess_uuid = true;
				}
			}
		} else if (entries[i].type == BTSIG_AD_TYPE_APPEARANCE) {
			const btsig_appearance *appearance = entries[i].value;

			zassert_not_null(appearance, "Appearance typed value missing");
			out->have_appearance = true;
			out->appearance = (uint16_t)appearance->appearance;
		} else if (entries[i].type == BTSIG_AD_TYPE_SERVICE_DATA_16_BIT_UUID) {
			btsig_environmental_sensing_service_data_payload decoded = {0};

			err = btsig_decode_environmental_sensing_service_data_payload(
				entries[i].raw, NULL, &decoded);
			zassert_equal(err.status, BTSIG_OK, "ESS Service Data decode failed: %d",
				      err.status);
			zassert_equal(decoded.service_uuid, BT_UUID_ESS_VAL,
				      "Service Data UUID is not ESS");
			out->have_service_data = true;
			out->change_index = decoded.remainder.change_index;
		} else if (
			entries[i].type ==
				BTSIG_AD_TYPE_COMPLETE_LIST_OF_128_BIT_SERVICE_OR_SERVICE_CLASS_UUIDS ||
			entries[i].type ==
				BTSIG_AD_TYPE_INCOMPLETE_LIST_OF_128_BIT_SERVICE_OR_SERVICE_CLASS_UUIDS ||
			entries[i].type == BTSIG_AD_TYPE_SERVICE_DATA_128_BIT_UUID) {
			zassert_true(false, "vendor 128-bit UUID must not appear in advertising");
		}
	}
}

static void parse_advertising(struct parsed_ad *out, bool from_update)
{
	uint8_t ad[MOCK_BLE_MAX_AD_OCTETS];
	uint8_t sd[MOCK_BLE_MAX_AD_OCTETS];
	size_t ad_len = 0;
	size_t sd_len = 0;

	memset(out, 0, sizeof(*out));
	capture_payloads(from_update, ad, &ad_len, sd, &sd_len);
	zassert_true(ad_len > 0U && ad_len <= MOCK_BLE_MAX_AD_OCTETS,
		     "advertising payload length %zu", ad_len);
	zassert_true(sd_len <= MOCK_BLE_MAX_AD_OCTETS, "scan response length %zu", sd_len);
	parse_one_payload(ad, ad_len, out);
	parse_one_payload(sd, sd_len, out);
}

ZTEST(ble_advertiser, test_init_success)
{
	int ret = ble_advertiser_init();
	zassert_ok(ret, "ble_advertiser_init: %d", ret);
	zassert_equal(bt_id_create_fake.call_count, 1, "bt_id_create not called");
	zassert_equal(bt_enable_fake.call_count, 1, "bt_enable not called");
	zassert_equal(bt_conn_cb_register_fake.call_count, 1, "bt_conn_cb_register not called");
}

ZTEST(ble_advertiser, test_init_bt_enable_failure)
{
	bt_enable_fake.custom_fake = mock_ble_enable_failure;

	int ret = ble_advertiser_init();
	zassert_equal(ret, -EIO, "expected -EIO from bt_enable failure, got %d", ret);
	zassert_equal(bt_conn_cb_register_fake.call_count, 0,
		      "conn_cb_register should not run after bt_enable failure");
}

ZTEST(ble_advertiser, test_start_null_data)
{
	int ret = ble_advertiser_start(NULL);
	zassert_equal(ret, -EINVAL, "expected -EINVAL, got %d", ret);
	zassert_equal(bt_le_adv_start_fake.call_count, 0,
		      "adv_start should not be called for NULL data");
}

ZTEST(ble_advertiser, test_start_success_after_init)
{
	zassert_ok(ble_advertiser_init(), "init must succeed first");

	int ret = ble_advertiser_start(&fake_sensor_data);
	zassert_ok(ret, "ble_advertiser_start: %d", ret);
	zassert_true(bt_le_adv_start_fake.call_count >= 1, "adv_start should have been called");
}

ZTEST(ble_advertiser, test_start_retries_on_eagain)
{
	zassert_ok(ble_advertiser_init(), "init must succeed first");

	/* First two attempts return EAGAIN, third succeeds. The production
	 * code retries up to 5 times with backoff.
	 */
	int return_seq[] = {-EAGAIN, -EAGAIN, 0};
	SET_RETURN_SEQ(bt_le_adv_start, return_seq, ARRAY_SIZE(return_seq));

	int ret = ble_advertiser_start(&fake_sensor_data);
	zassert_ok(ret, "expected eventual success after EAGAIN retries, got %d", ret);
	zassert_equal(bt_le_adv_start_fake.call_count, 3, "expected 3 adv_start attempts, got %u",
		      (unsigned)bt_le_adv_start_fake.call_count);
}

ZTEST(ble_advertiser, test_start_aborts_on_einval)
{
	zassert_ok(ble_advertiser_init(), "init must succeed first");

	bt_le_adv_start_fake.return_val = -EINVAL;

	int ret = ble_advertiser_start(&fake_sensor_data);
	zassert_equal(ret, -EINVAL, "expected EINVAL bubble-up, got %d", ret);
	zassert_equal(bt_le_adv_start_fake.call_count, 1,
		      "EINVAL should not retry, got %u attempts",
		      (unsigned)bt_le_adv_start_fake.call_count);
}

ZTEST(ble_advertiser, test_stop_idempotent)
{
	zassert_ok(ble_advertiser_init(), "init must succeed first");

	/* Two stops in a row must succeed; the production module short-circuits
	 * the second one when advertising_enabled is already false.
	 */
	zassert_ok(ble_advertiser_stop(), "first stop");
	uint32_t after_first = bt_le_adv_stop_fake.call_count;
	zassert_ok(ble_advertiser_stop(), "second stop");
	zassert_equal(bt_le_adv_stop_fake.call_count, after_first, "second stop should be a no-op");
}

ZTEST(ble_advertiser, test_full_cycle_start_stop)
{
	zassert_ok(ble_advertiser_init(), "init");
	zassert_ok(ble_advertiser_start(&fake_sensor_data), "start");
	zassert_ok(ble_advertiser_stop(), "stop");
	zassert_true(bt_le_adv_stop_fake.call_count >= 1,
		     "stop should reach the BT layer once advertising was active");
}

ZTEST(ble_advertiser, test_payload_contains_esp_fields)
{
	struct parsed_ad parsed;

	zassert_ok(ble_advertiser_init(), "init");
	zassert_ok(ble_advertiser_start(&fake_sensor_data), "start");
	parse_advertising(&parsed, false);

	zassert_true(parsed.have_flags, "Flags missing");
	zassert_equal(parsed.flags_octet & TEST_FLAGS_RFU_MASK, 0, "Flags RFU bits must be zero");
	zassert_true((parsed.flags_octet & BTSIG_AD_FLAGS_LE_GENERAL_DISCOVERABLE_MODE) != 0,
		     "LE General Discoverable Mode must be set");
	zassert_true((parsed.flags_octet & BTSIG_AD_FLAGS_BREDR_NOT_SUPPORTED) != 0,
		     "BR/EDR Not Supported must be set");
	zassert_equal(parsed.flags_octet & BTSIG_AD_FLAGS_LE_LIMITED_DISCOVERABLE_MODE, 0,
		      "LE Limited Discoverable Mode must be clear");

	zassert_true(parsed.have_name, "Local Name missing");
	zassert_true(strlen(parsed.name) > 0U, "Local Name empty");
	zassert_true(parsed.have_uuids, "Service UUID list missing");
	zassert_true(parsed.have_ess_uuid, "ESS UUID missing from Service UUIDs");
	zassert_true(parsed.have_appearance, "Appearance missing");
	zassert_equal(parsed.appearance, BT_APPEARANCE_SENSOR_MULTI, "Appearance 0x%04X",
		      parsed.appearance);
	zassert_true(parsed.have_service_data, "ESS Service Data missing");
}

ZTEST(ble_advertiser, test_change_index_changes_when_notification_pending)
{
	struct parsed_ad before;
	struct parsed_ad after;

	zassert_ok(ble_advertiser_init(), "init");
	zassert_ok(ble_advertiser_start(&fake_sensor_data), "start");
	parse_advertising(&before, false);
	zassert_true(before.have_service_data, "ESS Service Data missing before notification");

	ble_advertiser_on_ess_notification_pending();
	zassert_true(bt_le_adv_update_data_fake.call_count >= 1U,
		     "advertising payload should refresh while advertising");
	parse_advertising(&after, true);
	zassert_true(after.have_service_data, "ESS Service Data missing after notification");
	zassert_not_equal(after.change_index, before.change_index,
			  "Change Index must change when a notification is pending");
}

static void fill_collision_rand_seq(uint32_t *seq, size_t seq_capacity, size_t *seq_len)
{
	size_t i;
	size_t n = 0;
	const uint32_t collisions[] = {
		TEST_INDEX_CURRENT,
		TEST_INDEX_RECENT_A,
		TEST_INDEX_RECENT_B,
		TEST_INDEX_RECENT_C,
	};

	zassert_true(seq_capacity >= (1U + TEST_HISTORY_UPDATES + TEST_COLLISION_DRAWS + 1U),
		     "rand sequence buffer too small");

	seq[n++] = TEST_INDEX_RECENT_A;
	seq[n++] = TEST_INDEX_RECENT_B;
	seq[n++] = TEST_INDEX_RECENT_C;
	seq[n++] = TEST_INDEX_CURRENT;
	for (i = 0; i < TEST_COLLISION_DRAWS; i++) {
		seq[n++] = collisions[i % ARRAY_SIZE(collisions)];
	}
	seq[n++] = TEST_INDEX_FRESH;
	*seq_len = n;
}

static void assert_index_not_recent(uint16_t change_index)
{
	zassert_not_equal(change_index, TEST_INDEX_CURRENT, "result is the current index");
	zassert_not_equal(change_index, TEST_INDEX_RECENT_A, "result was recently used");
	zassert_not_equal(change_index, TEST_INDEX_RECENT_B, "result was recently used");
	zassert_not_equal(change_index, TEST_INDEX_RECENT_C, "result was recently used");
}

ZTEST(ble_advertiser, test_change_index_keeps_drawing_after_collisions)
{
	struct parsed_ad parsed;
	uint32_t seq[TEST_RAND_SEQ_CAPACITY];
	size_t seq_len = 0;
	uint16_t increment;
	uint8_t i;

	fill_collision_rand_seq(seq, ARRAY_SIZE(seq), &seq_len);
	mock_rand_set_seq(seq, seq_len);

	zassert_ok(ble_advertiser_init(), "init");
	/* native_sim may draw entropy during start; do not consume the script. */
	mock_rand_enable_seq(false);
	zassert_ok(ble_advertiser_start(&fake_sensor_data), "start");
	mock_rand_enable_seq(true);
	for (i = 0; i < TEST_HISTORY_UPDATES; i++) {
		ble_advertiser_on_ess_notification_pending();
	}

	increment = (uint16_t)(TEST_INDEX_CURRENT + 1U);
	ble_advertiser_on_ess_notification_pending();
	parse_advertising(&parsed, true);

	zassert_true(parsed.have_service_data, "ESS Service Data missing after collisions");
	zassert_not_equal(parsed.change_index, increment,
			  "Change Index must not fall back to increment");
	assert_index_not_recent(parsed.change_index);
	zassert_equal(parsed.change_index, TEST_INDEX_FRESH,
		      "Change Index should be the first unused draw after collisions");
	zassert_equal(mock_rand_seq_draw_count(), seq_len,
		      "must keep drawing past the old eight-try cap, got %u",
		      (unsigned)mock_rand_seq_draw_count());
}

ZTEST_SUITE(ble_advertiser, NULL, NULL, test_setup, NULL, NULL);
