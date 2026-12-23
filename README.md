# SolidPing ESP32 agent

Firmware that turns a small ESP32 board into a [SolidPing](https://github.com/solidping/solidping)
monitoring agent, set up from a phone, without an app.

Status: prototype. The board is set up, approved and connected to SolidPing, where it shows online. It
does not run checks yet. It needs a SolidPing server with
[device codes](https://github.com/solidping/solidping/pull/1778).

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

The script keeps the settings and the device code. It asks the firmware to enter download mode with the
`flash` command of its USB console. On a board that does not run this firmware yet, it uses the USB reset
instead: unplug the board and plug it back in after the flash.

If the board is not found, hold its button while plugging it in.

## Set it up

1. Join the `SolidPing-XXXX` hotspot with the phone. The setup page opens by itself on most phones,
   otherwise open <http://192.168.71.1>.
2. Choose the Wi-Fi network (2.4 GHz only on most ESP32), type its password, check the server URL.
3. The page says whether the network and the server answer, then shows the device code.
4. In SolidPing, open Organization, Private locations, Register an agent, and type the device code. The
   board connects within a few seconds. After 15 minutes without an approval it asks once a minute.

Settings are saved only when both the network and the server answer. The USB console shows the hotspot's name and the logs:
`uvx --from pyserial pyserial-miniterm /dev/cu.usbmodem* 115200` on a Mac.

| LED | |
|---|---|
| Slow blink (1 s) | Setup: the hotspot is open |
| Fast blink | Joining the Wi-Fi network or the server |
| Two short flashes | Waiting for the approval. Also when the agent was revoked, or the plan has no room for it: the console tells which. |
| Steady | Connected to SolidPing |

| Button | |
|---|---|
| Hold 5 s (LED steady), release | Open the hotspot again. The settings and the device code are kept. It closes after 10 idle minutes. |
| Hold 15 s (LED flickers), release | Erase everything, device code included |

## Security

- The hotspot is open, so that a phone is enough. What the page sends, the Wi-Fi password included, is
  not encrypted: somebody in range could read it during the setup. After the first setup, the hotspot
  only opens for whoever presses the button.
- The setup page answers on the hotspot only, never on the network the board joins.
- The private key (Ed25519) is created on the board and never leaves it. The device code is the start of
  the SHA-256 of the public key (60 bits, Crockford base32), so it approves this board only.
- Every request is signed with that key and the current time. The board has no clock of its own: it takes
  the time from the server's answers.
- Flash is not encrypted yet: whoever takes the board can read the Wi-Fi password and the key.

## Develop

Everything builds in Espressif's Docker image.

```bash
make build                # dist/solidping-esp32-agent-m5nanoc6.bin
make build BOARD=<name>
make test                 # firmware in QEMU, page in Chromium (needs Node 24 and playwright)
```

QEMU has no radio: `main/wifi_fake.c` replaces `main/wifi.c` there. A change to `wifi.c` or `dns.c` needs
a try on a real board, with an iPhone and an Android phone. The tests play the SolidPing server, over HTTP.

`components/monocypher/` is a copy of [Monocypher](https://monocypher.org) 4.0.2, for Ed25519: SolidPing
agents sign with it, and mbedTLS does not have it.
