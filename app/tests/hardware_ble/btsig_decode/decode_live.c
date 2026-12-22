/*
 * Host decoder for live Thingy GATT and ESS advertising wires.
 * Links the generated btsig library from the pinned west module.
 */

#include "btsig/ad/flags.h"
#include "btsig/battery_level.h"
#include "btsig/battery_level_status.h"
#include "btsig/co2_concentration.h"
#include "btsig/descriptors/characteristic_user_description.h"
#include "btsig/descriptors/client_characteristic_configuration.h"
#include "btsig/descriptors/es_measurement.h"
#include "btsig/descriptors/es_trigger_setting.h"
#include "btsig/descriptors/valid_range.h"
#include "btsig/humidity.h"
#include "btsig/pressure.h"
#include "btsig/service_data/environmental_sensing_service_data.h"
#include "btsig/service_membership/service_membership.h"
#include "btsig/temperature.h"
#include "btsig/types/uuid.h"
#include "btsig/voc_concentration.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
	HEX_BUF_LEN = 64,
	UUID_ESS = 0x181A,
	UUID_TEMPERATURE = 0x2A6E,
	UUID_HUMIDITY = 0x2A6F,
	UUID_PRESSURE = 0x2A6D,
	UUID_CO2 = 0x2B8C,
	UUID_VOC = 0x2BE7,
};

static const char *status_name(btsig_status status)
{
	switch (status) {
	case BTSIG_OK:
		return "BTSIG_OK";
	case BTSIG_INSUFFICIENT_DATA:
		return "BTSIG_INSUFFICIENT_DATA";
	case BTSIG_LENGTH_MISMATCH:
		return "BTSIG_LENGTH_MISMATCH";
	case BTSIG_UNKNOWN_UUID:
		return "BTSIG_UNKNOWN_UUID";
	case BTSIG_OUT_OF_RANGE:
		return "BTSIG_OUT_OF_RANGE";
	case BTSIG_BUFFER_TOO_SMALL:
		return "BTSIG_BUFFER_TOO_SMALL";
	case BTSIG_INVALID_ARGUMENT:
		return "BTSIG_INVALID_ARGUMENT";
	case BTSIG_NOT_KNOWN:
		return "BTSIG_NOT_KNOWN";
	case BTSIG_NOT_VALID:
		return "BTSIG_NOT_VALID";
	case BTSIG_NOT_CONFIGURED:
		return "BTSIG_NOT_CONFIGURED";
	case BTSIG_UNKNOWN_AD_TYPE:
		return "BTSIG_UNKNOWN_AD_TYPE";
	case BTSIG_OR_GREATER:
		return "BTSIG_OR_GREATER";
	case BTSIG_NOT_AVAILABLE:
		return "BTSIG_NOT_AVAILABLE";
	}

	return "BTSIG_STATUS";
}

static int hex_nibble(char c)
{
	if (c >= '0' && c <= '9') {
		return c - '0';
	}
	if (c >= 'a' && c <= 'f') {
		return c - 'a' + 10;
	}
	if (c >= 'A' && c <= 'F') {
		return c - 'A' + 10;
	}

	return -1;
}

static int parse_hex(const char *hex, uint8_t *out, size_t *out_len)
{
	size_t n = strlen(hex);
	size_t i;

	if ((n % 2U) != 0U || n / 2U > *out_len) {
		return -1;
	}

	for (i = 0; i < n / 2U; i++) {
		int hi = hex_nibble(hex[i * 2U]);
		int lo = hex_nibble(hex[i * 2U + 1U]);

		if (hi < 0 || lo < 0) {
			return -1;
		}
		out[i] = (uint8_t)((hi << 4) | lo);
	}

	*out_len = n / 2U;
	return 0;
}

static btsig_uuid uuid16(uint16_t value)
{
	btsig_uuid uuid = {.kind = BTSIG_UUID_KIND_16};

	uuid.as.u16 = value;
	return uuid;
}

