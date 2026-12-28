# AGENTS.md

Agent instructions for every coding agent. `CLAUDE.md` is a one-line `@AGENTS.md` stub: edit this file.

Firmware (C, ESP-IDF) of the SolidPing agent for ESP32 boards. What it does and how to use it: `README.md`.

## Rules

- No dependency outside ESP-IDF without a reason written in the PR.
- One firmware for every board. Differences go in `boards/<name>.defaults`, never in `#ifdef BOARD_X`.
- `main/wifi.c` is the only file that touches the radio, so that the rest runs in QEMU.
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
- `CLA.md`: a change of its meaning needs a new `Version`, and then everyone signs again. Never delete the branch
  `cla-signatures`. `.github/workflows/cla.yml` runs with a write token: it never checks out or runs a pull request.
- Never name a real company: use `acme`. PR titles are conventional commits.

## Commands

- `make build` (`BOARD=m5nanoc6` by default), `make test`. Both need Docker.
- `node --test .github/cla/*.test.mjs`: the check of the contributor agreement, against a fake GitHub.
- Releasing: merge the `chore(release): vX.Y.Z` PR of release-please. Every board in use installs that version
  within a day, so try it on a real board first. Never set the version by hand.
