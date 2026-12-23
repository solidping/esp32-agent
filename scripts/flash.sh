#!/bin/sh
# Flashes a board plugged in by USB, without touching its button: scripts/flash.sh <port> <firmware.bin>
# For the ESP32-C6. Needs uv. The settings and the device code of the board are kept.
set -eu
PORT=$1
FIRMWARE=$2

# LP_AON_SYS_CFG_REG, bit 30 (LP_AON_FORCE_DOWNLOAD_BOOT): set by the firmware's "flash" command.
# It survives a reset, and would send the board back to download mode.
REGISTER=0x600B1034
BIT=0x40000000

# The file is an image of the flash from address 0. Between the partition table and the application
# (partitions.csv) are the settings: that part is not written.
PARTS=$(mktemp -d)
trap 'rm -rf "$PARTS"' EXIT
dd if="$FIRMWARE" of="$PARTS/boot.bin" bs=4096 count=9 2>/dev/null
dd if="$FIRMWARE" of="$PARTS/app.bin" bs=4096 skip=32 2>/dev/null

esptool() { uvx esptool --chip esp32c6 --port "$PORT" "$@"; }

# The firmware's own command. When esptool enters download mode by its USB reset instead, the chip
# remembers its boot pin as pressed, and stays in that mode until it is unplugged.
uv run --quiet --no-project --with pyserial python - "$PORT" <<'PY'
import sys, serial
with serial.Serial(sys.argv[1], 115200, timeout=1, write_timeout=2) as port:
    try:
        port.write(b"\nflash\n")
        port.flush()
    except serial.SerialTimeoutException:
        pass  # nothing reads the console: another firmware, or already in download mode
PY
sleep 3

if ! esptool --before no-reset --after no-reset write-flash 0x0 "$PARTS/boot.bin" 0x20000 "$PARTS/app.bin"; then
	echo "The board did not take the flash command, using the USB reset." >&2
	echo "If it does not start afterwards, unplug it and plug it back in." >&2
	esptool --after no-reset write-flash 0x0 "$PARTS/boot.bin" 0x20000 "$PARTS/app.bin"
fi
esptool --before no-reset --after hard-reset write-mem "$REGISTER" 0 "$BIT"
