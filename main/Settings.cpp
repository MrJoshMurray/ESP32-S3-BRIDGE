#include "Settings.h"

#include "sdkconfig.h"

#include "esp_log.h"
#include "nvs.h"

#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static const char* TAG = "settings";
static const char* NAMESPACE = "bridge";

static const uint32_t BAUD_MIN = 1200U;
static const uint32_t BAUD_MAX = 2000000U;

static Settings s_settings;

static void defaults(Settings& s)
{
	s.modemBaud = CONFIG_BRIDGE_MODEM_BAUD;

#if defined(CONFIG_BRIDGE_BLE_PASSKEY)
	s.blePasskey = CONFIG_BRIDGE_BLE_PASSKEY;
#else
	s.blePasskey = 123456U;
#endif

#if defined(CONFIG_BRIDGE_BLE_SECURITY_NONE)
	s.bleSecurity = BleSecurity::NONE;
#elif defined(CONFIG_BRIDGE_BLE_SECURITY_RANDOM)
	s.bleSecurity = BleSecurity::RANDOM;
#else
	s.bleSecurity = BleSecurity::FIXED;
#endif

#if defined(CONFIG_BRIDGE_BLE_NAME)
	::snprintf(s.bleName, sizeof(s.bleName), "%s", CONFIG_BRIDGE_BLE_NAME);
#else
	::snprintf(s.bleName, sizeof(s.bleName), "ESP32-S3-BRIDGE");
#endif

#if defined(CONFIG_BRIDGE_DISPLAY_ROTATE)
	s.displayRotate = true;
#else
	s.displayRotate = false;
#endif
}

static const char* securityText(BleSecurity security)
{
	switch (security) {
	case BleSecurity::RANDOM: return "random";
	case BleSecurity::NONE:   return "none";
	default:                  return "fixed";
	}
}

static bool parseNumber(const char* text, uint32_t& value)
{
	if (text == nullptr || *text == '\0')
		return false;

	char* end = nullptr;
	unsigned long number = ::strtoul(text, &end, 10);
	if (*end != '\0' || number > 0xFFFFFFFFUL)
		return false;

	value = uint32_t(number);
	return true;
}

static bool validName(const char* name)
{
	const size_t length = ::strlen(name);
	if (length == 0U || length > SETTINGS_NAME_MAX)
		return false;

	for (size_t i = 0U; i < length; i++) {
		const char c = name[i];
		if (!::isalnum((unsigned char)c) && c != '-' && c != '_' && c != '.')
			return false;
	}
	return true;
}

static void store(const char* key, uint32_t number, const char* text)
{
	nvs_handle_t handle;
	if (::nvs_open(NAMESPACE, NVS_READWRITE, &handle) != ESP_OK) {
		ESP_LOGE(TAG, "cannot open NVS to store %s", key);
		return;
	}

	esp_err_t err = text != nullptr ? ::nvs_set_str(handle, key, text) : ::nvs_set_u32(handle, key, number);
	if (err == ESP_OK)
		err = ::nvs_commit(handle);
	if (err != ESP_OK)
		ESP_LOGE(TAG, "cannot store %s: %s", key, ::esp_err_to_name(err));
	::nvs_close(handle);
}

void settingsInit()
{
	defaults(s_settings);

	nvs_handle_t handle;
	if (::nvs_open(NAMESPACE, NVS_READONLY, &handle) != ESP_OK)
		return;   // nothing stored yet

	uint32_t number = 0U;
	if (::nvs_get_u32(handle, "baud", &number) == ESP_OK && number >= BAUD_MIN && number <= BAUD_MAX)
		s_settings.modemBaud = number;
	if (::nvs_get_u32(handle, "passkey", &number) == ESP_OK && number <= 999999U)
		s_settings.blePasskey = number;
	if (::nvs_get_u32(handle, "pairing", &number) == ESP_OK && number <= uint32_t(BleSecurity::NONE))
		s_settings.bleSecurity = BleSecurity(number);
	if (::nvs_get_u32(handle, "rotate", &number) == ESP_OK && (number == 0U || number == 180U))
		s_settings.displayRotate = number == 180U;

	char name[SETTINGS_NAME_MAX + 1U];
	size_t size = sizeof(name);
	if (::nvs_get_str(handle, "name", name, &size) == ESP_OK && validName(name))
		::snprintf(s_settings.bleName, sizeof(s_settings.bleName), "%s", name);

	::nvs_close(handle);
}

const Settings& settings()
{
	return s_settings;
}

const char* settingsKeys()
{
	return "baud passkey pairing name rotate";
}

bool settingsGet(const char* key, char* output, unsigned length)
{
	if (::strcmp(key, "baud") == 0)
		::snprintf(output, length, "%u", unsigned(s_settings.modemBaud));
	else if (::strcmp(key, "passkey") == 0)
		::snprintf(output, length, "%06u", unsigned(s_settings.blePasskey));
	else if (::strcmp(key, "pairing") == 0)
		::snprintf(output, length, "%s", securityText(s_settings.bleSecurity));
	else if (::strcmp(key, "name") == 0)
		::snprintf(output, length, "%s", s_settings.bleName);
	else if (::strcmp(key, "rotate") == 0)
		::snprintf(output, length, "%u", s_settings.displayRotate ? 180U : 0U);
	else
		return false;
	return true;
}

const char* settingsSet(const char* key, const char* value)
{
	uint32_t number = 0U;

	if (::strcmp(key, "baud") == 0) {
		if (!parseNumber(value, number) || number < BAUD_MIN || number > BAUD_MAX)
			return "baud must be 1200 to 2000000";
		s_settings.modemBaud = number;
		store("baud", number, nullptr);
		return nullptr;
	}

	if (::strcmp(key, "passkey") == 0) {
		if (::strlen(value) != 6U || !parseNumber(value, number))
			return "passkey must be 6 digits";
		s_settings.blePasskey = number;
		store("passkey", number, nullptr);
		return nullptr;
	}

	if (::strcmp(key, "pairing") == 0) {
		BleSecurity security;
		if (::strcmp(value, "fixed") == 0)
			security = BleSecurity::FIXED;
		else if (::strcmp(value, "random") == 0)
			security = BleSecurity::RANDOM;
		else if (::strcmp(value, "none") == 0)
			security = BleSecurity::NONE;
		else
			return "pairing must be fixed, random or none";
		s_settings.bleSecurity = security;
		store("pairing", uint32_t(security), nullptr);
		return nullptr;
	}

	if (::strcmp(key, "name") == 0) {
		if (!validName(value))
			return "name must be 1 to 20 letters, digits, - _ or .";
		::snprintf(s_settings.bleName, sizeof(s_settings.bleName), "%s", value);
		store("name", 0U, value);
		return nullptr;
	}

	if (::strcmp(key, "rotate") == 0) {
		if (!parseNumber(value, number) || (number != 0U && number != 180U))
			return "rotate must be 0 or 180";
		s_settings.displayRotate = number == 180U;
		store("rotate", number, nullptr);
		return nullptr;
	}

	return "unknown setting";
}

void settingsFactory()
{
	nvs_handle_t handle;
	if (::nvs_open(NAMESPACE, NVS_READWRITE, &handle) == ESP_OK) {
		::nvs_erase_all(handle);
		::nvs_commit(handle);
		::nvs_close(handle);
	}
	defaults(s_settings);
}
