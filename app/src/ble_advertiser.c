/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/bluetooth/gap.h>
#include <zephyr/bluetooth/uuid.h>
#include <zephyr/random/random.h>
#include <zephyr/drivers/hwinfo.h>
#include "ble_advertiser.h"
#include "ble_battery_service.h"
#include "btsig/ad/ad_types.h"
#include "btsig/ad/appearance.h"
#include "btsig/ad/complete_list_of_16_bit_service_or_service_class_uuids.h"
#include "btsig/ad/complete_local_name.h"
#include "btsig/ad/flags.h"
#include "btsig/ad/service_data_16_bit_uuid.h"
#include "btsig/advertising/advertising.h"
#include "btsig/advertising/builder.h"
#include "btsig/service_data/environmental_sensing_service_data.h"
#include "device_naming.h"
#include "sensor_manager.h"

LOG_MODULE_REGISTER(ble_advertiser, CONFIG_LOG_DEFAULT_LEVEL);

/* Legacy advertising and scan-response payloads are limited to 31 octets. */
#define BLE_LEGACY_AD_MAX_OCTETS 31U
#define BLE_AD_MAX_STRUCTURES    8U
#define BLE_FLAGS_OCTET_COUNT    1U
#define BLE_UUID16_LIST_COUNT    3U
#define BLE_UUID16_IDX_ESS       0U
#define BLE_UUID16_IDX_BAS       1U
#define BLE_UUID16_IDX_DIS       2U
#define BLE_ESS_REMAINDER_OCTETS 2U
#define BLE_CHANGE_INDEX_HISTORY 4U
/* Named Flags bits occupy 0..4; bits 5..7 of the first octet are RFU. */
#define BLE_FLAGS_ASSIGNED_MASK  0x1FU

/* Advertising state */
static bool advertising_enabled = false;

/* Timing and retry constants */
#define BLE_DEVICE_ID_LEN          8U    /* hwinfo device ID buffer size */
#define BLE_DEVICE_ID_BYTES_USED   4U    /* Bytes of HW ID used for unique name */
#define BLE_DEVICE_NAME_LEN        32U   /* Max device name buffer size */
#define BLE_BITS_PER_BYTE          8U    /* Bits in one byte (== CHAR_BIT) for packing loops */
#define BLE_ADDR_LEN               6U    /* Bluetooth LE address length in bytes */
#define BLE_ADDR_MSB_IDX           5U    /* MSB index in bt_addr_le_t::a::val[] */
#define BLE_STATIC_RANDOM_MSB_MASK 0xC0U /* Static random addr: top two bits set */
static const int BLE_ADV_RETRY_MAX = 5;  /* Max advertising start retries */
static const uint32_t BLE_CONTROLLER_INIT_DELAY_MS = 500U; /* Controller init settle time */
static const uint32_t BLE_ADV_STOP_DELAY_MS = 100U;   /* Delay after stopping adv before restart */
static const uint32_t BLE_ADV_BACKOFF_BASE_MS = 200U; /* Initial backoff for EAGAIN retry */
static const uint32_t BLE_ADV_BACKOFF_STEP_MS = 100U; /* Additional backoff per retry */

/* Bluetooth ready synchronization */
static K_SEM_DEFINE(bt_ready_sem, 0, 1);
static K_MUTEX_DEFINE(adv_payload_mutex);

/* Legacy advertising parameters - ultra low power for months of battery life */
static const struct bt_le_adv_param adv_param = {
	.id = BT_ID_DEFAULT,
	.options = BT_LE_ADV_OPT_CONN,
	.interval_min = BT_GAP_ADV_SLOW_INT_MIN, /* 1.0 s */
	/* 2.56 s max: lower adv duty cycle than BT_GAP_ADV_SLOW_INT_MAX (1.2 s).
	 * Reuses the scan-interval symbol; value is valid for advertising too.
	 */
	.interval_max = BT_GAP_SCAN_SLOW_INTERVAL_2,
};

static char device_name[BLE_DEVICE_NAME_LEN];
static bool name_generated;
static uint16_t ess_change_index;
static uint16_t change_index_history[BLE_CHANGE_INDEX_HISTORY];
static uint8_t change_index_history_count;

