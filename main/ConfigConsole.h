// A line-oriented text console for the bridge's own settings, on the same USB / Bluetooth byte streams as the modem traffic.
// It is only reachable while no link owns the modem, and only for bytes that do not start an MMDVM (0xE0) or KISS (0xC0)
// frame, so it can never be confused with modem data. Type "help".
#pragma once

#include "Bridge.h"

#include <cstddef>
#include <cstdint>

void configInit();

// Bytes from a link that does not have the modem and that are not the start of a modem frame.
void configInput(Link link, const uint8_t* data, size_t length);
