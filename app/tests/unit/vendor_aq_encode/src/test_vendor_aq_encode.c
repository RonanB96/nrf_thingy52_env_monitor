/*
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * Tests for app/src/vendor_aq_encode.c against the generated btsig codecs.
 */

#include <errno.h>
#include <stdint.h>
#include <zephyr/sys/byteorder.h>
#include <zephyr/ztest.h>

#include "btsig/co2_concentration.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/types/uuid.h"
#include "btsig/voc_concentration.h"
#include "vendor_aq_encode.h"

ZTEST_SUITE(vendor_aq_encode, NULL, NULL, NULL, NULL, NULL);

static btsig_uuid uuid16(uint16_t value)
{
	btsig_uuid uuid = {
		.kind = BTSIG_UUID_KIND_16,
	};

	uuid.as.u16 = value;
	return uuid;
}

ZTEST(vendor_aq_encode, test_co2_nominal)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_co2_concentration decoded = {0};
	btsig_bytes input;

	zassert_equal(vendor_aq_encode_co2(400U, wire, sizeof(wire), &written), 0);
	zassert_equal(written, 2U);
	zassert_equal(sys_get_le16(wire), 400U);

	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_co2_concentration(input, NULL, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.co2_concentration, 400U);
}

ZTEST(vendor_aq_encode, test_voc_nominal)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_voc_concentration decoded = {0};
	btsig_bytes input;

	zassert_equal(vendor_aq_encode_voc(25U, wire, sizeof(wire), &written), 0);
	zassert_equal(written, 2U);
	zassert_equal(sys_get_le16(wire), 25U);

	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_voc_concentration(input, NULL, &decoded).status, BTSIG_OK);
	zassert_equal(decoded.voc_concentration, 25U);
}

ZTEST(vendor_aq_encode, test_measurement_encode_rejects_own_sentinels)
{
	btsig_co2_concentration co2 = {.co2_concentration = 65534U};
	btsig_voc_concentration voc = {.voc_concentration = 65535U};
	uint8_t wire[2];
	size_t written = 0;

	zassert_equal(btsig_encode_co2_concentration(&co2, wire, sizeof(wire), &written).status,
		      BTSIG_OUT_OF_RANGE);
	zassert_equal(btsig_encode_voc_concentration(&voc, wire, sizeof(wire), &written).status,
		      BTSIG_OUT_OF_RANGE);
}

ZTEST(vendor_aq_encode, test_or_greater_uses_sentinel_path)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_co2_concentration co2 = {0};
	btsig_voc_concentration voc = {0};
	btsig_bytes input;

	zassert_equal(vendor_aq_encode_co2(65534U, wire, sizeof(wire), &written), 0);
	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_co2_concentration(input, NULL, &co2).status, BTSIG_OR_GREATER);

	zassert_equal(vendor_aq_encode_voc(65534U, wire, sizeof(wire), &written), 0);
	zassert_equal(btsig_decode_voc_concentration(input, NULL, &voc).status, BTSIG_OR_GREATER);
}

ZTEST(vendor_aq_encode, test_not_known_uses_sentinel_path)
{
	uint8_t wire[2];
	size_t written = 0;
	btsig_co2_concentration co2 = {0};
	btsig_voc_concentration voc = {0};
	btsig_bytes input;

	zassert_equal(vendor_aq_encode_co2_not_known(wire, sizeof(wire), &written), 0);
	input.data = wire;
	input.size = written;
	zassert_equal(btsig_decode_co2_concentration(input, NULL, &co2).status, BTSIG_NOT_KNOWN);

	zassert_equal(vendor_aq_encode_voc_not_known(wire, sizeof(wire), &written), 0);
	zassert_equal(btsig_decode_voc_concentration(input, NULL, &voc).status, BTSIG_NOT_KNOWN);
}

ZTEST(vendor_aq_encode, test_membership_rejects_co2_and_voc_on_ess)
{
	btsig_uuid ess = uuid16(0x181A);
	btsig_uuid co2 = uuid16(0x2B8C);
	btsig_uuid voc = uuid16(0x2BE7);

	zassert_equal(btsig_service_permits_characteristic(&ess, &co2).status, BTSIG_OUT_OF_RANGE);
	zassert_equal(btsig_service_permits_characteristic(&ess, &voc).status, BTSIG_OUT_OF_RANGE);
}