static uint8_t ad_payload[BLE_LEGACY_AD_MAX_OCTETS];
static uint8_t sd_payload[BLE_LEGACY_AD_MAX_OCTETS];
static size_t ad_payload_len;
static size_t sd_payload_len;
static struct bt_data ad_data[BLE_AD_MAX_STRUCTURES];
static struct bt_data sd_data[BLE_AD_MAX_STRUCTURES];
static size_t ad_data_count;
static size_t sd_data_count;

static btsig_flags flags_value;
static btsig_complete_local_name name_value;
static btsig_complete_list_of_16_bit_service_or_service_class_uuids uuid_value;
static btsig_appearance appearance_value;
static btsig_service_data_16_bit_uuid service_data_value;

static void generate_unique_device_name(char *name_buffer, size_t buffer_size);

static void ble_disconnected(struct bt_conn *conn, uint8_t reason)
{
	(void)conn;
	LOG_INF("Device disconnected (reason %u)", reason);

	/* Stop env sampling if this was the last client. */
	sensor_manager_on_disconnected();
	ble_battery_service_on_disconnected();

	/* Note: Do not restart advertising here - connection object not yet freed.
	 * Advertising will be restarted in the recycled callback when connection
	 * object is actually freed and reusable.
	 */
}

static int payload_to_bt_data(const uint8_t *payload, size_t payload_len, struct bt_data *out,
			      size_t out_capacity, size_t *out_count)
{
	btsig_ad_iterator iterator = {0};
	btsig_bytes bytes = {
		.data = payload,
		.size = payload_len,
	};
	btsig_error err;
	size_t count = 0;

	err = btsig_ad_iter_init(bytes, &iterator);
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	for (;;) {
		btsig_ad_structure structure = {0};
		bool found = false;

		err = btsig_ad_iter_next(&iterator, &structure, &found);
		if (err.status != BTSIG_OK) {
			return -EINVAL;
		}
		if (!found) {
			break;
		}
		if (count >= out_capacity || structure.data.size > UINT8_MAX) {
			return -EMSGSIZE;
		}

		out[count].type = structure.type;
		out[count].data_len = (uint8_t)structure.data.size;
		out[count].data = structure.data.data;
		count++;
	}

	*out_count = count;
	return 0;
}

static bool change_index_recently_used(uint16_t candidate)
{
	uint8_t i;

	for (i = 0; i < change_index_history_count; i++) {
		if (change_index_history[i] == candidate) {
			return true;
		}
	}

	return false;
}

static bool change_index_is_available(uint16_t candidate)
{
	return (candidate != ess_change_index) && !change_index_recently_used(candidate);
}

static void reset_ess_change_index_state(void)
{
	ess_change_index = 0;
	change_index_history_count = 0;
	memset(change_index_history, 0, sizeof(change_index_history));
}

static void remember_change_index(uint16_t value)
{
	uint8_t i;

	if (change_index_history_count < BLE_CHANGE_INDEX_HISTORY) {
		change_index_history[change_index_history_count] = value;
		change_index_history_count++;
		return;
	}

	for (i = 1; i < BLE_CHANGE_INDEX_HISTORY; i++) {
		change_index_history[i - 1U] = change_index_history[i];
	}
	change_index_history[BLE_CHANGE_INDEX_HISTORY - 1U] = value;
}

static uint16_t next_change_index(void)
{
	uint16_t candidate;

	/* ESP 1.0.1 §5.1.4: any two-octet pseudo-random value that has not
	 * been recently used. Keep drawing; do not fall back to increment.
	 */
	do {
		candidate = (uint16_t)sys_rand32_get();
	} while (!change_index_is_available(candidate));

	return candidate;
}

static int encode_ess_service_data(void)
{
	btsig_environmental_sensing_service_data remainder = {
		.change_index = ess_change_index,
	};
	uint8_t remainder_wire[BLE_ESS_REMAINDER_OCTETS];
	size_t written = 0;
	btsig_error err;

	err = btsig_encode_environmental_sensing_service_data(&remainder, remainder_wire,
							      sizeof(remainder_wire), &written);
	if (err.status != BTSIG_OK || written != BLE_ESS_REMAINDER_OCTETS) {
		LOG_ERR("Failed to encode ESS Service Data remainder: %d", err.status);
		return -EINVAL;
	}

	memset(&service_data_value, 0, sizeof(service_data_value));
	service_data_value.service_uuid = BT_UUID_ESS_VAL;
	service_data_value.additional_service_data.count = (uint16_t)written;
	memcpy(service_data_value.additional_service_data.data, remainder_wire, written);
	return 0;
}

