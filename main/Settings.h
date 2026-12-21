// Settings kept in NVS, with the menuconfig values as their defaults. Changed from the config console (ConfigConsole.cpp).
#pragma once

#include <cstdint>

enum class BleSecurity : uint8_t {
	FIXED,    // a fixed passkey, shown on the OLED (when there is one) and typed on the client
	RANDOM,   // a new passkey each time, shown only on the OLED
	NONE      // no pairing: anyone in range can use the modem
};

static const unsigned SETTINGS_NAME_MAX = 20U;

struct Settings {
	uint32_t    modemBaud;
	uint32_t    blePasskey;
	BleSecurity bleSecurity;
	char        bleName[SETTINGS_NAME_MAX + 1U];
	bool        displayRotate;   // turn the OLED picture upside down (180 degrees)
};

// Call once, after nvs_flash_init().
void settingsInit();

const Settings& settings();

// Validates and stores one setting. Returns nullptr on success or a message saying what is wrong.
const char* settingsSet(const char* key, const char* value);

// Back to the menuconfig defaults.
void settingsFactory();

// Prints one setting as text; false if there is no such key.
bool settingsGet(const char* key, char* output, unsigned length);

const char* settingsKeys();   // "baud passkey pairing name rotate"
