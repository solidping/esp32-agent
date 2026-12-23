# SolidPing ESP32 agent

Firmware that turns a small ESP32 board into a [SolidPing](https://github.com/solidping/solidping)
monitoring agent, set up from a phone, without an app.

Status: prototype. The board can be set up and reaches the server. It does not enroll or run checks
yet, and SolidPing does not accept device codes yet.

## Boards

| Board | `BOARD=` | Button | Status LED |
|---|---|---|---|
| [M5Stack NanoC6](https://docs.m5stack.com/en/core/M5NanoC6) | `m5nanoc6` | front button | blue LED |

To add one, write `boards/<name>.defaults`: chip, console, button and LED pins. It needs 4 MB of flash.

## Flash

Plug the board into a computer, without pressing its button, then (with [uv](https://docs.astral.sh/uv/)):

```bash
scripts/flash.sh /dev/cu.usbmodem11401 dist/solidping-esp32-agent-m5nanoc6.bin
```

The board enters download mode and restarts by itself. Typing `flash` on its USB console also restarts it in
download mode. The file starts at address 0, so flashing it erases the settings and the device code.

If the board is not found, hold its button while plugging it in. Unplug it and plug it back in after the flash:
the chip remembers the button until it loses power.

## Set it up

1. Join the `SolidPing-XXXX` hotspot with the phone. The setup page opens by itself on most phones,
   otherwise open <http://192.168.71.1>.
2. Choose the Wi-Fi network (2.4 GHz only on most ESP32), type its password, check the server URL.
3. The page says whether the network and the server answer, then shows the device code.

Settings are saved only when both answer. The USB console shows the hotspot's name and the logs:
`uvx --from pyserial pyserial-miniterm /dev/cu.usbmodem* 115200` on a Mac.

| LED | |
|---|---|
| Slow blink (1 s) | Setup: the hotspot is open |
| Fast blink | Joining the Wi-Fi network |
| Steady | Online |

| Button | |
|---|---|
| Hold 5 s (LED steady), release | Open the hotspot again. The settings and the device code are kept. It closes after 10 idle minutes. |
| Hold 15 s (LED flickers), release | Erase everything, device code included |

## Security

- The hotspot is open, so that a phone is enough. What the page sends, the Wi-Fi password included, is
  not encrypted: somebody in range could read it during the setup. After the first setup, the hotspot
  only opens for whoever presses the button.
- The setup page answers on the hotspot only, never on the network the board joins.
- The private key (P-256) is created on the board and never leaves it. The device code is the start of
  the SHA-256 of the public key (40 bits, Crockford base32).
- Flash is not encrypted yet: whoever takes the board can read the Wi-Fi password and the key.

## Develop

Everything builds in Espressif's Docker image.

```bash
make build                # dist/solidping-esp32-agent-m5nanoc6.bin
make build BOARD=<name>
make test                 # firmware in QEMU, page in Chromium (needs Node 24 and playwright)
```

QEMU has no radio: `main/wifi_fake.c` replaces `main/wifi.c` there. A change to `wifi.c` or `dns.c` needs
a try on a real board, with an iPhone and an Android phone.
