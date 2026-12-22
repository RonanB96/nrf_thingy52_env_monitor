/*
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * CO2 and VOC measurement encode wrappers around the generated btsig codecs.
 */

#include <errno.h>

#include "btsig/co2_concentration.h"
#include "btsig/voc_concentration.h"
#include "vendor_aq_encode.h"

/* GSS allowed range is 0 to 65533. 65534 is the declared or-greater sentinel. */
static const uint16_t VENDOR_AQ_ALLOWED_MAX = 65533U;
static const uint16_t VENDOR_AQ_OR_GREATER = 65534U;

static int vendor_aq_errno_from_btsig(btsig_status status)
{
	if (status == BTSIG_OK) {
		return 0;
	}
	if (status == BTSIG_OUT_OF_RANGE) {
		return -ERANGE;
	}

	return -EINVAL;
}

int vendor_aq_encode_co2(uint16_t ppm, uint8_t *out, size_t out_size, size_t *written)
{
	btsig_co2_concentration value;
	btsig_error err;

	if (ppm == VENDOR_AQ_OR_GREATER) {
		err = btsig_encode_sentinel_co2_concentration(BTSIG_OR_GREATER, out, out_size,
							      written);
		return vendor_aq_errno_from_btsig(err.status);
	}
	if (ppm > VENDOR_AQ_ALLOWED_MAX) {
		return -ERANGE;
	}

	value.co2_concentration = ppm;
	err = btsig_encode_co2_concentration(&value, out, out_size, written);
	return vendor_aq_errno_from_btsig(err.status);
}

int vendor_aq_encode_voc(uint16_t ppb, uint8_t *out, size_t out_size, size_t *written)
{
	btsig_voc_concentration value;
	btsig_error err;

	if (ppb == VENDOR_AQ_OR_GREATER) {
		err = btsig_encode_sentinel_voc_concentration(BTSIG_OR_GREATER, out, out_size,
							      written);
		return vendor_aq_errno_from_btsig(err.status);
	}
	if (ppb > VENDOR_AQ_ALLOWED_MAX) {
		return -ERANGE;
	}

	value.voc_concentration = ppb;
	err = btsig_encode_voc_concentration(&value, out, out_size, written);
	return vendor_aq_errno_from_btsig(err.status);
}

int vendor_aq_encode_co2_not_known(uint8_t *out, size_t out_size, size_t *written)
{
	btsig_error err =
		btsig_encode_sentinel_co2_concentration(BTSIG_NOT_KNOWN, out, out_size, written);

	return vendor_aq_errno_from_btsig(err.status);
}

int vendor_aq_encode_voc_not_known(uint8_t *out, size_t out_size, size_t *written)
{
	btsig_error err =
		btsig_encode_sentinel_voc_concentration(BTSIG_NOT_KNOWN, out, out_size, written);

	return vendor_aq_errno_from_btsig(err.status);
}
