/*
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 *
 * CO2 and VOC measurement encode wrappers around the generated btsig codecs.
 */

#ifndef VENDOR_AQ_ENCODE_H_
#define VENDOR_AQ_ENCODE_H_

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/*
 * Encode a sensor reading through the generated characteristic codec.
 * CO2 is parts per million; VOC is parts per billion. Values 0 to 65533 use
 * measurement encode. 65534 uses the declared or-greater sentinel. Other
 * values, including 65535, are rejected so callers use the not-known path.
 *
 * @return 0 on success, negative errno on failure.
 */
int vendor_aq_encode_co2(uint16_t ppm, uint8_t *out, size_t out_size, size_t *written);
int vendor_aq_encode_voc(uint16_t ppb, uint8_t *out, size_t out_size, size_t *written);

int vendor_aq_encode_co2_not_known(uint8_t *out, size_t out_size, size_t *written);
int vendor_aq_encode_voc_not_known(uint8_t *out, size_t out_size, size_t *written);

#ifdef __cplusplus
}
#endif

#endif /* VENDOR_AQ_ENCODE_H_ */
