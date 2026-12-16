#include "Bridge.h"
#include "BleLink.h"
#include "ConfigConsole.h"
#include "Display.h"
#include "QSOInfo.h"
#include "Settings.h"
#include "UsbLink.h"

#include "sdkconfig.h"

#include "driver/gpio.h"
#include "driver/uart.h"
#include "esp_log.h"
#include "esp_system.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"
#include "hal/usb_wrap_ll.h"
#include "soc/rtc_cntl_reg.h"
#include "soc/usb_wrap_struct.h"

#include <atomic>
#include <cstdio>
#include <cstring>

static const char* TAG = "bridge";

static const uart_port_t MODEM_UART = UART_NUM_1;
static const gpio_num_t  BOOT0_PIN  = (gpio_num_t)CONFIG_BRIDGE_MODEM_BOOT0_GPIO;
static const gpio_num_t  NRST_PIN   = (gpio_num_t)CONFIG_BRIDGE_MODEM_NRST_GPIO;

static const uint8_t MMDVM_FRAME_START = 0xE0U;   // every MMDVM frame starts with this
static const uint8_t KISS_FEND          = 0xC0U;   // and every KISS frame with this

static const int64_t PASS_IDLE_US        = 10000000;   // DTR and RTS both released this long: leave the flash mode
static const int64_t REBOOT_DELAY_US     = 300000;     // lets the SET_LINE_CODING request complete first
static const int64_t BOND_CLEAR_HOLD_US  = 5000000;

// ---- who has the modem -------------------------------------------------------------------------------------------------------------------------------
// One host at a time: two hosts talking to one modem would interleave their frames. The first link to send a modem frame (it starts with 0xE0 for MMDVM or
// 0xC0 for KISS) takes the modem and keeps it until it disconnects (Bluetooth disconnect, USB unplugged or the port closed). Whatever the other link sends
// meanwhile is dropped. The modem's output goes to the owner only.
// While nobody owns the modem, bytes that do not start a modem frame are the settings console's (ConfigConsole.cpp) and never reach the modem.
static SemaphoreHandle_t  s_mutex;          // the owner, the QSO parser and the UART writes
static std::atomic<Link>  s_owner{Link::NONE};
static bool               s_mmdvm = true;   // the owner speaks MMDVM (so the OLED parser runs) and not KISS
static unsigned           s_dropped = 0U;
static CQSOInfo           s_qso;
static std::atomic<bool>  s_bleConnected{false};

// ---- remote control from the USB CDC port (the same as the RP2350 bridge, so the ESP32-P4 host's modem flashing works unchanged) ----------------------
// 1200 baud: reboot into the ESP32-S3's ROM download mode (the usual "touch"), so the bridge firmware can be updated with esptool / idf.py without
//   pressing BOOT. The S3 then shows up as its USB-Serial-JTAG port (303A:1001).
// 8E1 (EVEN parity, any speed, normally 115200): the STM32 BOOTLOADER PASS-THROUGH MODE, for flashing the modem's firmware (ST AN3155 runs at 8E1), e.g.
//   with stm32flash or the P4 host's web page. In it the UART gets the baud rate and even parity, DTR drives the STM32's BOOT0 (asserted = high) and RTS
//   its NRST (asserted = low), bytes pass unchanged both ways, the display parsing stops and Bluetooth is locked out. Setting the line coding back to 8N1
//   (or a USB disconnect, or DTR and RTS both released for 10 s) leaves it: UART 8N1 at the normal speed, BOOT0 low, NRST pulsed so the modem runs
//   normally. Normal operation (8N1, whatever the host does with DTR/RTS) never touches BOOT0 or NRST.
static std::atomic<bool>     s_passthrough{false};
static std::atomic<bool>     s_wantPass{false};
static std::atomic<bool>     s_wantNormal{false};
static std::atomic<uint32_t> s_passBaud{115200U};
static std::atomic<bool>     s_dtr{false}, s_rts{false};
static std::atomic<int64_t>  s_linesIdleSince{0};
static std::atomic<int64_t>  s_rebootAt{0};

const char* linkName(Link link)
{
	switch (link) {
	case Link::USB: return "USB";
	case Link::BLE: return "Bluetooth";
	default:        return "none";
	}
}

static void lock()   { ::xSemaphoreTake(s_mutex, portMAX_DELAY); }
static void unlock() { ::xSemaphoreGive(s_mutex); }

// ---- the STM32's BOOT0 and NRST --------------------------------------------------------------------------------------------------------------------------
static void applyLines()
{
	// DTR = BOOT0 (asserted = high); RTS = NRST (asserted = pull it low, otherwise let go of it: NRST is open drain)
	::gpio_set_level(BOOT0_PIN, s_dtr ? 1 : 0);
	::gpio_set_level(NRST_PIN, s_rts ? 0 : 1);
}

