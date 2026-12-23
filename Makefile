# Everything builds in Espressif's Docker image: no toolchain to install.
IDF_VERSION := v6.1.1
BOARD ?= m5nanoc6

BUILD := build-$(BOARD)
IDF = docker run --rm -v $(CURDIR):/project -w /project -e HOME=/tmp \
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
	$(MAKE) build BOARD=qemu
	test/run.sh

clean:
	rm -rf build-* dist
