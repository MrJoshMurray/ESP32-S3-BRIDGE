#include "UsbLink.h"
#include "Bridge.h"
#include "Version.h"

#include "sdkconfig.h"

#include "esp_log.h"
#include "esp_mac.h"
#include "tinyusb.h"
#include "tusb_cdc_acm.h"

#include <cstdio>

static const char* TAG = "usb";

static const tusb_desc_device_t DEVICE_DESCRIPTOR = {
	.bLength            = sizeof(tusb_desc_device_t),
	.bDescriptorType    = TUSB_DESC_DEVICE,
	.bcdUSB             = 0x0200,
	.bDeviceClass       = TUSB_CLASS_MISC,
	.bDeviceSubClass    = MISC_SUBCLASS_COMMON,
	.bDeviceProtocol    = MISC_PROTOCOL_IAD,
	.bMaxPacketSize0    = CFG_TUD_ENDPOINT0_SIZE,
	.idVendor           = 0x303A,            // Espressif
	.idProduct          = CONFIG_BRIDGE_USB_PID,
	.bcdDevice          = (BRIDGE_VERSION_MAJOR << 8) | BRIDGE_VERSION_MINOR,
	.iManufacturer      = 1,
	.iProduct           = 2,
	.iSerialNumber      = 3,
	.bNumConfigurations = 1,
};

// A serial number from the MAC address, so that several bridges get their own /dev/serial/by-id names.
static char s_serial[13];

static const char* s_strings[] = {
	"\x09\x04",                                         // 0: English (0x0409)
	"ESP32-S3-BRIDGE",                                  // 1: manufacturer
	"ESP32-S3-BRIDGE",                                  // 2: product (no version: it is in the by-id name, which should stay stable)
	s_serial,                                           // 3: serial number
	"ESP32-S3-BRIDGE",                                  // 4: the CDC interface
};

static void onRx(int itf, cdcacm_event_t* event)
{
	uint8_t buffer[CONFIG_TINYUSB_CDC_RX_BUFSIZE];
	size_t  count = 0U;

	for (;;) {
		if (::tinyusb_cdcacm_read((tinyusb_cdcacm_itf_t)itf, buffer, sizeof(buffer), &count) != ESP_OK || count == 0U)
			return;
		bridgeFromHost(Link::USB, buffer, count);
	}
}

static void onLineState(int itf, cdcacm_event_t* event)
{
	bridgeUsbLineState(event->line_state_changed_data.dtr, event->line_state_changed_data.rts);
}

static void onLineCoding(int itf, cdcacm_event_t* event)
{
	const cdc_line_coding_t* coding = event->line_coding_changed_data.p_line_coding;
	ESP_LOGI(TAG, "line coding %u %u%c%u", unsigned(coding->bit_rate), unsigned(coding->data_bits), "NOEMS"[coding->parity % 5U],
	         coding->stop_bits == 0U ? 1U : 2U);
	bridgeUsbLineCoding(coding->bit_rate, coding->parity);
}

void usbLinkInit()
{
	uint8_t mac[6];
	::esp_read_mac(mac, ESP_MAC_WIFI_STA);
	::snprintf(s_serial, sizeof(s_serial), "%02X%02X%02X%02X%02X%02X", mac[0], mac[1], mac[2], mac[3], mac[4], mac[5]);

	tinyusb_config_t config = {};
	config.device_descriptor = &DEVICE_DESCRIPTOR;
	config.string_descriptor = s_strings;
	config.string_descriptor_count = sizeof(s_strings) / sizeof(s_strings[0]);
	config.external_phy = false;
	config.configuration_descriptor = nullptr;   // the default: one CDC ACM interface (CONFIG_TINYUSB_CDC_COUNT)
	ESP_ERROR_CHECK(::tinyusb_driver_install(&config));

	tinyusb_config_cdcacm_t acm = {};
	acm.usb_dev = TINYUSB_USBDEV_0;
	acm.cdc_port = TINYUSB_CDC_ACM_0;
	acm.callback_rx = onRx;
	acm.callback_rx_wanted_char = nullptr;
	acm.callback_line_state_changed = onLineState;
	acm.callback_line_coding_changed = onLineCoding;
	ESP_ERROR_CHECK(::tusb_cdc_acm_init(&acm));

	ESP_LOGI(TAG, "USB CDC ready (303A:%04X, serial %s)", CONFIG_BRIDGE_USB_PID, s_serial);
}

bool usbLinkMounted()
{
	return ::tud_mounted();
}

void usbLinkSend(const uint8_t* data, size_t length)
{
	if (!::tud_mounted())
		return;

	// What does not fit in the TX FIFO is dropped: a host that does not read cannot hold up the modem.
	::tinyusb_cdcacm_write_queue(TINYUSB_CDC_ACM_0, data, length);
	::tinyusb_cdcacm_write_flush(TINYUSB_CDC_ACM_0, 0);
}
