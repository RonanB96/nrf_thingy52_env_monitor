/*
 * Copyright (c) 2024 Nordic Semiconductor ASA
 *
 * SPDX-License-Identifier: LicenseRef-Nordic-5-Clause
 */

/** @file
 *  @brief Nordic BLE environmental sensor
 */
#include <zephyr/kernel.h>
#include <zephyr/logging/log.h>
#include <zephyr/settings/settings.h>
#include <string.h>
#include "ble_advertiser.h"
#include "ble_battery_service.h"
#include "ess_service.h"
#include "sensor_manager.h"
#include "uptime_service.h"
#include "vendor_aq_service.h"
#include "device_naming.h"
#include "board.h"

LOG_MODULE_REGISTER(main, CONFIG_LOG_DEFAULT_LEVEL);

static const uint32_t BOARD_INIT_DELAY_MS = 500U;     /* Allow GPIO hog driver to initialize */
static const uint32_t BT_STACK_READY_DELAY_MS = 100U; /* Delay waiting for BT stack ready */

/* sensor_manager keeps a single callback. ESS registers first; this replaces it
 * so both ESS and the vendor air-quality service receive the same sample.
 */
static void sensor_gatt_callback(const struct sensor_data *data)
{
	if (data == NULL) {
		return;
	}

	(void)ess_service_update(data);
	(void)vendor_aq_service_update(data);
}

int main(void)
{
	int ret;
	struct sensor_data sensor_data;
	struct ble_sensor_data ble_data;

	LOG_INF("Starting BLE Environmental Monitor");

	/* Allow GPIO hog driver to complete initialization */
	k_msleep((int32_t)BOARD_INIT_DELAY_MS);

	/* Initialize device naming service first */
	LOG_DBG("Initializing device naming service");
	ret = device_naming_init();
	if (ret) {
		LOG_ERR("Device naming service initialization failed: %d", ret);
		/* Continue with fallback naming */
	}

	/* Initialize BLE advertiser */
	LOG_DBG("Initializing BLE advertiser");
	ret = ble_advertiser_init();
	if (ret) {
		LOG_ERR("BLE advertiser initialization failed: %d", ret);
		return ret;
	}
	LOG_INF("BLE advertiser initialized");

	/* Initialize settings */
	if (IS_ENABLED(CONFIG_SETTINGS)) {
		LOG_DBG("Initializing settings subsystem");
		ret = settings_subsys_init();
		if (ret) {
			LOG_ERR("Settings init failed: %d", ret);
			return ret;
		}
		LOG_DBG("Loading settings");
		settings_load();
		LOG_DBG("Settings loaded successfully");
	}

	/* Initialize sensor manager */
	LOG_DBG("Initializing sensor manager");
	ret = sensor_manager_init();
	if (ret) {
		LOG_ERR("Sensor manager initialization failed: %d", ret);
		return ret;
	}
	LOG_INF("Sensor manager initialized");

	/* Initialize BLE Battery Service after hardware is ready */
	LOG_DBG("Initializing BLE Battery Service");
	ret = ble_battery_service_init();
	if (ret) {
		LOG_ERR("BLE Battery Service initialization failed: %d", ret);
		return ret;
	}
	LOG_INF("BLE Battery Service initialized");

	/* Initialize Environmental Sensing Service.
	 * ESS registers a callback with sensor_manager on init, so this MUST run
	 * before sensor_manager_arm() (otherwise arm() returns -EINVAL).
	 */
	LOG_DBG("Initializing Environmental Sensing Service");
	ret = ess_service_init();
	if (ret) {
		LOG_ERR("ESS initialization failed: %d", ret);
		return ret;
	}
	LOG_INF("Environmental Sensing Service initialized");

	LOG_DBG("Initializing vendor air-quality GATT service");
	ret = vendor_aq_service_init();
	if (ret) {
		LOG_ERR("Vendor air-quality service initialization failed: %d", ret);
		return ret;
	}
	LOG_INF("Vendor air-quality GATT service initialized");

	ret = sensor_manager_register_callback(sensor_gatt_callback);
	if (ret) {
		LOG_ERR("Failed to register GATT sensor callback: %d", ret);
		return ret;
	}

	/* Arm the sensor manager. All sensor sampling is gated on a GATT client
	 * being connected (see sensor_manager_on_connected()).
	 */
	ret = sensor_manager_arm();
	if (ret) {
		LOG_ERR("sensor_manager_arm failed: %d", ret);
		return ret;
	}

	/* Initialize Uptime Service */
	LOG_DBG("Initializing Uptime Service");
	ret = uptime_service_init();
	if (ret) {
		LOG_ERR("Uptime Service initialization failed: %d", ret);
		return ret;
	}
	LOG_INF("Uptime Service initialized");

	/* Boot sample was taken during sensor_manager_init(); seed GATT caches. */
	ret = sensor_manager_get_data(&sensor_data);
	if (ret != 0) {
		LOG_WRN("Failed to get boot sensor data: %d", ret);
		memset(&sensor_data, 0, sizeof(sensor_data));
	}

	if ((sensor_data.valid_mask & SENSOR_BATTERY) != 0) {
		ret = ble_battery_service_update_manual(sensor_data.battery_level,
							sensor_data.battery_charging);
		if (ret != 0) {
			LOG_WRN("Failed to seed BAS from boot sample: %d", ret);
		}
	}

	ret = ess_service_update(&sensor_data);
	if (ret != 0) {
		LOG_WRN("Failed to seed ESS from boot sample: %d", ret);
	}

	ret = vendor_aq_service_update(&sensor_data);
	if (ret != 0) {
		LOG_WRN("Failed to seed vendor air-quality from boot sample: %d", ret);
	}

	/* Small delay to ensure Bluetooth stack is ready */
	LOG_DBG("Waiting for Bluetooth stack to be ready");
	k_msleep((int32_t)BT_STACK_READY_DELAY_MS);

	LOG_DBG("Starting BLE advertising");
	ret = ble_advertiser_start(&ble_data);
	if (ret) {
		LOG_ERR("Failed to start BLE advertising: %d", ret);
		return ret;
	}
	LOG_INF("BLE advertising started");

	/* Print GPIO pin states again - after GPIO hogs should be applied */
	LOG_INF("=== GPIO States AFTER hog initialization delay ===");
	board_print_pin_states();

	LOG_INF("System initialized - advertising (sensor sampling on connect)");

	return 0;
}
