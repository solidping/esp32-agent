# Everything builds in Espressif's Docker image: no toolchain to install.
IDF_VERSION := v6.1.1
BOARD ?= m5nanoc6

# The files built are the caller's, not root's.
UID := $(shell id -u)
GID := $(shell id -g)
BUILD := build-$(BOARD)
IDF = docker run --rm --user $(UID):$(GID) -v $(CURDIR):/project -w /project -e HOME=/tmp \
	-e IDF_GIT_SAFE_DIR=/project espressif/idf:$(IDF_VERSION)

.PHONY: build test clean

# dist/solidping-esp32-agent-<board>.bin: one file, flashed at address 0.
build:
	$(IDF) idf.py -B $(BUILD) -D SDKCONFIG=$(BUILD)/sdkconfig \
		-D "SDKCONFIG_DEFAULTS=sdkconfig.defaults;boards/$(BOARD).defaults" build merge-bin
	mkdir -p dist
	cp $(BUILD)/merged-binary.bin dist/solidping-esp32-agent-$(BOARD).bin

# Runs the firmware in QEMU, and its setup page in Chromium.
test:
	mkdir -p build-host
	cc -Wall -Werror -Imain -o build-host/lights test/lights_test.c main/lights.c && build-host/lights
	$(MAKE) build BOARD=qemu
	test/run.sh

clean:
	rm -rf build-* dist