static void pulseReset()
{
	::gpio_set_level(NRST_PIN, 0);
	::vTaskDelay(pdMS_TO_TICKS(50));
	::gpio_set_level(NRST_PIN, 1);
}

static void setupModemPins()
{
	gpio_config_t boot0 = {};
	boot0.pin_bit_mask = 1ULL << BOOT0_PIN;
	boot0.mode = GPIO_MODE_OUTPUT;
	::gpio_set_level(BOOT0_PIN, 0);
	::gpio_config(&boot0);
	::gpio_set_level(BOOT0_PIN, 0);

	gpio_config_t nrst = {};
	nrst.pin_bit_mask = 1ULL << NRST_PIN;
	nrst.mode = GPIO_MODE_INPUT_OUTPUT_OD;
	nrst.pull_up_en = GPIO_PULLUP_ENABLE;
	::gpio_set_level(NRST_PIN, 1);
	::gpio_config(&nrst);
	::gpio_set_level(NRST_PIN, 1);

#if defined(CONFIG_BRIDGE_RESET_MODEM_AT_BOOT)
	pulseReset();
#endif
}

// ---- the modem's output ------------------------------------------------------------------------------------------------------------------------------
static void modemRxTask(void*)
{
	uint8_t buffer[256U];

	for (;;) {
		int n = ::uart_read_bytes(MODEM_UART, buffer, sizeof(buffer), pdMS_TO_TICKS(2));
		if (n <= 0)
			continue;

		if (s_passthrough) {
			usbLinkSend(buffer, size_t(n));
			continue;
		}

		switch (s_owner.load()) {
		case Link::USB: usbLinkSend(buffer, size_t(n)); break;
		case Link::BLE: bleLinkSend(buffer, size_t(n)); break;
		default: break;   // no host: nobody asked, so nobody gets it (no stale replies for a host that attaches later)
		}
	}
}

// ---- the hosts' output -------------------------------------------------------------------------------------------------------------------------------
void bridgeFromHost(Link link, const uint8_t* data, size_t length)
{
	if (length == 0U)
		return;

	lock();

	if (s_passthrough) {
		// the flash mode belongs to the USB host that asked for it
		if (link == Link::USB)
			::uart_write_bytes(MODEM_UART, data, length);
		unlock();
		return;
	}

	Link owner = s_owner.load();

	if (owner == Link::NONE && (data[0U] == MMDVM_FRAME_START || data[0U] == KISS_FEND)) {
		s_owner = owner = link;
		s_mmdvm = data[0U] == MMDVM_FRAME_START;
		s_dropped = 0U;
		s_qso.resync();
		s_qso.setKiss(!s_mmdvm, settings().modemBaud);
		ESP_LOGI(TAG, "modem taken by %s (%s)", linkName(link), s_mmdvm ? "MMDVM" : "KISS");
	}

	if (owner == link) {
		::uart_write_bytes(MODEM_UART, data, length);
		if (s_mmdvm) {
			for (size_t i = 0U; i < length; i++)
				s_qso.write(data[i]);
		}
		unlock();
		return;
	}

	if (owner != Link::NONE) {
		if (s_dropped++ % 100U == 0U)
			ESP_LOGW(TAG, "the modem is in use by %s: dropping data from %s", linkName(owner), linkName(link));
		unlock();
		return;
	}

	unlock();
	configInput(link, data, length);   // nobody has the modem and this is not a modem frame
}

static void releaseOwner(const char* why)
{
	Link owner = s_owner.exchange(Link::NONE);
	s_qso.setKiss(false);
	if (owner != Link::NONE)
		ESP_LOGI(TAG, "modem released by %s (%s)", linkName(owner), why);
}

void bridgeLinkDown(Link link)
{
	lock();
	if (s_owner == link)
		releaseOwner("disconnected");
	unlock();

	if (link == Link::USB && s_passthrough)
		s_wantNormal = true;
}

void bridgeBleConnected(bool connected)
{
	s_bleConnected = connected;
}

// ---- USB CDC control requests (from the TinyUSB task) ------------------------------------------------------------------------------------------------
void bridgeUsbLineCoding(uint32_t baud, uint8_t parity)
{
	if (baud == 1200U) {
		s_rebootAt = ::esp_timer_get_time() + REBOOT_DELAY_US;
		return;
	}

	if (parity == 2U /* even */) {
		s_passBaud = baud;
		s_wantNormal = false;
		s_wantPass = true;
	} else {
		s_wantPass = false;
		s_wantNormal = true;
	}
}

