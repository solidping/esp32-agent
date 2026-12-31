# AGENTS.md

Agent instructions for every coding agent. `CLAUDE.md` is a one-line `@AGENTS.md` stub: edit this file.

Firmware (C, ESP-IDF) of the SolidPing agent for ESP32 boards. What it does and how to use it: `README.md`.

## Rules

- No dependency outside ESP-IDF without a reason written in the PR.
- One firmware for every board. Differences go in `boards/<name>.defaults`, never in `#ifdef BOARD_X`.
- `main/wifi.c` is the only file that touches the radio, so that the rest runs in QEMU. On a wired board, `main/ethernet.c`
  is behind the same functions, and `main/mdns.c` replaces `main/dns.c`.
- Never log a Wi-Fi password or the private key.
- Never break `main/update.c`, the partition table or the signature format: a board that cannot update needs USB.
- A check has the options, statuses and output names of the server's own (`server/internal/checkers/` in
  `../solidping`). What the board cannot do ends in error, never up or down: a new option goes in the list of `main/check.c`.
- The relay (`main/relay.c`) carries bytes and knows no protocol. Its messages are those of `server/internal/relay/wire.go`
  in `../solidping`: `test/relay_test.c` holds the same bytes as `TestWireFormat` there. Change both together.
- What the relay may reach is only edited on the setup page. Never take the list, or a part of it, from the server.
- Settings are saved only after the network and the server answered.
- The setup page (`main/index.html`) is one file without any external resource: the phone is offline.
  Text from the network goes through `textContent`, never `innerHTML`.
- Never name a real company: use `acme`. PR titles are conventional commits.

## Commands

- `make build` (`BOARD=m5nanoc6` by default), `make boards` for all of them, `make test`. Both need Docker.
- Releasing: merge the `chore(release): vX.Y.Z` PR of release-please. The version is then a pre-release, installed from
  <https://esp32-agent.solidping.io>. Once it works on a real board of each model, `gh workflow run site.yml -f release=vX.Y.Z`
  releases it: every board in use installs it within a day by default. Never set the version by hand, and never remove
  the pre-release mark by hand: the site would not follow.
