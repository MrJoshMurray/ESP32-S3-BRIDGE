#include "ConfigConsole.h"
#include "BleLink.h"
#include "Display.h"
#include "Settings.h"
#include "UsbLink.h"
#include "Version.h"

#include "esp_log.h"
#include "esp_system.h"
#include "freertos/FreeRTOS.h"
#include "freertos/semphr.h"
#include "freertos/task.h"

#include <cstdarg>
#include <cstdio>
#include <cstring>


static const size_t CONSOLE_LINE_MAX = 96U;

struct Line {
	char     text[CONSOLE_LINE_MAX];
	size_t   length;
	bool     afterCR;     // the last byte was a CR, so an LF straight after it is the second half of CR LF
	uint8_t  escape;      // 0 = none, 1 = after ESC, 2 = inside ESC [ ... (arrow keys and the like)
};

static SemaphoreHandle_t s_mutex;
static Line              s_lines[2];   // one per link

void configInit()
{
	s_mutex = ::xSemaphoreCreateMutex();
}

static void emit(Link link, const char* text, size_t length)
{
	if (link == Link::USB)
		usbLinkSend((const uint8_t*)text, length);
	else if (link == Link::BLE)
		bleLinkSend((const uint8_t*)text, length);
}

static void reply(Link link, const char* format, ...)
{
	char    text[160U];
	va_list args;
	va_start(args, format);
	int n = ::vsnprintf(text, sizeof(text) - 2U, format, args);
	va_end(args);
	if (n < 0)
		return;
	if (size_t(n) > sizeof(text) - 3U)
		n = int(sizeof(text) - 3U);
	text[n++] = '\r';
	text[n++] = '\n';
	emit(link, text, size_t(n));
}

static void showSetting(Link link, const char* key)
{
	char value[SETTINGS_NAME_MAX + 8U];
	if (settingsGet(key, value, sizeof(value)))
		reply(link, "%s=%s", key, value);
}

static void command(Link link, char* line)
{
	// "command", "key", "the rest of the line"
	char* words[3] = {nullptr, nullptr, nullptr};
	char* p = line;
	for (unsigned i = 0U; i < 3U; i++) {
		while (*p == ' ' || *p == '\t')
			p++;
		if (*p == '\0')
			break;
		words[i] = p;
		if (i == 2U)
			break;   // the value is the rest of the line
		while (*p != '\0' && *p != ' ' && *p != '\t')
			p++;
		if (*p != '\0')
			*p++ = '\0';
	}
	if (words[2] != nullptr) {
		char* end = words[2] + ::strlen(words[2]);
		while (end > words[2] && (end[-1] == ' ' || end[-1] == '\t'))
			*--end = '\0';
	}

	const char* cmd = words[0];
	if (cmd == nullptr)
		return;

	if (::strcmp(cmd, "help") == 0 || ::strcmp(cmd, "?") == 0) {
		reply(link, "get [setting]");
		reply(link, "set <setting> <value>   settings: %s", settingsKeys());
		reply(link, "  baud 1200-2000000 | passkey 6 digits | pairing fixed/random/none | name text | rotate 0/180");
		reply(link, "clearbonds   forget every paired Bluetooth client");
		reply(link, "factory      back to the built-in defaults");
		reply(link, "reboot       needed for passkey, pairing and name; baud and rotate apply at once");
		reply(link, "version");
	} else if (::strcmp(cmd, "version") == 0) {
		reply(link, "ESP32-S3-BRIDGE v%s", BRIDGE_VERSION_STRING);
	} else if (::strcmp(cmd, "get") == 0) {
		if (words[1] == nullptr) {
			showSetting(link, "baud");
			showSetting(link, "passkey");
			showSetting(link, "pairing");
			showSetting(link, "name");
			showSetting(link, "rotate");
		} else {
			char value[SETTINGS_NAME_MAX + 8U];
			if (settingsGet(words[1], value, sizeof(value)))
				reply(link, "%s=%s", words[1], value);
			else
				reply(link, "error: unknown setting");
		}
	} else if (::strcmp(cmd, "set") == 0) {
		if (words[1] == nullptr || words[2] == nullptr) {
			reply(link, "error: set <setting> <value>");
			return;
		}
		const char* error = settingsSet(words[1], words[2]);
		if (error != nullptr) {
			reply(link, "error: %s", error);
			return;
		}
		if (::strcmp(words[1], "baud") == 0) {
			bridgeSetModemBaud(settings().modemBaud);
			reply(link, "ok");
		} else if (::strcmp(words[1], "rotate") == 0) {
			displaySetRotate(settings().displayRotate);
			reply(link, "ok");
		} else {
			reply(link, "ok (reboot to apply)");
		}
	} else if (::strcmp(cmd, "clearbonds") == 0) {
		reply(link, "ok");
		bleLinkClearBonds();
	} else if (::strcmp(cmd, "factory") == 0) {
		settingsFactory();
		bridgeSetModemBaud(settings().modemBaud);
		displaySetRotate(settings().displayRotate);
		reply(link, "ok (reboot to apply)");
	} else if (::strcmp(cmd, "reboot") == 0) {
		reply(link, "rebooting");
		::vTaskDelay(pdMS_TO_TICKS(200));   // let the reply out
		::esp_restart();
	} else {
		reply(link, "error: unknown command, try help");
	}
}

void configInput(Link link, const uint8_t* data, size_t length)
{
	if (link != Link::USB && link != Link::BLE)
		return;

	// Bluetooth without pairing is open to anyone in range: it may carry modem data if that is what the owner chose, but not
	// change the settings.
	if (link == Link::BLE && !bleLinkAuthenticated()) {
		reply(link, "error: settings need a paired Bluetooth link; use USB");
		return;
	}

	::xSemaphoreTake(s_mutex, portMAX_DELAY);

	Line& line = s_lines[link == Link::USB ? 0U : 1U];

	for (size_t i = 0U; i < length; i++) {
		const uint8_t c = data[i];

		// ESC [ A (an arrow key) and friends: swallow the whole sequence
		if (line.escape == 1U) {
			line.escape = c == '[' || c == 'O' ? 2U : 0U;
			continue;
		}
		if (line.escape == 2U) {
			if (c >= 0x40U && c <= 0x7EU)   // the final byte
				line.escape = 0U;
			continue;
		}

		// CR, LF or CR LF all end a line, and an empty one still gets its newline back
		if (c == '\n' && line.afterCR) {
			line.afterCR = false;
			continue;
		}
		line.afterCR = c == '\r';

		if (c == '\r' || c == '\n') {
			line.text[line.length] = '\0';
			line.length = 0U;
			emit(link, "\r\n", 2U);
			command(link, line.text);
		} else if (c == 0x08U || c == 0x7FU) {   // backspace or delete
			if (line.length > 0U) {
				line.length--;
				emit(link, "\b \b", 3U);
			}
		} else if (c == 0x15U || c == 0x03U) {   // Ctrl-U or Ctrl-C: drop the line
			while (line.length > 0U) {
				line.length--;
				emit(link, "\b \b", 3U);
			}
		} else if (c == 0x1BU) {
			line.escape = 1U;
		} else if (c == '\t' || (c >= 0x20U && c < 0x7FU)) {
			if (line.length < CONSOLE_LINE_MAX - 1U) {
				const char ch = c == '\t' ? ' ' : char(c);
				line.text[line.length++] = ch;
				emit(link, &ch, 1U);   // echo, for a terminal program
			}
		}
		// anything else (noise, other control characters) is ignored
	}

	::xSemaphoreGive(s_mutex);
}