void bridgeUsbLineState(bool dtr, bool rts)
{
	const bool wasDtr = s_dtr.exchange(dtr);
	s_rts = rts;

	// the host closed the port (DTR drops): it has finished with the modem
	if (wasDtr && !dtr && !s_passthrough) {
		lock();
		if (s_owner == Link::USB)
			releaseOwner("USB port closed");
		unlock();
	}

	if (!dtr && !rts)
		s_linesIdleSince = ::esp_timer_get_time();
	// at once, not at the next poll: stm32flash's init sequences are timed by the host
	if (s_passthrough)
		applyLines();
}

// ---- the flash mode ----------------------------------------------------------------------------------------------------------------------------------
static void showFlashMode(uint32_t baud)
{
	DisplayInfo info = displayBlank();
	::snprintf(info.lines[2], sizeof(info.lines[2]), "  MODEM FLASH MODE");
	::snprintf(info.lines[3], sizeof(info.lines[3]), "STM32 bootloader");
	::snprintf(info.lines[4], sizeof(info.lines[4]), "USB %u 8E1", unsigned(baud));
	displayOverlay(info, 0U);
}

static void enterPassthrough()
{
	const uint32_t baud = s_passBaud;
	lock();
	::uart_wait_tx_done(MODEM_UART, pdMS_TO_TICKS(100));
	::uart_set_baudrate(MODEM_UART, baud);
	::uart_set_parity(MODEM_UART, UART_PARITY_EVEN);
	::uart_flush_input(MODEM_UART);
	releaseOwner("modem flash mode");
	s_owner = Link::USB;
	s_passthrough = true;
	s_linesIdleSince = ::esp_timer_get_time();
	applyLines();
	unlock();

	ESP_LOGW(TAG, "STM32 bootloader pass-through at %u 8E1", unsigned(baud));
	showFlashMode(baud);
}

static void leavePassthrough(const char* why)
{
	lock();
	s_passthrough = false;
	::uart_wait_tx_done(MODEM_UART, pdMS_TO_TICKS(100));
	::uart_set_baudrate(MODEM_UART, settings().modemBaud);
	::uart_set_parity(MODEM_UART, UART_PARITY_DISABLE);

	// normal run: BOOT0 low, NRST pulsed low for 50 ms and released
	::gpio_set_level(BOOT0_PIN, 0);
	pulseReset();
	::uart_flush_input(MODEM_UART);

	s_owner = Link::NONE;
	s_qso.resync();
	s_qso.showIdle();
	unlock();

	ESP_LOGW(TAG, "left the STM32 bootloader pass-through (%s); the modem was reset", why);
	displayOverlayClear();
}

// ---- the 1200 baud touch -----------------------------------------------------------------------------------------------------------------------------
static void rebootToDownloadMode()
{
	ESP_LOGW(TAG, "1200 baud: rebooting into the ROM download mode");
	::vTaskDelay(pdMS_TO_TICKS(20));

	// Make the PC see a disconnect (both data lines pulled down by the PHY), detach the USB-OTG pads, hand the PHY back to the USB-Serial-JTAG
	// controller that the ROM's download mode uses (these RTC registers survive the restart) and ask the ROM for the download mode on the next boot.
	usb_wrap_pull_override_vals_t pulls = {};
	pulls.dp_pu = false;
	pulls.dm_pu = false;
	pulls.dp_pd = true;
	pulls.dm_pd = true;
	::usb_wrap_ll_phy_enable_pull_override(&USB_WRAP, &pulls);
	::vTaskDelay(pdMS_TO_TICKS(100));
	::usb_wrap_ll_phy_enable_pad(&USB_WRAP, false);
	CLEAR_PERI_REG_MASK(RTC_CNTL_USB_CONF_REG, RTC_CNTL_SW_HW_USB_PHY_SEL | RTC_CNTL_SW_USB_PHY_SEL | RTC_CNTL_USB_PAD_ENABLE);

	REG_WRITE(RTC_CNTL_OPTION1_REG, RTC_CNTL_FORCE_DOWNLOAD_BOOT);
	::esp_restart();
}

