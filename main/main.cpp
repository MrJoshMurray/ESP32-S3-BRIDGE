// ESP32-S3 SuperMini on the MMDVM_HS hat carrier: a transparent bridge between the MMDVM_HS modem's UART and a host on
// USB (CDC ACM) or Bluetooth LE (Nordic UART Service), with the hat's OLED driven from MMDVM_QSO_INFO frames and the
// STM32's BOOT0/NRST under the USB host's control for flashing the modem. See README.md.

#include "BleLink.h"
#include "Bridge.h"
#include "Display.h"
#include "Settings.h"
#include "UsbLink.h"
#include "Version.h"

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "nvs_flash.h"

#include <cstdio>

static const char* TAG = "main";

extern "C" void app_main(void)
{
	ESP_LOGI(TAG, "ESP32-S3-BRIDGE v%s", BRIDGE_VERSION_STRING);

	esp_err_t err = ::nvs_flash_init();   // the Bluetooth bonds
	if (err == ESP_ERR_NVS_NO_FREE_PAGES || err == ESP_ERR_NVS_NEW_VERSION_FOUND) {
		ESP_ERROR_CHECK(::nvs_flash_erase());
		err = ::nvs_flash_init();
	}
	ESP_ERROR_CHECK(err);

	settingsInit();

	displayInit(settings().displayRotate);
	{
		DisplayInfo splash = displayBlank();
		::snprintf(splash.lines[2], sizeof(splash.lines[2]), "ESP32-S3 MMDVM_HS");
		::snprintf(splash.lines[3], sizeof(splash.lines[3]), "bridge v%s", BRIDGE_VERSION_STRING);
		displayOverlay(splash, 2000U);
	}

	bridgeInit();
	usbLinkInit();
	bleLinkInit();

	for (;;) {
		bridgePoll();
		::vTaskDelay(pdMS_TO_TICKS(5));
	}
}
