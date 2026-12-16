// The native USB socket as one binary-safe CDC ACM serial port (TinyUSB).
#pragma once

#include <cstddef>
#include <cstdint>

void usbLinkInit();
bool usbLinkMounted();
void usbLinkSend(const uint8_t* data, size_t length);