// ---- the idle screen's status line -------------------------------------------------------------------------------------------------------------------
static void updateStatus()
{
	static char shown[DISPLAY_LINE_CHARS + 1U] = "?";
	char text[DISPLAY_LINE_CHARS + 1U];

	switch (s_owner.load()) {
	case Link::USB: ::snprintf(text, sizeof(text), "Host: USB"); break;
	case Link::BLE: ::snprintf(text, sizeof(text), "Host: Bluetooth"); break;
	default:
		if (s_bleConnected)
			::snprintf(text, sizeof(text), "Bluetooth connected");
		else if (usbLinkMounted())
			::snprintf(text, sizeof(text), "USB connected");
		else
			::snprintf(text, sizeof(text), "Waiting for host");
		break;
	}

	if (::strcmp(text, shown) == 0)
		return;
	::strcpy(shown, text);

	lock();
	s_qso.setStatus(text);
	unlock();
}

// ---- the boot button: hold it for 5 s to forget the Bluetooth bonds ----------------------------------------------------------------------------------
static void pollButton(int64_t now)
{
#if defined(CONFIG_BRIDGE_BLE_ENABLE) && CONFIG_BRIDGE_BOOT_BUTTON_GPIO >= 0
	static int64_t pressedAt = 0;
	static bool    done = false;

	if (::gpio_get_level((gpio_num_t)CONFIG_BRIDGE_BOOT_BUTTON_GPIO) != 0) {
		pressedAt = 0;
		done = false;
		return;
	}
	if (pressedAt == 0)
		pressedAt = now;
	if (!done && now - pressedAt >= BOND_CLEAR_HOLD_US) {
		done = true;
		bleLinkClearBonds();
	}
#endif
}

void bridgePoll()
{
	const int64_t now = ::esp_timer_get_time();

	if (s_wantPass.exchange(false)) {
		if (!s_passthrough) {
			enterPassthrough();
		} else {
			// a new speed while already in the mode
			const uint32_t baud = s_passBaud;
			lock();
			::uart_set_baudrate(MODEM_UART, baud);
			unlock();
			showFlashMode(baud);
		}
	}

	if (s_wantNormal.exchange(false) && s_passthrough)
		leavePassthrough("8N1 set or USB disconnected");

	// a host that vanished without a disconnect: DTR and RTS both released for 10 s
	if (s_passthrough && !s_dtr && !s_rts && now - s_linesIdleSince > PASS_IDLE_US)
		leavePassthrough("DTR and RTS released for 10 s");

	// USB unplugged or the PC went to sleep
	static bool mounted = false;
	const bool m = usbLinkMounted();
	if (mounted && !m)
		bridgeLinkDown(Link::USB);
	mounted = m;

	const int64_t rebootAt = s_rebootAt;
	if (rebootAt != 0 && now >= rebootAt)
		rebootToDownloadMode();   // does not return

	pollButton(now);
	updateStatus();
}

void bridgeSetModemBaud(uint32_t baud)
{
	lock();
	if (!s_passthrough)   // the flash mode has its own speed; the normal one is restored when it ends
		::uart_set_baudrate(MODEM_UART, baud);
	unlock();
}

void bridgeInit()
{
	s_mutex = ::xSemaphoreCreateMutex();
	configInit();

	setupModemPins();

	uart_config_t config = {};
	config.baud_rate = settings().modemBaud;
	config.data_bits = UART_DATA_8_BITS;
	config.parity = UART_PARITY_DISABLE;
	config.stop_bits = UART_STOP_BITS_1;
	config.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
	config.source_clk = UART_SCLK_DEFAULT;
	ESP_ERROR_CHECK(::uart_driver_install(MODEM_UART, 4096, 4096, 0, nullptr, 0));
	ESP_ERROR_CHECK(::uart_param_config(MODEM_UART, &config));
	ESP_ERROR_CHECK(::uart_set_pin(MODEM_UART, CONFIG_BRIDGE_MODEM_TX_GPIO, CONFIG_BRIDGE_MODEM_RX_GPIO, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE));
	// the RX line idles high when the hat is fitted; the pull-up keeps it quiet when it is not
	::gpio_set_pull_mode((gpio_num_t)CONFIG_BRIDGE_MODEM_RX_GPIO, GPIO_PULLUP_ONLY);

#if defined(CONFIG_BRIDGE_BLE_ENABLE) && CONFIG_BRIDGE_BOOT_BUTTON_GPIO >= 0
	gpio_config_t button = {};
	button.pin_bit_mask = 1ULL << CONFIG_BRIDGE_BOOT_BUTTON_GPIO;
	button.mode = GPIO_MODE_INPUT;
	button.pull_up_en = GPIO_PULLUP_ENABLE;
	::gpio_config(&button);
#endif

	s_qso.showIdle();

	// the modem's output has the highest priority of the bridge's tasks; core 1, away from the Bluetooth controller and TinyUSB
	::xTaskCreatePinnedToCore(modemRxTask, "modem_rx", 4096U, nullptr, 12U, nullptr, 1);
}
