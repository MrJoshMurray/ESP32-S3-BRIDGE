// Bluetooth LE serial link: the Nordic UART Service (NUS), which most BLE serial apps and tools speak.
//   service 6E400001-B5A3-F393-E0A9-E50E24DCCA9E
//   RX      6E400002-...  write / write without response: bytes for the modem
//   TX      6E400003-...  notify: bytes from the modem
#pragma once

#include <cstddef>
#include <cstdint>

void bleLinkInit();
void bleLinkSend(const uint8_t* data, size_t length);
void bleLinkClearBonds();
// A connected client that has paired as the pairing setting demands (always false with no pairing).
bool bleLinkAuthenticated();
