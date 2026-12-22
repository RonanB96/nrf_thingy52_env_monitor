/*
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * Tests for app/src/ess_encode.c against the generated btsig codecs.
 */

#include <errno.h>
#include <math.h>
#include <stdint.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "btsig/humidity.h"
#include "btsig/pressure.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/temperature.h"
#include "btsig/types/uuid.h"
#include "ess_encode.h"

ZTEST_SUITE(ess_encode, NULL, NULL, NULL, NULL, NULL);

static btsig_uuid uuid16(uint16_t value)
{
	btsig_uuid uuid = {
		.kind = BTSIG_UUID_KIND_16,
	};

	uuid.as.u16 = value;
	return uuid;
}

ZTEST(ess_encode, test_temperature_nominal_room)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_temperature decoded = {0};
	btsig_bytes input;

	zassert_equal(ess_encode_temperature(20.00f, wire, sizeof(wire), &written), 0);
	zassert_equal(written, 2U);
	zassert_equal((int16_t)sys_get_le16(wire), 2000);

	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_temperature(input, NULL, &decoded).status, BTSIG_OK);
	zassert_within(decoded.temperature, 20.00, 0.001, "decoded temperature");
}

ZTEST(ess_encode, test_temperature_out_of_range_is_rejected)
{
	uint8_t wire[2];
	size_t written = 0;

	zassert_equal(ess_encode_temperature(-300.0f, wire, sizeof(wire), &written), -ERANGE);
	zassert_equal(ess_encode_temperature(400.0f, wire, sizeof(wire), &written), -ERANGE);
}

ZTEST(ess_encode, test_temperature_nonfinite_encodes_not_known)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_temperature decoded = {0};
	btsig_bytes input;

	zassert_equal(ess_encode_temperature(NAN, wire, sizeof(wire), &written), 0);
	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_temperature(input, NULL, &decoded).status, BTSIG_NOT_KNOWN);

	zassert_equal(ess_encode_temperature_not_known(wire, sizeof(wire), &written), 0);
	zassert_equal(btsig_decode_temperature(input, NULL, &decoded).status, BTSIG_NOT_KNOWN);
}

ZTEST(ess_encode, test_humidity_nominal)
{
	uint8_t wire[2];
	size_t written = 0;

	zassert_equal(ess_encode_humidity(50.00f, wire, sizeof(wire), &written), 0);
	zassert_equal(sys_get_le16(wire), 5000);
	zassert_equal(ess_encode_humidity(0.00f, wire, sizeof(wire), &written), 0);
	zassert_equal(sys_get_le16(wire), 0);
	zassert_equal(ess_encode_humidity(100.00f, wire, sizeof(wire), &written), 0);
	zassert_equal(sys_get_le16(wire), 10000);
}

ZTEST(ess_encode, test_humidity_out_of_range_is_rejected)
{
	uint8_t wire[2];
	size_t written = 0;

	zassert_equal(ess_encode_humidity(-5.0f, wire, sizeof(wire), &written), -ERANGE);
	zassert_equal(ess_encode_humidity(150.0f, wire, sizeof(wire), &written), -ERANGE);
}

ZTEST(ess_encode, test_humidity_nonfinite_encodes_not_known)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_humidity decoded = {0};
	btsig_bytes input;

	zassert_equal(ess_encode_humidity(NAN, wire, sizeof(wire), &written), 0);
	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_humidity(input, NULL, &decoded).status, BTSIG_NOT_KNOWN);
}

ZTEST(ess_encode, test_pressure_atmospheric_round_trips)
{
	uint8_t wire[4];
	size_t written = 0;
	btsig_pressure decoded = {0};
	btsig_bytes input;

	zassert_equal(ess_encode_pressure(101.325f, wire, sizeof(wire), &written), 0);
	zassert_equal(written, 4U);
	zassert_within(sys_get_le32(wire), 1013250UL, 1UL, "expected ~1013250, got %u",
		       sys_get_le32(wire));

	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_pressure(input, NULL, &decoded).status, BTSIG_OK);
	zassert_within(decoded.pressure, 101325.0, 0.2, "decoded pressure Pa");
}

ZTEST(ess_encode, test_pressure_nonfinite_does_not_invent_sentinel)
{
	uint8_t wire[4] = {0xAA, 0xBB, 0xCC, 0xDD};
	size_t written = 99;

	zassert_equal(ess_encode_pressure(NAN, wire, sizeof(wire), &written), -ENODATA);
	zassert_equal(ess_encode_pressure(INFINITY, wire, sizeof(wire), &written), -ENODATA);
	zassert_equal(written, 99U);
	zassert_equal(wire[0], 0xAA);
}

ZTEST(ess_encode, test_membership_permits_ess_environment_chars)
{
	btsig_uuid ess = uuid16(0x181A);
	btsig_uuid temperature = uuid16(0x2A6E);
	btsig_uuid humidity = uuid16(0x2A6F);
	btsig_uuid pressure = uuid16(0x2A6D);

	zassert_equal(btsig_service_permits_characteristic(&ess, &temperature).status, BTSIG_OK);
	zassert_equal(btsig_service_permits_characteristic(&ess, &humidity).status, BTSIG_OK);
	zassert_equal(btsig_service_permits_characteristic(&ess, &pressure).status, BTSIG_OK);
}

ZTEST(ess_encode, test_membership_rejects_co2_and_voc_on_ess)
{
	btsig_uuid ess = uuid16(0x181A);
	btsig_uuid co2 = uuid16(0x2B8C);
	btsig_uuid voc = uuid16(0x2BE7);

	zassert_equal(btsig_service_permits_characteristic(&ess, &co2).status, BTSIG_OUT_OF_RANGE);
	zassert_equal(btsig_service_permits_characteristic(&ess, &voc).status, BTSIG_OUT_OF_RANGE);
}

ZTEST(ess_encode, test_notify16_value_changed)
{
	zassert_true(ess_should_notify_16(ESS_TRIGGER_VALUE_CHANGED, 100, 101, 0));
	zassert_false(ess_should_notify_16(ESS_TRIGGER_VALUE_CHANGED, 100, 100, 0));
	zassert_false(ess_should_notify_16(ESS_TRIGGER_INACTIVE, 100, 200, 50));
}

ZTEST(ess_encode, test_notify32_value_changed)
{
	zassert_true(ess_should_notify_32(ESS_TRIGGER_VALUE_CHANGED, 100000, 100001, 0));
	zassert_false(ess_should_notify_32(ESS_TRIGGER_VALUE_CHANGED, 100000, 100000, 0));
}
