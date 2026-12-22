/*
 * Copyright (c) 2026 Eaton
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * FFF fakes for the small slice of the BT host + hwinfo API consumed by
 * app/src/ble_advertiser.c. CONFIG_BT=n means the real symbols are not
 * compiled in, so these provide them.
 */

#include <zephyr/fff.h>
#include <zephyr/bluetooth/bluetooth.h>
#include <zephyr/bluetooth/conn.h>
#include <zephyr/drivers/hwinfo.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "mock_ble.h"

#define MOCK_RAND_SEQ_CAPACITY 32U
/* Auto draws stay outside the scripted Change Index set (0x0001..0x0004, 0x00AA). */
#define MOCK_RAND_AUTO_START   0x8000U

static uint32_t mock_rand_seq[MOCK_RAND_SEQ_CAPACITY];
static size_t mock_rand_seq_len;
static size_t mock_rand_seq_pos;
static uint32_t mock_rand_auto;
static uint32_t mock_rand_seq_draws;
static bool mock_rand_seq_active;

DEFINE_FAKE_VALUE_FUNC(int, bt_enable, bt_ready_cb_t);
DEFINE_FAKE_VALUE_FUNC(int, bt_le_adv_start, const struct bt_le_adv_param *, const struct bt_data *,
		       size_t, const struct bt_data *, size_t);
DEFINE_FAKE_VALUE_FUNC(int, bt_le_adv_update_data, const struct bt_data *, size_t,
		       const struct bt_data *, size_t);
DEFINE_FAKE_VALUE_FUNC(int, bt_le_adv_stop);

/* Reconstruct the on-air LTV bytes that Zephyr will serialise from bt_data. */
size_t mock_ble_serialise_bt_data(const struct bt_data *data, size_t count, uint8_t *out,
				  size_t out_size)
{
	size_t offset = 0;
	size_t i;

	if (data == NULL || out == NULL) {
		return 0;
	}

	for (i = 0; i < count; i++) {
		size_t structure_size = (size_t)data[i].data_len + 2U;

		if (offset + structure_size > out_size) {
			return offset;
		}
		out[offset] = (uint8_t)(data[i].data_len + 1U);
		out[offset + 1U] = data[i].type;
		if (data[i].data_len > 0U && data[i].data != NULL) {
			memcpy(&out[offset + 2U], data[i].data, data[i].data_len);
		}
		offset += structure_size;
	}

	return offset;
}

DEFINE_FAKE_VALUE_FUNC(int, bt_conn_cb_register, struct bt_conn_cb *);
DEFINE_FAKE_VALUE_FUNC(int, bt_id_create, bt_addr_le_t *, uint8_t *);
/* hwinfo_get_device_id is a Zephyr syscall: production code calls the
 * static-inline wrapper from <zephyr/syscalls/hwinfo.h> which dispatches
 * to z_impl_hwinfo_get_device_id. Fake the impl symbol.
 */
DEFINE_FAKE_VALUE_FUNC(ssize_t, z_impl_hwinfo_get_device_id, uint8_t *, size_t);

void __wrap_z_impl_sys_rand_get(void *dst, size_t len)
{
	uint32_t value;
	size_t copy_len;

	if (dst == NULL || len == 0U) {
		return;
	}

	if (mock_rand_seq_active && (mock_rand_seq_pos < mock_rand_seq_len)) {
		value = mock_rand_seq[mock_rand_seq_pos++];
		mock_rand_seq_draws++;
	} else {
		value = mock_rand_auto++;
	}

	copy_len = (len < sizeof(value)) ? len : sizeof(value);
	memcpy(dst, &value, copy_len);
}

void mock_rand_set_seq(const uint32_t *values, size_t count)
{
	size_t n = count;

	if (values == NULL) {
		mock_rand_seq_len = 0U;
		mock_rand_seq_pos = 0U;
		mock_rand_seq_active = false;
		return;
	}
	if (n > MOCK_RAND_SEQ_CAPACITY) {
		n = MOCK_RAND_SEQ_CAPACITY;
	}
	memcpy(mock_rand_seq, values, n * sizeof(uint32_t));
	mock_rand_seq_len = n;
	mock_rand_seq_pos = 0U;
	mock_rand_seq_draws = 0U;
	mock_rand_seq_active = true;
}

void mock_rand_enable_seq(bool enable)
{
	mock_rand_seq_active = enable;
}

uint32_t mock_rand_seq_draw_count(void)
{
	return mock_rand_seq_draws;
}

static void mock_rand_reset(void)
{
	mock_rand_seq_len = 0U;
	mock_rand_seq_pos = 0U;
	mock_rand_auto = MOCK_RAND_AUTO_START;
	mock_rand_seq_draws = 0U;
	mock_rand_seq_active = false;
}

/* Default custom_fake for bt_enable: invoke the ready callback synchronously
 * with err=0, mirroring the behaviour ble_advertiser.c expects.
 */
int mock_ble_enable_success(bt_ready_cb_t cb)
{
	if (cb != NULL) {
		cb(0);
	}
	return 0;
}

int mock_ble_enable_failure(bt_ready_cb_t cb)
{
	(void)cb;
	return -EIO;
}

ssize_t mock_hwinfo_zero_id(uint8_t *buf, size_t length)
{
	if (buf != NULL && length > 0) {
		memset(buf, 0, length);
	}
	return (ssize_t)length;
}

void mock_ble_reset(void)
{
	RESET_FAKE(bt_enable);
	RESET_FAKE(bt_le_adv_start);
	RESET_FAKE(bt_le_adv_update_data);
	RESET_FAKE(bt_le_adv_stop);
	RESET_FAKE(bt_conn_cb_register);
	RESET_FAKE(bt_id_create);
	RESET_FAKE(z_impl_hwinfo_get_device_id);

	bt_enable_fake.custom_fake = mock_ble_enable_success;
	bt_id_create_fake.return_val = BT_ID_DEFAULT;
	z_impl_hwinfo_get_device_id_fake.custom_fake = mock_hwinfo_zero_id;
	mock_rand_reset();
}
