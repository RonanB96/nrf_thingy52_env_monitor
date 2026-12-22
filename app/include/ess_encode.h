/*
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * ESS measurement and trigger helpers. Measurement octets are produced by the
 * generated btsig codecs. Trigger evaluation is application behaviour.
 */

#ifndef ESS_ENCODE_H_
#define ESS_ENCODE_H_

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ESS Trigger Setting conditions (Bluetooth SIG ESS 1.0.1, Table 3.11). */
enum ess_trigger_condition {
	ESS_TRIGGER_INACTIVE = 0x00,
	ESS_TRIGGER_FIXED_TIME_INTERVAL = 0x01,
	ESS_TRIGGER_NO_LESS_THAN_SPECIFIED_TIME = 0x02,
	ESS_TRIGGER_VALUE_CHANGED = 0x03,
	ESS_TRIGGER_LESS_THAN_REF_VALUE = 0x04,
	ESS_TRIGGER_LESS_OR_EQUAL_TO_REF_VALUE = 0x05,
	ESS_TRIGGER_GREATER_THAN_REF_VALUE = 0x06,
	ESS_TRIGGER_GREATER_OR_EQUAL_TO_REF_VALUE = 0x07,
	ESS_TRIGGER_EQUAL_TO_REF_VALUE = 0x08,
	ESS_TRIGGER_NOT_EQUAL_TO_REF_VALUE = 0x09,
};

/*
 * Encode a sensor reading through the generated characteristic codec.
 * Temperature is degrees Celsius, humidity is percent, pressure is kilopascals.
 * Out-of-range and non-finite pressure fail. Non-finite temperature or humidity
 * is encoded as BTSIG_NOT_KNOWN.
 *
 * @return 0 on success, negative errno on failure.
 */
int ess_encode_temperature(float temp_celsius, uint8_t *out, size_t out_size, size_t *written);
int ess_encode_humidity(float humidity_percent, uint8_t *out, size_t out_size, size_t *written);
int ess_encode_pressure(float pressure_kpa, uint8_t *out, size_t out_size, size_t *written);

int ess_encode_temperature_not_known(uint8_t *out, size_t out_size, size_t *written);
int ess_encode_humidity_not_known(uint8_t *out, size_t out_size, size_t *written);

/*
 * Trigger evaluation for ESS notifications. Returns true when the trigger
 * condition is satisfied for the given old/new/reference values.
 */
bool ess_should_notify_16(enum ess_trigger_condition condition, int16_t old_val, int16_t new_val,
			  int16_t ref_val);
bool ess_should_notify_32(enum ess_trigger_condition condition, int32_t old_val, int32_t new_val,
			  int32_t ref_val);

#ifdef __cplusplus
}
#endif

#endif /* ESS_ENCODE_H_ */
