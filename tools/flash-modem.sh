#!/usr/bin/env bash
# Flash an MMDVM_HS firmware (.bin for 0x08000000) into the hat's STM32 through the bridge's USB port.
#
#   tools/flash-modem.sh /dev/ttyACM0 mmdvm_f1.bin
#
# stm32flash opens the port at 115200 8E1, which puts the bridge into its STM32 bootloader pass-through
# mode; DTR then drives BOOT0 (asserted = high) and RTS drives NRST (asserted = low). The -i sequences:
#   entry: BOOT0 high, NRST low, NRST released  -> the STM32 starts its system bootloader
#   exit:  BOOT0 low,  NRST low, NRST released  -> the STM32 runs the new firmware
# Stop MMDVM-Host (or anything else using the port) first. When stm32flash closes the port the bridge
# goes back to normal after 10 s, or as soon as a host opens it at 8N1.
set -euo pipefail

[ $# -ge 2 ] || { echo "usage: $0 PORT FIRMWARE.bin [extra stm32flash options]" >&2; exit 2; }
port="$1"; image="$2"; shift 2

command -v stm32flash >/dev/null || { echo "stm32flash is not installed (apt install stm32flash)" >&2; exit 1; }
[ -r "$image" ] || { echo "cannot read $image" >&2; exit 1; }

exec stm32flash -b 115200 -m 8e1 -i 'dtr,rts,-rts:-dtr,rts,-rts' -v -w "$image" -g 0x0 -R "$@" "$port"
