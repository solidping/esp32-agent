# Changelog

## [0.9.0](https://github.com/solidping/esp32-agent/compare/v0.8.0...v0.9.0) (2026-12-31)

The agent now runs on two more boards: the Waveshare ESP32-P4-ETH, which is wired, and the ESP32-C3 Super Mini, a small and cheap Wi-Fi board.

### Features

* support the [Waveshare ESP32-P4-ETH](https://docs.waveshare.com/ESP32-P4-ETH), with or without PoE. It has no Wi-Fi: plug the network cable in, then open <http://solidping.local> from the same network to set it up. Its chip exists in two generations that need different firmwares, `p4-eth` (`ESP32-P4NRW32X`) and `p4-eth-v1` (`ESP32-P4NRW32`): the install page asks which one is written on yours ([#21](https://github.com/solidping/esp32-agent/issues/21)) ([dd88ee6](https://github.com/solidping/esp32-agent/commit/dd88ee62f9a2391382d1718006ecc541e36716d4))
* support the ESP32-C3 Super Mini, as `c3supermini`, with its BOOT button and its blue LED. Its radio is limited to 8.5 dBm, because at full power many of these boards see the Wi-Fi networks but cannot join them; one with a good antenna loses some range ([#23](https://github.com/solidping/esp32-agent/issues/23)) ([9481ae8](https://github.com/solidping/esp32-agent/commit/9481ae8261d6dcb1504d75c6d5784e2fd13d0f67))
* two new commands on the USB console of every board: `setup` opens the setup page again, and `erase` erases everything, device code included ([#21](https://github.com/solidping/esp32-agent/issues/21)) ([dd88ee6](https://github.com/solidping/esp32-agent/commit/dd88ee62f9a2391382d1718006ecc541e36716d4))

## [0.8.0](https://github.com/solidping/esp32-agent/compare/v0.7.0...v0.8.0) (2026-12-31)


### Features

* install test versions early, and report how the board does ([#19](https://github.com/solidping/esp32-agent/issues/19)) ([df753a7](https://github.com/solidping/esp32-agent/commit/df753a758f0391594a5280cde47c76ffa174ed69))

## [0.7.0](https://github.com/solidping/esp32-agent/compare/v0.6.0...v0.7.0) (2026-12-30)

You can now choose how often the board looks for updates.

### Features

* choose how often the board looks for a new version, on the setup page, under "Automatic updates": every hour, every 6, 12, 24, 48 or 96 hours, or off. To open the setup page, hold the board's button for 5 seconds; the Wi-Fi password can stay empty. A board that updates every day keeps doing so, and one where automatic updates are off stays off ([#16](https://github.com/solidping/esp32-agent/issues/16)) ([a9c49b5](https://github.com/solidping/esp32-agent/commit/a9c49b5307fa2b31688f72d8e0f97cf40ab74323))

## [0.6.0](https://github.com/solidping/esp32-agent/compare/v0.5.0...v0.6.0) (2026-12-28)

The board can now carry the connections of the checks it does not run itself, such as PostgreSQL, Redis or SSH. Nothing goes through it until you list the addresses it may reach.

### Features

* carry the connections of the other checks: SolidPing's server speaks the protocol, and the board opens the TCP connection on its own network, up to 6 at once. It needs a SolidPing server with [this change](https://github.com/solidping/solidping/pull/1900); with another server, nothing changes ([#13](https://github.com/solidping/esp32-agent/issues/13)) ([a67d595](https://github.com/solidping/esp32-agent/commit/a67d595cb657574819371f9c3bba134dd8d35a70))
* choose what these checks may reach, on the setup page, under "Addresses other checks may reach": up to 16 addresses, names or ranges, each with an optional port. The list is empty at first, and SolidPing cannot change it ([#13](https://github.com/solidping/esp32-agent/issues/13)) ([a67d595](https://github.com/solidping/esp32-agent/commit/a67d595cb657574819371f9c3bba134dd8d35a70))
* change the settings without typing the Wi-Fi password again, when the network and the server stay the same ([#13](https://github.com/solidping/esp32-agent/issues/13)) ([a67d595](https://github.com/solidping/esp32-agent/commit/a67d595cb657574819371f9c3bba134dd8d35a70))

## [0.5.0](https://github.com/solidping/esp32-agent/compare/v0.4.0...v0.5.0) (2026-12-26)


The board now tells SolidPing when it restarted, and why.

### Features

* tell SolidPing how long the board has been running and why it last started: power-on, restart, update, crash, watchdog, brownout or unknown. A lost connection does not reset the running time ([#9](https://github.com/solidping/esp32-agent/issues/9)) ([ace0969](https://github.com/solidping/esp32-agent/commit/ace096972315e3aed24e3ac3198b5e49b0a3eb59))

## [0.4.0](https://github.com/solidping/esp32-agent/compare/v0.3.0...v0.4.0) (2026-12-26)


The board is now easy to find in the list of your router, which showed every board as `espressif`.

### Features

* give the board its own name on the network, for example `solidping-agent-m5nanoc6-a71c`: the last 4 characters are the end of its hotspot's name and of its MAC address. The setup page and the USB console show it. A router that already knows the board may keep the old name until the board joins again ([#10](https://github.com/solidping/esp32-agent/issues/10)) ([1de1d23](https://github.com/solidping/esp32-agent/commit/1de1d23d557f9639ec6493d0c3cf61f8686b016e))

## [0.3.0](https://github.com/solidping/esp32-agent/compare/v0.2.0...v0.3.0) (2026-12-24)


The board now shows when it installs an update. The version already on the board does the installing, so the new lights appear from the update after this one.

### Features

* show an update on the LEDs, from the start of the download until the restart: the colour LED goes blue, cyan, white, half a second each, and the blue LED blinks. Checks do not show on the colour LED during that time ([#7](https://github.com/solidping/esp32-agent/issues/7)) ([923b7be](https://github.com/solidping/esp32-agent/commit/923b7be97a6b7a2dc187e91470288ad278699703))

## [0.2.0](https://github.com/solidping/esp32-agent/compare/v0.1.0...v0.2.0) (2026-12-24)


The board now runs checks. A board that updates automatically installs this version within a day.

### Features

* run ping, TCP, HTTP and DNS checks from the board's own network, up to 4 at once. Choose the board's private location as the region of a check: the results look like those of any other agent ([#5](https://github.com/solidping/esp32-agent/issues/5)) ([471f384](https://github.com/solidping/esp32-agent/commit/471f3843b85c00dc2b27d15b45b997b4cdd7746a))
* verify the certificate of HTTPS and TLS checks, with `verify_ssl`: its authority, its name and its dates, with TLS 1.2 or 1.3 ([#5](https://github.com/solidping/esp32-agent/issues/5)) ([471f384](https://github.com/solidping/esp32-agent/commit/471f3843b85c00dc2b27d15b45b997b4cdd7746a))
* end a check in error, naming the option, when it asks for something the board does not support (HTTP/2, IPv6, tunnels, body patterns), so that it is never up or down for a wrong reason ([#5](https://github.com/solidping/esp32-agent/issues/5)) ([471f384](https://github.com/solidping/esp32-agent/commit/471f3843b85c00dc2b27d15b45b997b4cdd7746a))
* show the checks on the colour LED: bright white while one runs, then bright green or red for a moment ([#5](https://github.com/solidping/esp32-agent/issues/5)) ([471f384](https://github.com/solidping/esp32-agent/commit/471f3843b85c00dc2b27d15b45b997b4cdd7746a))

## 0.1.0 (2026-12-23)


First release: firmware that turns a small ESP32 board, the M5Stack NanoC6, into a SolidPing agent. The board connects to SolidPing and shows online; it does not run checks yet.

### Features

* set up the board from a phone, without an app: join its hotspot, choose the Wi-Fi network and paste a setup code from SolidPing, or approve the board's device code ([#2](https://github.com/solidping/esp32-agent/issues/2)) ([23c1495](https://github.com/solidping/esp32-agent/commit/23c1495762beb334e784381befa2f7d9def12c6e), [2aed42f](https://github.com/solidping/esp32-agent/commit/2aed42f19faf9326554a648ccfcad811856d91da), [27de19d](https://github.com/solidping/esp32-agent/commit/27de19dc13329396e5e08a7a046ff5e269a821b7))
* connect to SolidPing with a private key created on the board, and show the connection state on its LEDs ([#2](https://github.com/solidping/esp32-agent/issues/2)) ([27de19d](https://github.com/solidping/esp32-agent/commit/27de19dc13329396e5e08a7a046ff5e269a821b7))
* update by itself: the board looks for a new signed release every day, and goes back to the previous version if the new one does not work ([#2](https://github.com/solidping/esp32-agent/issues/2)) ([27de19d](https://github.com/solidping/esp32-agent/commit/27de19dc13329396e5e08a7a046ff5e269a821b7))
* install the firmware from a browser, at <https://esp32-agent.solidping.io> ([#2](https://github.com/solidping/esp32-agent/issues/2)) ([27de19d](https://github.com/solidping/esp32-agent/commit/27de19dc13329396e5e08a7a046ff5e269a821b7))
* flash the board from a terminal without touching its button, with `scripts/flash.sh` ([1a9fdab](https://github.com/solidping/esp32-agent/commit/1a9fdabe83f70d34886ba6edf06cffa0ff74f9ab))


### Bug Fixes

* flash a board that already runs this firmware without replugging it ([3e39d63](https://github.com/solidping/esp32-agent/commit/3e39d635f700cd44019ee22a429d5c4b6d3766af), [1f9a855](https://github.com/solidping/esp32-agent/commit/1f9a855dbcc4bfcd343dab7714f901085928b5e9))
* keep the settings when flashing a board ([2299f6e](https://github.com/solidping/esp32-agent/commit/2299f6e2970ebba646756f01ebced5aaef906ee5))
