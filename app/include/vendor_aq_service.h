/*
 * Copyright (c) 2026 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef VENDOR_AQ_SERVICE_H_
#define VENDOR_AQ_SERVICE_H_

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration */
struct sensor_data;

/**
 * @brief Thingy vendor air-quality GATT service UUID
 *
 * Application-owned 128-bit UUID
 * `7e3faf03-93a1-4139-9910-b638b7027ae4`. This is not a SIG 16-bit
 * service UUID. CO2 Concentration (`0x2B8C`) and VOC Concentration
 * (`0x2BE7`) are exposed here; they are not placed on ESS `0x181A`.
 */
#define BT_UUID_VENDOR_AQ_SERVICE_VAL_W32 0x7e3faf03
#define BT_UUID_VENDOR_AQ_SERVICE_VAL_W1  0x93a1
#define BT_UUID_VENDOR_AQ_SERVICE_VAL_W2  0x4139
#define BT_UUID_VENDOR_AQ_SERVICE_VAL_W3  0x9910
#define BT_UUID_VENDOR_AQ_SERVICE_VAL_W48 0xb638b7027ae4ULL

/**
 * @brief Initialize the vendor air-quality GATT service
 *
 * @return 0 on success, negative error code on failure
 */
int vendor_aq_service_init(void);

/**
 * @brief Update CO2 and VOC characteristics with sensor data
 *
 * Failed readings encode the generated not-known sentinel. Notifications
 * send the latest encoded value when the client has enabled CCC notify.
 *
 * @param data Pointer to sensor data structure
 *
 * @return 0 on success, negative error code on failure
 */
int vendor_aq_service_update(const struct sensor_data *data);

/**
 * @brief Vendor air-quality characteristic identifiers.
 */
enum vendor_aq_char_id {
	VENDOR_AQ_CHAR_CO2 = 0,
	VENDOR_AQ_CHAR_VOC,
	VENDOR_AQ_CHAR_COUNT,
};

/**
 * @brief Cached vendor characteristic snapshot (no sensor I/O).
 */
struct vendor_aq_char_status {
	uint16_t value;
	bool notify_enabled;
	bool value_known;
};

/**
 * @brief Invoke the characteristic read handler with no ATT connection.
 *
 * @return byte count on success, negative ATT/errno on failure.
 */
ssize_t vendor_aq_service_local_read(enum vendor_aq_char_id id, void *buf, uint16_t len);

/**
 * @brief Invoke the CCC changed handler (notify on or off).
 *
 * @return 0 on success, -EINVAL for an unknown id.
 */
int vendor_aq_service_local_ccc(enum vendor_aq_char_id id, bool notify);

/**
 * @brief Copy cached status for one vendor characteristic (no sensor I/O).
 *
 * @return 0 on success, negative errno on failure.
 */
int vendor_aq_service_get_char_status(enum vendor_aq_char_id id, struct vendor_aq_char_status *out);

#ifdef __cplusplus
}
#endif

#endif /* VENDOR_AQ_SERVICE_H_ */