static void fill_typed_ad_values(void)
{
	size_t name_len = strlen(device_name);

	memset(&flags_value, 0, sizeof(flags_value));
	flags_value.flags.count = BLE_FLAGS_OCTET_COUNT;
	/* Core 6.3 GAP general discoverable, LE-only: General Discoverable and
	 * BR/EDR Not Supported. RFU bits stay zero.
	 */
	flags_value.flags.data[0] = (uint8_t)((BTSIG_AD_FLAGS_LE_GENERAL_DISCOVERABLE_MODE |
					       BTSIG_AD_FLAGS_BREDR_NOT_SUPPORTED) &
					      BLE_FLAGS_ASSIGNED_MASK);

	memset(&name_value, 0, sizeof(name_value));
	if (name_len > sizeof(name_value.complete_local_name.data)) {
		name_len = sizeof(name_value.complete_local_name.data);
	}
	name_value.complete_local_name.size = (uint16_t)name_len;
	memcpy(name_value.complete_local_name.data, device_name, name_len);

	memset(&uuid_value, 0, sizeof(uuid_value));
	uuid_value.service_or_service_class_uuids.count = BLE_UUID16_LIST_COUNT;
	uuid_value.service_or_service_class_uuids.data[BLE_UUID16_IDX_ESS] = BT_UUID_ESS_VAL;
	uuid_value.service_or_service_class_uuids.data[BLE_UUID16_IDX_BAS] = BT_UUID_BAS_VAL;
	uuid_value.service_or_service_class_uuids.data[BLE_UUID16_IDX_DIS] = BT_UUID_DIS_VAL;

	memset(&appearance_value, 0, sizeof(appearance_value));
	appearance_value.appearance = BTSIG_APPEARANCE_VALUE_SENSOR_MULTI_SENSOR;
}

static int append_typed_field(btsig_ad_builder *builder, uint8_t type, const void *value,
			      size_t value_size)
{
	btsig_error err = btsig_ad_builder_append_typed(builder, type, value, value_size);

	if (err.status == BTSIG_BUFFER_TOO_SMALL) {
		return -EMSGSIZE;
	}
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	return 0;
}

static int build_payload(uint8_t *output, size_t capacity, bool include_flags, bool include_name,
			 bool include_uuids, bool include_appearance, bool include_service_data,
			 size_t *written)
{
	btsig_ad_builder builder = {0};
	btsig_error err;
	int ret;

	err = btsig_ad_builder_init(output, capacity, &builder);
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	if (include_flags) {
		ret = append_typed_field(&builder, BTSIG_AD_TYPE_FLAGS, &flags_value,
					 sizeof(flags_value));
		if (ret != 0) {
			return ret;
		}
	}

	if (include_name) {
		ret = append_typed_field(&builder, BTSIG_AD_TYPE_COMPLETE_LOCAL_NAME, &name_value,
					 sizeof(name_value));
		if (ret != 0) {
			return ret;
		}
	}

	if (include_uuids) {
		ret = append_typed_field(
			&builder,
			BTSIG_AD_TYPE_COMPLETE_LIST_OF_16_BIT_SERVICE_OR_SERVICE_CLASS_UUIDS,
			&uuid_value, sizeof(uuid_value));
		if (ret != 0) {
			return ret;
		}
	}

	if (include_appearance) {
		ret = append_typed_field(&builder, BTSIG_AD_TYPE_APPEARANCE, &appearance_value,
					 sizeof(appearance_value));
		if (ret != 0) {
			return ret;
		}
	}

	if (include_service_data) {
		ret = append_typed_field(&builder, BTSIG_AD_TYPE_SERVICE_DATA_16_BIT_UUID,
					 &service_data_value, sizeof(service_data_value));
		if (ret != 0) {
			return ret;
		}
	}

	err = btsig_ad_builder_finish(&builder, false, written);
	if (err.status == BTSIG_BUFFER_TOO_SMALL) {
		return -EMSGSIZE;
	}
	if (err.status != BTSIG_OK) {
		return -EINVAL;
	}

	return 0;
}

