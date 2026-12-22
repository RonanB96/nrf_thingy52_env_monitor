/*
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * ESS measurement encode wrappers around the generated btsig codecs.
 */

#include <errno.h>
#include <math.h>

#include "btsig/humidity.h"
#include "btsig/pressure.h"
#include "btsig/temperature.h"
#include "ess_encode.h"

/* Zephyr SENSOR_CHAN_PRESS reports kilopascals. Pressure YAML uses pascals. */
static const float ESS_KPA_TO_PA = 1000.0f;

static int ess_errno_from_btsig(btsig_status status)
{
	if (status == BTSIG_OK) {
		return 0;
	}
	if (status == BTSIG_OUT_OF_RANGE) {
		return -ERANGE;
	}

	return -EINVAL;
}

int ess_encode_temperature(float temp_celsius, uint8_t *out, size_t out_size, size_t *written)
{
	btsig_temperature value;
	btsig_error err;

	if (!isfinite(temp_celsius)) {
		return ess_encode_temperature_not_known(out, out_size, written);
	}

	value.temperature = (double)temp_celsius;
	err = btsig_encode_temperature(&value, out, out_size, written);
	return ess_errno_from_btsig(err.status);
}

int ess_encode_humidity(float humidity_percent, uint8_t *out, size_t out_size, size_t *written)
{
	btsig_humidity value;
	btsig_error err;

	if (!isfinite(humidity_percent)) {
		return ess_encode_humidity_not_known(out, out_size, written);
	}

	value.humidity = (double)humidity_percent;
	err = btsig_encode_humidity(&value, out, out_size, written);
	return ess_errno_from_btsig(err.status);
}

int ess_encode_pressure(float pressure_kpa, uint8_t *out, size_t out_size, size_t *written)
{
	btsig_pressure value;
	btsig_error err;

	if (!isfinite(pressure_kpa)) {
		return -ENODATA;
	}

	value.pressure = (double)pressure_kpa * (double)ESS_KPA_TO_PA;
	err = btsig_encode_pressure(&value, out, out_size, written);
	return ess_errno_from_btsig(err.status);
}

int ess_encode_temperature_not_known(uint8_t *out, size_t out_size, size_t *written)
{
	btsig_error err =
		btsig_encode_sentinel_temperature(BTSIG_NOT_KNOWN, out, out_size, written);

	return ess_errno_from_btsig(err.status);
}

int ess_encode_humidity_not_known(uint8_t *out, size_t out_size, size_t *written)
{
	btsig_error err = btsig_encode_sentinel_humidity(BTSIG_NOT_KNOWN, out, out_size, written);

	return ess_errno_from_btsig(err.status);
}

bool ess_should_notify_16(enum ess_trigger_condition condition, int16_t old_val, int16_t new_val,
			  int16_t ref_val)
{
	switch (condition) {
	case ESS_TRIGGER_INACTIVE:
		return false;
	case ESS_TRIGGER_VALUE_CHANGED:
		return new_val != old_val;
	case ESS_TRIGGER_LESS_THAN_REF_VALUE:
		return new_val < ref_val;
	case ESS_TRIGGER_LESS_OR_EQUAL_TO_REF_VALUE:
		return new_val <= ref_val;
	case ESS_TRIGGER_GREATER_THAN_REF_VALUE:
		return new_val > ref_val;
	case ESS_TRIGGER_GREATER_OR_EQUAL_TO_REF_VALUE:
		return new_val >= ref_val;
	case ESS_TRIGGER_EQUAL_TO_REF_VALUE:
		return new_val == ref_val;
	case ESS_TRIGGER_NOT_EQUAL_TO_REF_VALUE:
		return new_val != ref_val;
	default:
		return false;
	}
}

bool ess_should_notify_32(enum ess_trigger_condition condition, int32_t old_val, int32_t new_val,
			  int32_t ref_val)
{
	switch (condition) {
	case ESS_TRIGGER_INACTIVE:
		return false;
	case ESS_TRIGGER_VALUE_CHANGED:
		return new_val != old_val;
	case ESS_TRIGGER_LESS_THAN_REF_VALUE:
		return new_val < ref_val;
	case ESS_TRIGGER_LESS_OR_EQUAL_TO_REF_VALUE:
		return new_val <= ref_val;
	case ESS_TRIGGER_GREATER_THAN_REF_VALUE:
		return new_val > ref_val;
	case ESS_TRIGGER_GREATER_OR_EQUAL_TO_REF_VALUE:
		return new_val >= ref_val;
	case ESS_TRIGGER_EQUAL_TO_REF_VALUE:
		return new_val == ref_val;
	case ESS_TRIGGER_NOT_EQUAL_TO_REF_VALUE:
		return new_val != ref_val;
	default:
		return false;
	}
}