static const btsig_characteristic_descriptor *attached_for(const char *name)
{
	if (strcmp(name, "temperature") == 0) {
		return btsig_characteristic_descriptor_temperature();
	}
	if (strcmp(name, "humidity") == 0) {
		return btsig_characteristic_descriptor_humidity();
	}
	if (strcmp(name, "pressure") == 0) {
		return btsig_characteristic_descriptor_pressure();
	}
	if (strcmp(name, "co2") == 0) {
		return btsig_characteristic_descriptor_co2_concentration();
	}
	if (strcmp(name, "voc") == 0) {
		return btsig_characteristic_descriptor_voc_concentration();
	}
	if (strcmp(name, "battery_level") == 0) {
		return btsig_characteristic_descriptor_battery_level();
	}
	if (strcmp(name, "battery_level_status") == 0) {
		return btsig_characteristic_descriptor_battery_level_status();
	}

	return NULL;
}

static void print_scalar(const char *label, const btsig_scalar_value *value)
{
	switch (value->kind) {
	case BTSIG_VALUE_UINT8:
		printf(" %s=%u", label, value->as.unsigned8);
		break;
	case BTSIG_VALUE_UINT16:
		printf(" %s=%u", label, value->as.unsigned16);
		break;
	case BTSIG_VALUE_UINT32:
		printf(" %s=%u", label, value->as.unsigned32);
		break;
	case BTSIG_VALUE_SINT16:
		printf(" %s=%d", label, value->as.signed16);
		break;
	case BTSIG_VALUE_DOUBLE:
		printf(" %s=%.5f", label, value->as.real);
		break;
	default:
		printf(" %s_kind=%d", label, (int)value->kind);
		break;
	}
}

static int load_wire(const char *hex, uint8_t *buf, size_t *len, btsig_bytes *input)
{
	if (parse_hex(hex, buf, len) != 0) {
		fprintf(stderr, "invalid hex %s\n", hex);
		return -1;
	}

	input->data = buf;
	input->size = *len;
	return 0;
}