static int rebuild_advertising_payloads(void)
{
	int ret;

	if (!name_generated) {
		generate_unique_device_name(device_name, sizeof(device_name));
		name_generated = true;
	}

	fill_typed_ad_values();
	ret = encode_ess_service_data();
	if (ret != 0) {
		return ret;
	}

	sd_payload_len = 0;
	sd_data_count = 0;

	ret = build_payload(ad_payload, sizeof(ad_payload), true, true, true, true, true,
			    &ad_payload_len);
	if (ret == -EMSGSIZE) {
		/* ESP 1.0.1 allows Local Name and Appearance in Advertising Data
		 * or Scan Response Data. Keep Flags, ESS UUID, and Service Data
		 * in Advertising Data.
		 */
		ret = build_payload(ad_payload, sizeof(ad_payload), true, true, true, false, true,
				    &ad_payload_len);
		if (ret == 0) {
			ret = build_payload(sd_payload, sizeof(sd_payload), false, false, false,
					    true, false, &sd_payload_len);
		} else if (ret == -EMSGSIZE) {
			ret = build_payload(ad_payload, sizeof(ad_payload), true, false, true,
					    false, true, &ad_payload_len);
			if (ret == 0) {
				ret = build_payload(sd_payload, sizeof(sd_payload), false, true,
						    false, true, false, &sd_payload_len);
			}
		}
	}
	if (ret != 0) {
		LOG_ERR("Failed to build advertising payload: %d", ret);
		return ret;
	}
	if (ad_payload_len > BLE_LEGACY_AD_MAX_OCTETS ||
	    sd_payload_len > BLE_LEGACY_AD_MAX_OCTETS) {
		LOG_ERR("Advertising payload exceeds the legacy 31-octet limit");
		return -EMSGSIZE;
	}

	ret = payload_to_bt_data(ad_payload, ad_payload_len, ad_data, ARRAY_SIZE(ad_data),
				 &ad_data_count);
	if (ret != 0) {
		return ret;
	}

	if (sd_payload_len == 0U) {
		sd_data_count = 0;
		return 0;
	}

	return payload_to_bt_data(sd_payload, sd_payload_len, sd_data, ARRAY_SIZE(sd_data),
				  &sd_data_count);
}

static const struct bt_data *scan_response_ptr(void)
{
	return (sd_data_count > 0U) ? sd_data : NULL;
}

static int start_legacy_advertising(void)
{
	return bt_le_adv_start(&adv_param, ad_data, ad_data_count, scan_response_ptr(),
			       sd_data_count);
}

static void ble_recycled(void)
{
	int ret;

	LOG_INF("Connection recycled - restarting advertising");

	k_mutex_lock(&adv_payload_mutex, K_FOREVER);
	ret = rebuild_advertising_payloads();
	if (ret == 0) {
		ret = start_legacy_advertising();
	}
	k_mutex_unlock(&adv_payload_mutex);

	if (ret) {
		LOG_ERR("Failed to restart advertising after recycle: %d (%s)", ret,
			ret == -ENOMEM ? "ENOMEM (out of memory)" : "other error");
	} else {
		advertising_enabled = true;
		LOG_INF("Advertising restarted successfully after recycle");
	}
}

static void ble_connected(struct bt_conn *conn, uint8_t err)
{
	(void)conn;
	LOG_INF("Device connected (err %d)", err);

	if (err != 0) {
		/* Connection setup failed; no client to sample for. */
		return;
	}

	/* Stop advertising when connected */
	if (advertising_enabled) {
		int ret = bt_le_adv_stop();
		if (ret) {
			LOG_WRN("Failed to stop advertising on connect: %d", ret);
		} else {
			advertising_enabled = false;
			LOG_INF("Advertising stopped on connect");
		}
	}

	/* Trigger an immediate env sample and start the sensor work loops. */
	(void)sensor_manager_on_connected();
	(void)ble_battery_service_on_connected();
}

