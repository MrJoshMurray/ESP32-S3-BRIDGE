# ESP32-S3-BRIDGE

Firmware for the ESP32-S3 SuperMini on the [mmdvm_hs_hat_bluetooth](https://github.com/marrold/mmdvm_hs_hat_bluetooth)
carrier. It bridges an MMDVM_HS hat, or a KISS modem, to a host over USB or Bluetooth LE. It is the ESP32-S3
version of the RP2350 bridge in `MMDVM-Project/MMDVM_HS_HAT_BLUETOOTH` and keeps its USB behaviour.

**[Web flasher](https://marrold.github.io/ESP32-S3-BRIDGE/)**: install or update the firmware, change settings, and flash the hat from your browser.

- **USB**: a binary-safe CDC ACM port straight to the modem UART (115200 8N1 by default).
- **Bluetooth LE**: the same, over the Nordic UART Service.
- **MMDVM or KISS**: told apart by a frame's first byte (`0xE0` / `0xC0`).
- **OLED**: draws `MMDVM_QSO_INFO` frames in MMDVMHost's layout, or its own screen for KISS.
- **Modem flashing**: 8E1 switches to STM32 bootloader pass-through (DTR = BOOT0, RTS = NRST).
- **Settings**: a text console on the same links.

## Wiring

| Pi header pin | ESP32-S3 | Use |
|--------------:|----------|-----|
| 8  | GPIO9 | UART1 TX to the modem |
| 10 | GPIO8 | UART1 RX from the modem |
| 38 | GPIO7 | STM32 BOOT0 |
| 40 | GPIO6 | STM32 NRST |
| 3  | GPIO12 | I2C SDA (OLED) |
| 5  | GPIO10 | I2C SCL (OLED) |

These are the GPIO numbers on the SuperMini's own silkscreen. (The carrier's KiCad footprint labels most pads wrongly, so go by the table, not the schematic symbol.) Logs are on UART0 (GPIO43/44). Pins and defaults are in `idf.py menuconfig` → **ESP32-S3-BRIDGE**.

## Bluetooth

Advertises as `ESP32-S3-BRIDGE-xxxx` (last 4 hex digits of the MAC). Service `6E400001-B5A3-F393-E0A9-E50E24DCCA9E`,
RX `…0002` (write), TX `…0003` (notify). On Linux, [ble-serial](https://github.com/Jakeler/ble-serial) makes
a pty for MMDVMHost.

A client must pair with a passkey (LE Secure Connections, MITM) before its writes reach the modem:

| Pairing | |
|---|---|
| `fixed` (default) | passkey `123456` unless changed; works without a display |
| `random` | new each time, shown only on the OLED |
| `none` | anyone in range can use the modem |

Up to 4 bonds are kept. Hold **BOOT** for 5 s to clear them.

## One host at a time

The first link to send a modem frame owns the modem until it disconnects, is unplugged or closes the port.
The other link's data is dropped. There is no idle timeout.

## Settings

While no host owns the modem, anything that isn't a modem frame goes to a text console (USB, or paired
Bluetooth). Type `help`.

| Command | |
|---|---|
| `get [setting]` | show settings |
| `set <setting> <value>` | `baud`, `passkey` (6 digits), `pairing` (`fixed`/`random`/`none`), `name`, `rotate` (`0`/`180`) |
| `clearbonds` | forget paired Bluetooth clients |
| `factory` | restore the defaults |
| `reboot` | applies `passkey`, `pairing` and `name`; `baud` and `rotate` are immediate |

Settings live in NVS and override the menuconfig defaults.

## Web installer

`site/` is a Web Serial page (Chrome or Edge) to install or update the firmware (settings are kept), change
the settings, and flash a `.bin` to the hat's STM32. CI publishes it to GitHub Pages with every tagged
release. To try it locally: `python3 -m http.server` in `site/`.

## Licence

GPLv2 (see `LICENSE`). Parts come from MMDVMHost (OLED layout and logos) and the RP2350 bridge.
