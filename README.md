# ESP32-S3-BRIDGE

Firmware for the ESP32-S3 SuperMini on the
[mmdvm_hs_hat_bluetooth](https://github.com/marrold/mmdvm_hs_hat_bluetooth) carrier board (the KiCad
project, with the schematic and the pinout used below). It is the ESP32-S3 version of the RP2350 bridge in
`MMDVM-Project/MMDVM_HS_HAT_BLUETOOTH` and keeps its USB behaviour, so hosts that work with that one
(MMDVM-Host, the ESP32-P4 host's modem flashing) work with this one. What's new is Bluetooth LE, KISS modems, and settings you can change over the
link.

- **USB**: the native USB-C socket is a binary-safe CDC ACM serial port that passes bytes straight
  through to the modem UART (115200 8N1 unless you change it).
- **MMDVM or KISS**: the bridge doesn't care which protocol the modem speaks. It takes the first frame
  start byte (`0xE0` MMDVM, `0xC0` KISS) from a host as that host claiming the modem. See
  [One host at a time](#one-host-at-a-time).
- **Settings**: modem baud rate, Bluetooth passkey, pairing mode and name can be changed from a text
  console on the same USB or Bluetooth link. See [Settings](#settings).
- **Bluetooth LE**: the same bridge over the Nordic UART Service. The ESP32-S3 has no Bluetooth
  Classic, so there is no SPP.
- **OLED**: with an MMDVM host, `MMDVM_QSO_INFO` (`0x91`) frames are parsed and drawn in MMDVMHost's
  layout. They are still forwarded to the modem, which ignores them. A KISS host sends no such frames, so the bridge draws
  the whole screen itself: a KISS logo, which host has the modem, and the modem speed. The idle screen also shows which
  host has the modem.
- **Modem flashing**: in 8E1 pass-through mode, DTR/RTS drive the STM32's BOOT0/NRST, so
  `stm32flash` (or the P4 host) can flash the MMDVM_HS firmware over USB.

## Wiring (from the carrier's netlist)

| Pi header pin | ESP32-S3 | Use |
|--------------:|----------|-----|
| 8  | GPIO5  | UART1 TX to the modem |
| 10 | GPIO6  | UART1 RX from the modem |
| 38 | GPIO7  | STM32 BOOT0 (push-pull, held low) |
| 40 | GPIO8  | STM32 NRST (open drain, pulsed at power on) |
| 3  | GPIO2  | I2C SDA to the OLED |
| 5  | GPIO4  | I2C SCL to the OLED |
| 1 / 2,4 / 6 | 3V3 / VBUS / GND | power from the SuperMini's USB-C |

Logs go to UART0 at 115200 on the module's TX/RX pads (GPIO43/44), which the carrier doesn't use.
The native USB socket belongs to the bridge.

All pins and options are in `idf.py menuconfig` → **MMDVM_HS bridge**. The Bluetooth, baud and name
values there are only defaults: once you change one with the [settings console](#settings), the stored
value wins (`factory` goes back to menuconfig's).

## Build and first flash

ESP-IDF 5.4 or later:

```sh
idf.py set-target esp32s3
idf.py build
```

For the first flash, hold **BOOT** on the SuperMini, plug it in (or tap RESET), then run
`idf.py -p /dev/ttyACM0 flash`. In download mode the S3 appears as its USB-Serial-JTAG port
(`303A:1001`).

To update after that, you don't need the button. Opening the bridge's port at **1200 baud**
reboots it into the ROM download mode about 0.3 s later. The RP2350 bridge does the same to reach
BOOTSEL.

```sh
stty -F /dev/ttyACM0 1200 && sleep 2 && idf.py -p /dev/ttyACM0 flash
```

When the flash finishes, esptool resets the board into the new firmware.

## Using it with MMDVM-Host

Over USB, the bridge shows up as `303A:4001`, "ESP32-S3 MMDVM_HS Bridge v1.0", with the MAC address
as its serial number. That gives you a stable `/dev/serial/by-id/` name.

```ini
[Modem]
Protocol=uart
UARTPort=/dev/ttyACM0
UARTSpeed=115200
```

Over Bluetooth, the bridge advertises as `MMDVM-HS-xxxx` (the last 4 hex digits of its MAC):

| | UUID | |
|-|------|-|
| service | `6E400001-B5A3-F393-E0A9-E50E24DCCA9E` | |
| RX | `6E400002-…` | write / write without response: bytes to the modem |
| TX | `6E400003-…` | notify: bytes from the modem (up to MTU−3 per notification, MTU 247 preferred) |

On Linux, [ble-serial](https://github.com/Jakeler/ble-serial) turns that into a pty for
MMDVM-Host. Pair first with `bluetoothctl` (`pair <MAC>`, then type the passkey), then run:

```sh
ble-serial -d <MAC> -p /tmp/ttyBLE      # then UARTPort=/tmp/ttyBLE
```

Any BLE UART app (nRF Connect, Serial Bluetooth Terminal, …) can also talk to it.

### Pairing

The link keys a transmitter, so by default a client must pair with a passkey (LE Secure Connections
with MITM protection) before its writes reach the modem. While pairing, the OLED shows the passkey.

| menuconfig → Bluetooth LE → Pairing (or `set pairing`) | |
|---|---|
| Fixed passkey (default) | `CONFIG_BRIDGE_BLE_PASSKEY` or `set passkey`, **123456 unless you change it**. Works without a display |
| Random passkey | a new one each time, shown only on the OLED, so it needs the display |
| None | anyone in range can use the modem |

Bonds are kept in NVS (up to 4). Hold **BOOT** for 5 s while the bridge is running to clear them.

### One host at a time

Two hosts on one modem would interleave their frames, so the first link to send a modem frame takes
the modem and keeps it until it goes away: a Bluetooth disconnect, a USB unplug, or the host closing
the USB port (DTR drops). Data from the other link is dropped meanwhile, and the modem's replies go
only to the owner. There is no idle timeout, so a KISS host that sends nothing for a while keeps it.

A modem frame is recognised by its first byte: `0xE0` starts every MMDVM frame and `0xC0` every KISS
frame. The bridge uses that to tell the two apart. The OLED parser only runs for MMDVM, and KISS
passes through untouched.

## Settings

While no link owns the modem, anything that does not start a modem frame goes to a small text console
instead, on USB or on a paired Bluetooth link (a Bluetooth link with pairing set to `none` is refused).
Open the port with a terminal program (or write the lines to it) and type `help`. To get back to it after
a host has taken the modem, stop the host (closing the USB port or disconnecting Bluetooth releases it).

| command | |
|---|---|
| `get [setting]` | show one setting or all |
| `set <setting> <value>` | `baud` (1200-2000000), `passkey` (6 digits), `pairing` (`fixed`, `random`, `none`), `name` (up to 20 characters) |
| `clearbonds` | forget every paired Bluetooth client (this drops the Bluetooth link) |
| `factory` | back to the menuconfig defaults |
| `reboot` | needed for `passkey`, `pairing` and `name`; `baud` applies at once |

Settings are kept in NVS and override the menuconfig values, which are the defaults (the passkey
defaults to 123456). Changing the passkey does not unpair clients that have already bonded; use
`clearbonds` (or hold BOOT for 5 s) for that.

## Flashing the modem (STM32)

Setting the USB line coding to **even parity (8E1)** switches the bridge into STM32 bootloader
pass-through mode (ST AN3155):

- the UART follows the requested speed with even parity
- **DTR** drives BOOT0 (asserted = high)
- **RTS** drives NRST (asserted = low)
- bytes pass unchanged, OLED parsing stops, Bluetooth is locked out, and the OLED shows
  "MODEM FLASH MODE"

Any of these leaves the mode: setting 8N1 again, a USB disconnect, or DTR and RTS both released for
10 s. On the way out, BOOT0 is set low and NRST is pulsed so the modem runs normally. Normal
operation never touches BOOT0.

Stop MMDVM-Host, then run:

```sh
tools/flash-modem.sh /dev/ttyACM0 mmdvm_hs_hat_fw.bin
# = stm32flash -b 115200 -m 8e1 -i 'dtr,rts,-rts:-dtr,rts,-rts' -v -w FILE -g 0x0 -R PORT
```

The ESP32-P4 host's "Modem firmware" page uses the same protocol through its USB CDC host. It
currently looks only for the RP2350 bridge's IDs (`2E8A:0009`, bcdDevice ≥ 1.2), so it would also
need to accept `303A:4001`.

## Web installer

`site/` is a static page (Bootstrap, Chrome or Edge, over Web Serial). One **Connect** button at the top
picks the board, and the three tabs then work on it. The page reconnects to a board it has seen before.

1. **Firmware: install or update.** It writes the bootloader, partition table and app, and leaves the
   NVS partition alone, so settings and Bluetooth pairings survive an update. For a running bridge it
   restarts the board into the ROM download mode by opening the port at 1200 baud (the same trick as
   `stty` above); the restarted board is a different USB device, so the browser may ask you to pick it
   again. A board with no firmware yet needs BOOT held as it is plugged in; Connect then shows it as
   "in update mode". "Erase all flash first" is there if you want a clean start.
2. **Settings.** It talks to the [settings console](#settings) over USB, with a form for the four
   settings and a box for any console command.
3. **Hat.** Flashes a `.bin` to the STM32 on the hat (the modem). It opens the port at 8E1, drives DTR/RTS to start the
   STM32 bootloader, then erases, writes and verifies the image at 0x08000000 (AN3155). It also works with
   the RP2350 bridge's USB IDs.

### Releases

The Firmware tab has a version menu: every tagged release, newest first, plus a development build of
`main`. To make a release:

1. Set `BRIDGE_VERSION_STRING` in `main/Version.h` (for example `1.1`) and commit it.
2. Tag the commit and push the tag: `git tag v1.1 && git push origin v1.1`. A tag with a dash, such as
   `v1.2-rc1`, is marked as a pre-release, and the menu defaults to the newest full release.

`.github/workflows/release.yml` then builds the firmware with ESP-IDF and attaches the bootloader,
partition table, app and a `manifest.json` to a GitHub Release (with generated notes). It warns if the tag
and `Version.h` disagree. It then starts `.github/workflows/pages.yml`, which republishes `site/` to GitHub
Pages with every release's files copied from its Release, so the page can fetch them (browsers cannot
download release assets directly). Pushes to `main` also republish the page, with a fresh development
build. In the repository settings, set Pages → Source to "GitHub Actions".

To try the page locally, run `python3 -m http.server` in `site/` and open `http://localhost:8000`. Without
a `site/firmware/releases.json` the Firmware tab says nothing is published, but the other tabs work.

## Layout

| | |
|-|-|
| `main/Bridge.cpp` | modem UART, host ownership, BOOT0/NRST, the flash mode, the 1200 baud reboot, the BOOT button |
| `main/UsbLink.cpp` | TinyUSB CDC ACM (`espressif/esp_tinyusb`) |
| `main/BleLink.cpp` | NimBLE peripheral, Nordic UART Service, pairing |
| `main/Settings.cpp` | the NVS-backed settings |
| `main/ConfigConsole.cpp` | the text console for them |
| `main/QSOInfo.cpp` | `0x91` / `SET_MODE` parser (from the RP2350 bridge) |
| `main/Display.cpp` | SSD1306 / SH1106 driver in its own task; probes again every 5 s if the panel is missing |
| `site/` | the web installer (firmware, settings, modem flashing) |
| `tools/flash-modem.sh` | `stm32flash` wrapper for the modem firmware |

## Licence

GNU General Public License, version 2 (see `LICENSE`). Parts come from the GPLv2 MMDVMHost (the OLED
layout and logos) and from the RP2350 bridge this is based on.
