// The MMDVM_HS modem UART and the two host links (USB CDC, Bluetooth LE) that share it.
#pragma once

#include <cstddef>
#include <cstdint>

enum class Link : uint8_t {
	NONE,
	USB,
	BLE
};

const char* linkName(Link link);

void bridgeInit();

// Called from the links' own tasks with bytes for the modem.
void bridgeFromHost(Link link, const uint8_t* data, size_t length);

// A link went away (USB unplugged / unconfigured, Bluetooth disconnected).
void bridgeLinkDown(Link link);

// A new modem UART speed, from the settings.
void bridgeSetModemBaud(uint32_t baud);

// The Bluetooth connection state, for the idle screen.
void bridgeBleConnected(bool connected);

// USB CDC control requests (see Bridge.cpp for what they mean).
void bridgeUsbLineCoding(uint32_t baud, uint8_t parity);
void bridgeUsbLineState(bool dtr, bool rts);

// Timeouts, mode changes and the boot button; call every few ms from one task.
void bridgePoll();
