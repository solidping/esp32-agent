# Everything builds in Espressif's Docker image: no toolchain to install.
IDF_VERSION := v6.1.1
BOARD ?= m5nanoc6

# The files built are the caller's, not root's.
UID := $(shell id -u)
GID := $(shell id -g)
BUILD := build-$(BOARD)
IDF = docker run --rm --user $(UID):$(GID) -v $(CURDIR):/project -w /project -e HOME=/tmp \
	-e IDF_GIT_SAFE_DIR=/project espressif/idf:$(IDF_VERSION)

# Every board of boards/, but the emulated ones.
BOARDS := $(filter-out qemu%,$(patsubst boards/%.defaults,%,$(wildcard boards/*.defaults)))

.PHONY: build boards test site clean

# dist/solidping-esp32-agent-<board>.bin: one file, flashed at address 0.
build:
	$(IDF) idf.py -B $(BUILD) -D SDKCONFIG=$(BUILD)/sdkconfig \
		-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/$(BOARD).defaults" build merge-bin
	mkdir -p dist
	cp $(BUILD)/merged-binary.bin dist/solidping-esp32-agent-$(BOARD).bin

boards:
	for board in $(BOARDS); do $(MAKE) build BOARD=$$board || exit 1; done

# Runs the firmware in QEMU, and its setup page in Chromium.
test:
	node --test test/releases.test.mjs
	mkdir -p build-host
	cc -Wall -Werror -Imain -o build-host/lights test/lights_test.c main/lights.c && build-host/lights
	cc -Wall -Werror -Imain -o build-host/backoff test/backoff_test.c main/backoff.c && build-host/backoff
	cc -Wall -Werror -D_GNU_SOURCE -fsanitize=address,undefined -Imain -Icomponents/cjson -o build-host/checks \
		test/checks_test.c main/config.c main/dns_message.c main/payload.c main/url.c components/cjson/cJSON.c -lm && \
		build-host/checks
	cc -Wall -Werror -D_GNU_SOURCE -fsanitize=address,undefined -Imain -o build-host/relay test/relay_test.c \
		main/allow_list.c main/relay_message.c && build-host/relay
	cc -Wall -Werror -fsanitize=address,undefined -Imain -o build-host/mdns test/mdns_test.c main/mdns_message.c && build-host/mdns
	$(MAKE) build BOARD=qemu
	$(MAKE) build BOARD=qemu-eth
	test/run.sh

# dist/site: https://esp32-agent.solidping.io, with the updates and the install button, from the GitHub releases.
# Needs Node, gh and UPDATE_KEY.
site:
	rm -rf dist/site
	mkdir -p dist
	cp -R site dist/site
	npm install --prefix build-site --no-save esp-web-tools@10
	cp -R build-site/node_modules/esp-web-tools/dist/web dist/site/web
	node scripts/releases.mjs dist/site

clean:
	rm -rf build-* dist
