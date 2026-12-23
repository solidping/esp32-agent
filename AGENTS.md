# AGENTS.md

Agent instructions for every coding agent. `CLAUDE.md` is a one-line `@AGENTS.md` stub: edit this file.

Firmware (C, ESP-IDF) of the SolidPing agent for ESP32 boards. What it does and how to use it: `README.md`.

## Rules

- No dependency outside ESP-IDF without a reason written in the PR.
- One firmware for every board. Differences go in `boards/<name>.defaults`, never in `#ifdef BOARD_X`.
- `main/wifi.c` is the only file that touches the radio, so that the rest runs in QEMU.
- Never log a Wi-Fi password or the private key. The hotspot's own password is printed on the USB console.
- Settings are saved only after the network and the server answered.
- The setup page (`main/index.html`) is one file without any external resource: the phone is offline.
  Text from the network goes through `textContent`, never `innerHTML`.
- Never name a real company: use `acme`. PR titles are conventional commits.

## Commands

- `make build` (`BOARD=m5nanoc6` by default), `make test`. Both need Docker.
