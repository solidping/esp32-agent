#!/bin/sh
# Flashes a board plugged in by USB, without touching its button: scripts/flash.sh <port> <firmware.bin>
# For the ESP32-C3, the ESP32-C6 and the ESP32-P4. Needs uv. The settings and the device code of the board are kept.
set -eu
PORT=$1
FIRMWARE=$2

# LP_AON_SYS_CFG_REG of the ESP32-C6. Bit 30 (LP_AON_FORCE_DOWNLOAD_BOOT) is set by the firmware's "flash" command and
# survives a reset. Bit 31 (LP_AON_HPSYS_SW_RESET) resets the chip.
REGISTER=0x600B1034

# The file is an image of the flash from address 0. Between the partition table and the application
# (partitions.csv) are the settings: that part is not written. slot.bin makes the board start the
# application written here, and not the last update it installed itself in the other slot.
PARTS=$(mktemp -d)
trap 'rm -rf "$PARTS"' EXIT
dd if="$FIRMWARE" of="$PARTS/boot.bin" bs=4096 count=9 2>/dev/null
dd if="$FIRMWARE" of="$PARTS/slot.bin" bs=4096 skip=15 count=2 2>/dev/null
dd if="$FIRMWARE" of="$PARTS/app.bin" bs=4096 skip=32 2>/dev/null

# The chip of the application: esp_chip_id_t, in its header.
CHIP=$(od -An -tu1 -j 12 -N 1 "$PARTS/app.bin" | tr -d ' ')

esptool() { uvx esptool --chip "$CHIP_NAME" --port "$PORT" "$@"; }

flash_p4() {
	# Its USB port goes through a chip that enters and leaves download mode. esptool refuses the firmware of another
	# chip revision.
	esptool write-flash 0x0 "$PARTS/boot.bin" 0xf000 "$PARTS/slot.bin" 0x20000 "$PARTS/app.bin"
}

flash_c3() {
	# esptool enters download mode by its USB reset. Its watchdog reset leaves that mode, and reads the boot pin again:
	# no need to unplug the board.
	esptool --after watchdog-reset write-flash 0x0 "$PARTS/boot.bin" 0xf000 "$PARTS/slot.bin" 0x20000 "$PARTS/app.bin"
}

flash_c6() {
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

if ! esptool --before no-reset --after no-reset write-flash 0x0 "$PARTS/boot.bin" 0xf000 "$PARTS/slot.bin" 0x20000 "$PARTS/app.bin"; then
	echo "The board did not take the flash command, using the USB reset." >&2
	echo "If it does not start afterwards, unplug it and plug it back in." >&2
	esptool --after no-reset write-flash 0x0 "$PARTS/boot.bin" 0xf000 "$PARTS/slot.bin" 0x20000 "$PARTS/app.bin"
fi

# Leaves download mode: bit 30 cleared and the chip reset in one write. The USB reset of esptool would
# leave the board in download mode. The chip restarts before it answers, so esptool always fails here:
# the check below tells whether it worked.
esptool --before no-reset --after no-reset --no-stub write-mem "$REGISTER" 0x80000000 0xC0000000 >/dev/null 2>&1 || true
}

case $CHIP in
5)
	CHIP_NAME=esp32c3
	flash_c3
	;;
13)
	CHIP_NAME=esp32c6
	flash_c6
	;;
18)
	CHIP_NAME=esp32p4
	flash_p4
	;;
*)
	echo "This script does not know the chip of this firmware ($CHIP)." >&2
	exit 1
	;;
esac

uv run --quiet --no-project --with pyserial python - "$PORT" "$CHIP_NAME" <<'PY'
import sys, time, serial
end = time.monotonic() + 30
seen = b""
while time.monotonic() < end:
    try:
        with serial.Serial(sys.argv[1], 115200, timeout=0.2) as port:
            if sys.argv[2] == "esp32p4":  # started long ago: once more, to see its first lines
                port.dtr = False
                port.rts = True
                time.sleep(0.1)
                port.rts = False
            while time.monotonic() < end:
                seen += port.read(4096)
                # At boot, or in the text repeated during the setup.
                if b"evice code" in seen:
                    print("The board runs the new firmware.")
                    sys.exit(0)
    except (OSError, serial.SerialException):
        time.sleep(0.1)  # the port disappears during the restart
sys.exit("The board did not start. Unplug it and plug it back in, without pressing its button.")
PY