static struct bt_conn_cb conn_callbacks = {
	.connected = ble_connected,
	.disconnected = ble_disconnected,
	.recycled = ble_recycled,
};

/* Generate unique device name from hardware ID */
static void generate_unique_device_name(char *name_buffer, size_t buffer_size)
{
	/* Use the device naming service for consistent naming */
	int ret = device_naming_get_name(name_buffer, buffer_size);

	if (ret != 0) {
		/* Fallback if device naming service unavailable */
		uint8_t device_id[BLE_DEVICE_ID_LEN];
		ssize_t id_len = hwinfo_get_device_id(device_id, sizeof(device_id));

		if (id_len > 0) {
			uint32_t unique_id = 0;
			size_t bytes_to_use = MIN(BLE_DEVICE_ID_BYTES_USED, (size_t)id_len);

			for (size_t i = 0; i < bytes_to_use; i++) {
				unique_id = (unique_id << BLE_BITS_PER_BYTE) |
					    device_id[id_len - 1 - i];
			}

			(void)snprintf(name_buffer, buffer_size, "%s-%08X", DEVICE_PREFIX,
				       unique_id);
		} else {
			(void)strncpy(name_buffer, DEVICE_PREFIX "-00000000", buffer_size - 1);
			name_buffer[buffer_size - 1] = '\0';
		}
	}

	LOG_INF("Generated unique device name: %s", name_buffer);
}

/**
 * @brief Preset identity 0 with a static random address derived from hardware ID.
 *
 * Must run before bt_enable(). That makes BT_ID_DEFAULT use this address for
 * advertising and connections, and (with CONFIG_BT_SETTINGS) causes stored
 * identities in flash to be ignored in favour of the app-provided address.
 *
 * @return 0 on success, negative error code on failure
 */
static int configure_static_ble_identity(void)
{
	int ret;
	uint8_t device_id[BLE_DEVICE_ID_LEN];
	bt_addr_le_t static_addr;
	ssize_t id_len;

	id_len = hwinfo_get_device_id(device_id, sizeof(device_id));
	if (id_len <= 0) {
		LOG_WRN("Failed to get device ID, using stack default address");
		return 0;
	}

	size_t bytes_to_use = MIN((size_t)id_len, BLE_ADDR_LEN);

	memcpy(static_addr.a.val, &device_id[0], bytes_to_use);
	if (bytes_to_use < BLE_ADDR_LEN) {
		memset(&static_addr.a.val[bytes_to_use], 0, BLE_ADDR_LEN - bytes_to_use);
	}

	static_addr.type = BT_ADDR_LE_RANDOM;
	/* Static random addresses require bits [7:6] = 11b in the MSB. */
	static_addr.a.val[BLE_ADDR_MSB_IDX] |= BLE_STATIC_RANDOM_MSB_MASK;

	ret = bt_id_create(&static_addr, NULL);
	if (ret < 0) {
		LOG_ERR("Failed to preset BLE identity with static address: %d", ret);
		return ret;
	}

	LOG_INF("Static BLE identity configured: %02X:%02X:%02X:%02X:%02X:%02X",
		static_addr.a.val[5], static_addr.a.val[4], static_addr.a.val[3],
		static_addr.a.val[2], static_addr.a.val[1], static_addr.a.val[0]);

	return 0;
}

static void bt_ready_cb(int err)
{
	LOG_INF("Bluetooth ready callback called with err=%d", err);

	if (err) {
		LOG_ERR("Bluetooth init failed: %d", err);
		return;
	}

	LOG_INF("Bluetooth initialized successfully, signaling semaphore");

	/* Signal that Bluetooth is ready */
	k_sem_give(&bt_ready_sem);

	LOG_INF("Semaphore signaled successfully");
}

void ble_advertiser_on_ess_notification_pending(void)
{
	int ret;

	k_mutex_lock(&adv_payload_mutex, K_FOREVER);
	ess_change_index = next_change_index();
	remember_change_index(ess_change_index);
	ret = rebuild_advertising_payloads();
	if (ret == 0 && advertising_enabled) {
		ret = bt_le_adv_update_data(ad_data, ad_data_count, scan_response_ptr(),
					    sd_data_count);
	}
	k_mutex_unlock(&adv_payload_mutex);

	if (ret) {
		LOG_WRN("Failed to refresh advertising after ESS notification: %d", ret);
	} else {
		LOG_INF("ESS Service Data Change Index updated to 0x%04X", ess_change_index);
	}
}

