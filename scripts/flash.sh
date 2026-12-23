#!/bin/sh
# Flashes a board plugged in by USB, without touching its button: scripts/flash.sh <port> <firmware.bin>
set -eu
PORT=$1
FIRMWARE=$2
CHIP=${CHIP:-esp32c6}

esptool() { uvx esptool --chip "$CHIP" --port "$PORT" "$@"; }

if [ "$CHIP" = esp32c6 ]; then
	# LP_AON_SYS_CFG_REG, bit 30: set by the firmware's "flash" command. It survives a reset, and
	# would send the board back to download mode.
	esptool --after no-reset write-flash 0x0 "$FIRMWARE"
	esptool --before no-reset --after hard-reset write-mem 0x600B1048 0 0x40000000
else
	esptool write-flash 0x0 "$FIRMWARE"
fi
