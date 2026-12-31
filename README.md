# SolidPing ESP32 agent

Firmware that turns a small ESP32 board into a [SolidPing](https://github.com/solidping/solidping)
monitoring agent, set up from a phone, without an app.

Status: prototype. The board runs ping, TCP, HTTP and DNS checks from its own network, and carries the
connections of [the other checks](#relay), such as a database or SSH, for the addresses you allow. It needs a
SolidPing server with [device codes](https://github.com/solidping/solidping/pull/1778).

## Boards

| Board | `BOARD=` | Button | Blinking LED | Colour LED |
|---|---|---|---|---|
| [M5Stack NanoC6](https://docs.m5stack.com/en/core/M5NanoC6) | `m5nanoc6` | front button | blue LED | RGB LED |
| [ESP32-C3 Super Mini](https://www.espboards.dev/esp32/esp32-c3-super-mini/), 4 MB | `c3supermini` | BOOT | blue LED | none |
| [Waveshare ESP32-P4-ETH](https://docs.waveshare.com/ESP32-P4-ETH), with or without PoE, chip revision 3.1 or later | `p4-eth` | none | none | none |
| The same, chip revision 1.x | `p4-eth-v1` | none | none | none |

The ESP32-P4-ETH has no radio: it is [set up over its cable](#set-up-a-wired-board). Its chip exists in two generations
that cannot run the same firmware. `ESP32-P4NRW32X` is written on the later one, `ESP32-P4NRW32` on the first, and
`uvx esptool chip-id` prints the revision. The firmware for the other one does not start: flash the right one. Its BOOT
button is only for flashing, because the network uses the same pin afterwards.

The ESP32-C3 Super Mini is sold under many brands, and the antenna of many of them is badly matched: at full power they see
the networks but cannot join them. Its firmware limits the radio to 8.5 dBm for all of them, so keep the board closer to the
access point than another one.

To add one, write `boards/<name>.defaults`: chip, console, button and LED pins (-1 for what the board does not have), and
the pins of the Ethernet transceiver for a wired one. `main/Kconfig.projbuild` lists all the options. The name has 11 characters at most. It needs 4 MB of flash.

## Flash

From a browser: <https://esp32-agent.solidping.io> installs the last release over USB, with Chrome or Edge. When the
next version is being tested, the page offers it too.

From a terminal: plug the board into a computer, without pressing its button, then (with [uv](https://docs.astral.sh/uv/)):

```bash
scripts/flash.sh /dev/cu.usbmodem11401 dist/solidping-esp32-agent-m5nanoc6.bin
```

The script keeps the settings and the device code. It asks the firmware to enter download mode with the
`flash` command of its USB console. On a board that does not run this firmware yet, it uses the USB reset
instead: unplug the board and plug it back in after the flash.

An ESP32-P4-ETH or an ESP32-C3 Super Mini needs none of that: esptool restarts it by itself.

If the board is not found, hold its button (BOOT on the ESP32-C3 Super Mini and the ESP32-P4-ETH) while plugging it in.

## Set it up

1. In SolidPing, on the phone: Organization, Private locations, **Register an agent**. Choose the location,
   then **Get a setup code** and copy it.
2. Join the `SolidPing-XXXX` hotspot. The setup page opens by itself on most phones, otherwise open
   <http://192.168.71.1>.
3. Choose the Wi-Fi network (2.4 GHz only on most ESP32), type its password, paste the setup code and tap
   **Connect**. The page says when the board is connected to SolidPing. **Finish** closes the hotspot, and
   the window with it on most phones.

Without a setup code, check the server URL instead. The page then shows the board's device code and copies a
link: paste it in a browser to approve the board. Typing the code in **Register an agent** does the same.
Until then the board asks every 5 seconds for 10 minutes, then twice as long after each refusal, up to a day.
Press its button to ask at once.

The device code never changes. To see it again, hold the button for 5 seconds and join the hotspot. To change
another setting there, leave the password empty: the board keeps the saved one for the same network and server.

On the Wi-Fi network the board is called `solidping-agent-<board>-xxxx`, for example `solidping-agent-m5nanoc6-a71c`:
look for it in the list of your router. `xxxx` is the end of its hotspot's name and of its MAC address. A router that already
knows the board may keep the old name until the board joins again, or until you rename it there.

Settings are saved only when both the network and the server answer. The USB console shows the hotspot's name and the logs:
`uvx --from pyserial pyserial-miniterm /dev/cu.usbmodem* 115200` on a Mac.

### Set up a wired board

1. Get a setup code in SolidPing, as above.
2. Plug the network cable in, and power the board by USB, or by the cable with PoE.
3. On a computer or a phone of the same network, open <http://solidping.local>. If it is not found, use the name of the board
   in your router (`http://solidping-agent-p4-eth-xxxx`), its address there, or the one that the USB console prints.
4. Paste the setup code and select **Connect**. Without one, **Open SolidPing** then leads to the approval of the board.

The page closes once the setup is finished. To open it again, type `setup` on the USB console. It closes after 10 idle minutes,
and the board stops its checks while it waits. `erase` erases everything, device code included. Both work on every board. Set
one board up at a time: they all answer to `solidping.local`.

### Lights and button

| Blue LED | |
|---|---|
| Slow blink (1 s) | Waiting for the Wi-Fi: the setup is not done, or the network is out of reach |
| Fast blink | On the Wi-Fi, waiting for SolidPing: approve the device code. Also when the server does not answer, the agent was revoked, or the plan has no room for it: the console tells which. |
| 1 flash | The connection was lost |
| 2 flashes | The Wi-Fi is connected, for the first time or again |
| 3 flashes, then off | Connected to SolidPing |
| Lit half a second, off for one second | An update is being installed: keep the board plugged in |

| Colour LED (dim, unless said otherwise) | |
|---|---|
| Red | No Wi-Fi, or the setup is under way |
| Yellow | On the Wi-Fi, not connected to SolidPing: not approved yet, or the server does not answer |
| Green | Connected to SolidPing |
| Bright white | A check runs |
| Bright green or red, for a moment | It ended: up, or anything else |
| Bright blue, cyan, white, again and again | An update is being installed: keep the board plugged in |

| Button | |
|---|---|
| Press | Ask SolidPing again now, instead of waiting for the next try |
| Hold 5 s (blue LED steady), release | Open the hotspot again. The settings and the device code are kept. It closes after 10 idle minutes. |
| Hold 15 s (blue LED flickers), release | Erase everything, device code included |

## Checks

Choose the board's private location as the region of a check. The results look like those of any other agent.

| Type | Works | Does not |
|---|---|---|
| `icmp` | count, interval, packet size up to 1472 bytes, TTL, limits on loss and round-trip time | |
| `tcp` | send and expect data (text, escaped or hex), TLS | |
| `http` | HTTP/1.1 and HTTPS, method, headers, body, basic authentication, expected status codes, redirects, text that the page must or must not hold (first 10 MB) | body patterns, JSON path assertions, HTTP/2 and HTTP/3 |
| `dns` | A, AAAA, CNAME, MX, NS, TXT and CAA records, expected values, a chosen server | other records |

- The board runs 4 checks at once, 2 of them over HTTP or TLS. The others wait for their turn.
- IPv4 only. The board opens no tunnel for its own checks, and reads no secrets that are encrypted for an agent.
- A check that asks for something else ends in error and names it ("this device does not support the option
  body_pattern"), so that it is never up or down for a wrong reason.
- With `verify_ssl`, a certificate must be signed by an authority of Mozilla's list, as of the firmware's build.

## Relay

A check of a type that the board does not run can still go through it. SolidPing's server speaks the protocol
(PostgreSQL, Redis, SSH, TLS...), and the board only opens the TCP connection and carries its bytes. It needs a
server with [this change](https://github.com/solidping/solidping/pull/1900).

1. On the setup page, open **Addresses other checks may reach** and list them, one per line. The list is empty at
   first, and then nothing goes through the board.
2. In SolidPing, create the check and tick the private location under **Regions**. The form says that it runs on
   SolidPing's servers, through the location.

| Line | Allows |
|---|---|
| `192.168.1.20:5432` | One port of one address |
| `nas.lan:22` | One port of a name, whatever private or public address the board's DNS server gives for it |
| `192.168.1.0/24` | Every port of a range, from `/8` to `/32` |

- 16 lines at most. The list is only edited on the board, never from SolidPing, which shows it.
- Never allowed, even inside a range: the board itself, broadcast, multicast and `169.254.x.x`.
- 6 connections at once, over TCP and IPv4. One more is answered "busy".
- Between the server and the board, everything is inside the board's own connection to SolidPing (HTTPS). Between the
  board and the target, only the protocol of the check protects it, such as TLS or SSH.

## Updates

Five minutes after its start, then every day or as often as you choose, the board looks for a new release on
<https://esp32-agent.solidping.io>, installs it in its second application slot and restarts. The board keeps a new
version once it ran for 10 minutes without a restart and could look for updates itself. When it restarts before, or
cannot look within 20 minutes, it goes back to the previous version, tries the new one once more, then waits for the
next release. "Automatic updates", on the setup page, sets how often: every hour, 6, 12, 24, 48 or 96 hours, up to a
quarter longer so that all boards do not ask at the same time, or off. The `update` command of the USB console looks at
once.

### Test versions

A new version is first a pre-release on GitHub, which only the boards with "Install test versions" on their setup page
install. Once it is tested, it becomes a release, with the same file. A board that got it early keeps it. When you turn
test versions off, the board stays on its version until a newer release.

### Reports

With "Send reports to SolidPing" (off by default, turned on with test versions, and you can turn it off again), the board
says how it does 5 minutes after its start, then every 4 hours, to <https://usage.solidping.io>
([install-pings](https://github.com/fclairamb/install-pings)). A report holds:

- a random number, created for the first report, to tell the boards apart
- the version, the model, and whether the board installs test versions
- why it started last, for how long it has run, and whether it is connected to its server
- how many times it crashed on this version, how many times it installed it, and the version that it gave up, if any
- the least free memory it had, and the number of checks it ran

It never holds the name of your network, an address, your server, or a check.

## Security

- The hotspot is open, so that a phone is enough. What the page sends, the Wi-Fi password included, is
  not encrypted: somebody in range could read it during the setup. After the first setup, the hotspot
  only opens for whoever presses the button.
- The setup page answers on the hotspot only, never on the network the board joins. A wired board has no hotspot: until
  its first setup, whoever is on its network can set it up, and what the page sends is not encrypted either. Afterwards
  the page only opens for whoever has its USB console. It refuses the web pages of other sites.
- The private key (Ed25519) is created on the board and never leaves it. The device code is the start of
  the SHA-256 of the public key (60 bits, Crockford base32), so it approves this board only.
- Every request is signed with that key and the current time. The board has no clock of its own: it takes
  the time from the server's answers.
- Updates are signed (Ed25519). The board refuses a file that the release key did not sign, for its model and
  its version, and never installs an older version.
- The relay is off until somebody fills its list on the setup page. Whoever controls the SolidPing server can
  then reach the listed addresses, and nothing else, through the board: list single ports rather than ranges.
- The setup page keeps the saved Wi-Fi password for the same network and server only, and never shows it.
- Flash is not encrypted yet: whoever takes the board can read the Wi-Fi password and the key.

## Develop

Everything builds in Espressif's Docker image.

```bash
make build                # dist/solidping-esp32-agent-m5nanoc6.bin
make build BOARD=<name>
make boards               # all of them
make test                 # firmware in QEMU, page in Chromium (needs Node 24 and playwright)
```

QEMU has no radio: `main/wifi_fake.c` replaces `main/wifi.c` there. A wired board runs `main/ethernet.c` there too, with
another Ethernet chip: a change to the pins or to the start of the real one needs a try on the board. A change to `wifi.c` or `dns.c` needs
a try on a real board, with an iPhone and an Android phone. The tests play the SolidPing server, over HTTP.

`components/monocypher/` is a copy of [Monocypher](https://monocypher.org) 4.0.2, for Ed25519: SolidPing
agents sign with it, and mbedTLS does not have it. `components/cjson/` is a copy of
[cJSON](https://github.com/DaveGamble/cJSON) 1.7.19: ESP-IDF 6 no longer includes it.