int ble_advertiser_init(void)
{
	int ret;

	LOG_INF("Initializing BLE advertiser");

	reset_ess_change_index_state();
	ess_change_index = next_change_index();
	remember_change_index(ess_change_index);

	ret = configure_static_ble_identity();
	if (ret) {
		LOG_WRN("Static BLE identity not configured: %d", ret);
	}

	/* Enable Bluetooth with callback - all BLE operations happen in callback */
	ret = bt_enable(bt_ready_cb);
	if (ret) {
		LOG_ERR("Bluetooth init failed: %d", ret);
		return ret;
	}

	bt_conn_cb_register(&conn_callbacks);

	LOG_INF("BLE advertiser initialization started - waiting for Bluetooth ready");
	return 0;
}
int ble_advertiser_start(const struct ble_sensor_data *data)
{
	int ret;

	if (!data) {
		LOG_ERR("Invalid data parameter");
		return -EINVAL;
	}

	/* Wait for Bluetooth to be ready (timeout after 10 seconds) */
	LOG_INF("Waiting for Bluetooth to be ready...");
	ret = k_sem_take(&bt_ready_sem, K_SECONDS(10));
	if (ret != 0) {
		LOG_ERR("Timeout waiting for Bluetooth to be ready: %d", ret);
		return ret;
	}

	LOG_INF("Bluetooth is ready, proceeding with advertising setup");

	(void)data;

	/* Give the Bluetooth controller extra time to fully initialize */
	k_msleep((int32_t)BLE_CONTROLLER_INIT_DELAY_MS);

	/* Stop any existing advertising first */
	if (advertising_enabled) {
		LOG_INF("Stopping existing advertising before restart");
		ret = bt_le_adv_stop();
		if (ret) {
			LOG_WRN("Failed to stop existing advertising: %d", ret);
		}
		advertising_enabled = false;
		k_msleep((int32_t)BLE_ADV_STOP_DELAY_MS); /* Give time for stop to complete */
	}

	k_mutex_lock(&adv_payload_mutex, K_FOREVER);
	ret = rebuild_advertising_payloads();
	k_mutex_unlock(&adv_payload_mutex);
	if (ret != 0) {
		return ret;
	}

	/* Start legacy advertising with retry logic */
	LOG_INF("Starting BLE legacy advertising...");
	for (int retry = 0; retry < BLE_ADV_RETRY_MAX; retry++) {
		k_mutex_lock(&adv_payload_mutex, K_FOREVER);
		ret = start_legacy_advertising();
		k_mutex_unlock(&adv_payload_mutex);
		if (ret == 0) {
			advertising_enabled = true;
			LOG_INF("Legacy advertising started successfully");
			break; /* Success */
		}

		LOG_WRN("Legacy advertising start failed: %d (%s), attempt %d/5", ret,
			ret == -EAGAIN   ? "EAGAIN"
			: ret == -EINVAL ? "EINVAL"
					 : "OTHER",
			retry + 1);
		if (ret == -EAGAIN) {
			/* Bluetooth busy, wait longer and retry */
			k_msleep((int32_t)(BLE_ADV_BACKOFF_BASE_MS +
					   (BLE_ADV_BACKOFF_STEP_MS *
					    (uint32_t)retry))); /* Longer backoff */
			continue;
		} else {
			/* Other error, don't retry */
			LOG_ERR("Failed to start legacy advertising: %d", ret);
			return ret;
		}
	}

	if (ret) {
		LOG_ERR("Failed to start legacy advertising after retries: %d", ret);
		return ret;
	}

	return 0;
}

int ble_advertiser_stop(void)
{
	int ret = 0;

	/* Stop legacy advertising */
	if (advertising_enabled) {
		ret = bt_le_adv_stop();
		if (ret) {
			LOG_ERR("Failed to stop legacy advertising: %d", ret);
		} else {
			LOG_INF("Stopped BLE legacy advertising");
		}
		advertising_enabled = false;
	}

	return ret;
}
