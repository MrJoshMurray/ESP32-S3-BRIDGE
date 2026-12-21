// Non-blocking 128x64 I2C OLED output in MMDVMHost's OLED layout: a 128x16 mode logo across the top and six text lines
// (OLED_LINE1..6 at y = 8, 18, 28, 37, 47, 57). Rendering and the I2C transfers run in their own low priority task, so
// they never hold up the modem traffic.
#pragma once

#include <cstdint>

static const unsigned DISPLAY_LINE_CHARS = 21U;   // 6 px per character
static const unsigned DISPLAY_LINES      = 6U;

enum class DISPLAY_LOGO : uint8_t {
	MMDVM,           // idle and every mode without a logo of its own
	DMR,
	DSTAR,
	KISS             // a KISS host has the modem
};

struct DisplayInfo {
	DISPLAY_LOGO logo;
	char         lines[DISPLAY_LINES][DISPLAY_LINE_CHARS + 1U];   // [0] = OLED_LINE1; "" = blank
};

DisplayInfo displayBlank();

// rotate180 turns the picture upside down, for a hat mounted the other way up. Changeable at any time.
bool displayInit(bool rotate180);
void displaySetRotate(bool rotate180);

// The normal screen (idle or the current call), from the QSO information.
void displayUpdate(const DisplayInfo& info);

// A screen shown over the normal one (modem flash mode, Bluetooth pairing, ...). timeoutMs = 0 keeps it until
// displayOverlayClear(); otherwise the normal screen returns after that long.
void displayOverlay(const DisplayInfo& info, uint32_t timeoutMs);
void displayOverlayClear();
