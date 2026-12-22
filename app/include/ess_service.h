/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

#ifndef ESS_SERVICE_H_
#define ESS_SERVICE_H_

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Forward declaration */
struct sensor_data;

/**
 * @brief Initialize the Environmental Sensing Service
 *
 * Places Temperature, Humidity, and Pressure on ESS after the membership
 * helper permits each characteristic UUID.
 *
 * @return 0 on success, negative error code on failure
 */
int ess_service_init(void);

/**
 * @brief Update ESS characteristics with sensor data
 *
 * Updates Temperature, Humidity, and Pressure with the provided sensor data.
 * Notifications are sent only when the ES Trigger Setting condition is met
 * and the client has enabled notifications. Only the latest encoded value is
 * sent.
 *
 * @param data Pointer to sensor data structure
 *
 * @return 0 on success, negative error code on failure
 */
int ess_service_update(const struct sensor_data *data);

/**
 * @brief Get current temperature wire value
 *
 * @return Temperature in 0.01°C units, or negative errno
 */
int ess_service_get_temperature(void);

/**
 * @brief Get current humidity wire value
 *
 * @return Humidity in 0.01% units, or negative errno
 */
int ess_service_get_humidity(void);

/**
 * @brief Get current pressure wire value
 *
 * @return Pressure in 0.1 Pa units, or negative errno
 */
int ess_service_get_pressure(void);

/**
 * @brief ESS characteristic identifiers.
 */
enum ess_char_id {
	ESS_CHAR_TEMPERATURE = 0,
	ESS_CHAR_HUMIDITY,
	ESS_CHAR_PRESSURE,
	ESS_CHAR_COUNT,
};

/**
 * @brief Cached ESS characteristic snapshot (no sensor I/O).
 */
struct ess_char_status {
	int32_t value;
	bool notify_enabled;
	bool value_known;
};

/**
 * @brief Invoke the characteristic read handler with no ATT connection.
 *
 * @return byte count on success, negative ATT/errno on failure.
 */
ssize_t ess_service_local_read(enum ess_char_id id, void *buf, uint16_t len);

/**
 * @brief Invoke the CCC changed handler (notify on or off).
 *
 * @return 0 on success, -EINVAL for an unknown id.
 */
int ess_service_local_ccc(enum ess_char_id id, bool notify);

/**
 * @brief Copy cached status for one ESS characteristic (no sensor I/O).
 *
 * @return 0 on success, negative errno on failure.
 */
int ess_service_get_char_status(enum ess_char_id id, struct ess_char_status *out);

#ifdef __cplusplus
}
#endif

#endif /* ESS_SERVICE_H_ */