static int decode_char(const char *name, const char *hex)
{
	uint8_t buf[HEX_BUF_LEN];
	size_t len = sizeof(buf);
	btsig_bytes input;
	btsig_error err;

	if (load_wire(hex, buf, &len, &input) != 0) {
		return 2;
	}

	if (strcmp(name, "temperature") == 0) {
		btsig_temperature value = {0};

		err = btsig_decode_temperature(input, NULL, &value);
		printf("name=temperature status=%s temperature=%.2f hex=%s\n", status_name(err.status),
		       value.temperature, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(name, "humidity") == 0) {
		btsig_humidity value = {0};

		err = btsig_decode_humidity(input, NULL, &value);
		printf("name=humidity status=%s humidity=%.2f hex=%s\n", status_name(err.status),
		       value.humidity, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(name, "pressure") == 0) {
		btsig_pressure value = {0};

		err = btsig_decode_pressure(input, NULL, &value);
		printf("name=pressure status=%s pressure=%.1f hex=%s\n", status_name(err.status),
		       value.pressure, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(name, "co2") == 0) {
		btsig_co2_concentration value = {0};

		err = btsig_decode_co2_concentration(input, NULL, &value);
		printf("name=co2 status=%s co2_concentration=%u hex=%s\n", status_name(err.status),
		       value.co2_concentration, hex);
		return (err.status == BTSIG_OK || err.status == BTSIG_NOT_KNOWN ||
			err.status == BTSIG_OR_GREATER)
			       ? 0
			       : 1;
	}
	if (strcmp(name, "voc") == 0) {
		btsig_voc_concentration value = {0};

		err = btsig_decode_voc_concentration(input, NULL, &value);
		printf("name=voc status=%s voc_concentration=%u hex=%s\n", status_name(err.status),
		       value.voc_concentration, hex);
		return (err.status == BTSIG_OK || err.status == BTSIG_NOT_KNOWN ||
			err.status == BTSIG_OR_GREATER)
			       ? 0
			       : 1;
	}
	if (strcmp(name, "battery_level") == 0) {
		btsig_battery_level value = {0};

		err = btsig_decode_battery_level(input, NULL, &value);
		printf("name=battery_level status=%s battery_level=%u hex=%s\n",
		       status_name(err.status), value.battery_level, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(name, "battery_level_status") == 0) {
		btsig_battery_level_status value = {0};

		err = btsig_decode_battery_level_status(input, NULL, &value);
		printf("name=battery_level_status status=%s flags=0x%x battery_level=%u "
		       "charge_state=%d charge_level=%d hex=%s\n",
		       status_name(err.status), value.flags, value.battery_level,
		       value.battery_charge_state, value.battery_charge_level, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}

	fprintf(stderr, "unknown characteristic %s\n", name);
	return 2;
}

static int decode_desc(const char *char_name, const char *kind, const char *hex)
{
	uint8_t buf[HEX_BUF_LEN];
	size_t len = sizeof(buf);
	btsig_bytes input;
	btsig_context context = {0};
	btsig_error err;

	if (load_wire(hex, buf, &len, &input) != 0) {
		return 2;
	}

	context.attached = attached_for(char_name);

	if (strcmp(kind, "cccd") == 0) {
		btsig_client_characteristic_configuration value = {0};

		err = btsig_decode_client_characteristic_configuration(input, NULL, &value);
		printf("name=%s kind=cccd status=%s bits=0x%x hex=%s\n", char_name,
		       status_name(err.status), (unsigned)value.characteristic_configuration_bits,
		       hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(kind, "cud") == 0) {
		btsig_characteristic_user_description value = {0};

		err = btsig_decode_characteristic_user_description(input, NULL, &value);
		printf("name=%s kind=cud status=%s text=%.*s hex=%s\n", char_name,
		       status_name(err.status), (int)value.characteristic_user_description.size,
		       (const char *)value.characteristic_user_description.data, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(kind, "es_measurement") == 0) {
		btsig_es_measurement value = {0};

		err = btsig_decode_es_measurement(input, NULL, &value);
		printf("name=%s kind=es_measurement status=%s flags=0x%x sampling=%d period=%u "
		       "interval=%u application=%d uncertainty=%.1f hex=%s\n",
		       char_name, status_name(err.status), value.flags, value.sampling_function,
		       value.measurement_period, value.update_interval, value.application,
		       value.measurement_uncertainty, hex);
		return (err.status == BTSIG_OK || err.status == BTSIG_NOT_AVAILABLE) ? 0 : 1;
	}
	if (strcmp(kind, "valid_range") == 0) {
		btsig_valid_range value = {0};

		if (context.attached == NULL) {
			fprintf(stderr, "valid_range needs an attached characteristic\n");
			return 2;
		}
		err = btsig_decode_valid_range(input, &context, &value);
		printf("name=%s kind=valid_range status=%s", char_name, status_name(err.status));
		print_scalar("lower", &value.lower_inclusive_value);
		print_scalar("upper", &value.upper_inclusive_value);
		printf(" hex=%s\n", hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}
	if (strcmp(kind, "es_trigger") == 0) {
		btsig_es_trigger_setting value = {0};

		if (context.attached == NULL) {
			fprintf(stderr, "es_trigger needs an attached characteristic\n");
			return 2;
		}
		err = btsig_decode_es_trigger_setting(input, &context, &value);
		printf("name=%s kind=es_trigger status=%s condition=%d hex=%s\n", char_name,
		       status_name(err.status), value.condition, hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}

	fprintf(stderr, "unknown descriptor %s\n", kind);
	return 2;
}

static int decode_ess_sd(const char *hex)
{
	uint8_t buf[HEX_BUF_LEN];
	size_t len = sizeof(buf);
	btsig_bytes input;
	btsig_error err;
	btsig_environmental_sensing_service_data remainder = {0};

	if (load_wire(hex, buf, &len, &input) != 0) {
		return 2;
	}

	if (len == 4U) {
		btsig_environmental_sensing_service_data_payload payload = {0};

		err = btsig_decode_environmental_sensing_service_data_payload(input, NULL, &payload);
		printf("name=ess_sd status=%s uuid=0x%04x change_index=%u hex=%s\n",
		       status_name(err.status), payload.service_uuid, payload.remainder.change_index,
		       hex);
		return err.status == BTSIG_OK ? 0 : 1;
	}

	err = btsig_decode_environmental_sensing_service_data(input, NULL, &remainder);
	printf("name=ess_sd status=%s change_index=%u hex=%s\n", status_name(err.status),
	       remainder.change_index, hex);
	return err.status == BTSIG_OK ? 0 : 1;
}

static int decode_flags(const char *hex)
{
	uint8_t buf[HEX_BUF_LEN];
	size_t len = sizeof(buf);
	btsig_bytes input;
	btsig_flags value = {0};
	btsig_error err;

	if (load_wire(hex, buf, &len, &input) != 0) {
		return 2;
	}

	err = btsig_ad_decode_flags(input, NULL, &value);
	printf("name=flags status=%s count=%u octet=0x%02x hex=%s\n", status_name(err.status),
	       value.flags.count, value.flags.count > 0U ? value.flags.data[0] : 0U, hex);
	return err.status == BTSIG_OK ? 0 : 1;
}

static int membership_check(void)
{
	btsig_uuid ess = uuid16(UUID_ESS);
	btsig_uuid temp = uuid16(UUID_TEMPERATURE);
	btsig_uuid hum = uuid16(UUID_HUMIDITY);
	btsig_uuid press = uuid16(UUID_PRESSURE);
	btsig_uuid co2 = uuid16(UUID_CO2);
	btsig_uuid voc = uuid16(UUID_VOC);
	int rc = 0;

	if (btsig_service_permits_characteristic(&ess, &temp).status != BTSIG_OK ||
	    btsig_service_permits_characteristic(&ess, &hum).status != BTSIG_OK ||
	    btsig_service_permits_characteristic(&ess, &press).status != BTSIG_OK) {
		fprintf(stderr, "membership: Temperature, Humidity, or Pressure rejected on ESS\n");
		rc = 1;
	}
	if (btsig_service_permits_characteristic(&ess, &co2).status == BTSIG_OK ||
	    btsig_service_permits_characteristic(&ess, &voc).status == BTSIG_OK) {
		fprintf(stderr, "membership: CO2 or VOC unexpectedly permitted on ESS\n");
		rc = 1;
	}
	if (rc == 0) {
		printf("name=membership status=BTSIG_OK ess=temperature,humidity,pressure\n");
	}
	return rc;
}

static int self_test(void)
{
	int rc = 0;

	rc |= decode_char("temperature", "f609");
	rc |= decode_char("humidity", "9619");
	rc |= decode_char("pressure", "0a800f00");
	rc |= decode_char("co2", "9001");
	rc |= decode_char("co2", "ffff");
	rc |= decode_char("voc", "e803");
	rc |= decode_char("battery_level", "55");
	rc |= decode_desc("temperature", "cccd", "0000");
	rc |= decode_desc("temperature", "cud", "54656d7065726174757265");
	rc |= decode_ess_sd("3412");
	rc |= decode_flags("06");
	rc |= membership_check();
	return rc;
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr,
			"usage: %s self-test | membership | char <name> <hex> | "
			"desc <char> <kind> <hex> | ess-sd <hex> | flags <hex>\n",
			argv[0]);
		return 2;
	}

	if (strcmp(argv[1], "self-test") == 0) {
		return self_test();
	}
	if (strcmp(argv[1], "membership") == 0) {
		return membership_check();
	}
	if (strcmp(argv[1], "char") == 0 && argc == 4) {
		return decode_char(argv[2], argv[3]);
	}
	if (strcmp(argv[1], "desc") == 0 && argc == 5) {
		return decode_desc(argv[2], argv[3], argv[4]);
	}
	if (strcmp(argv[1], "ess-sd") == 0 && argc == 3) {
		return decode_ess_sd(argv[2]);
	}
	if (strcmp(argv[1], "flags") == 0 && argc == 3) {
		return decode_flags(argv[2]);
	}

	fprintf(stderr, "invalid arguments\n");
	return 2;
}
