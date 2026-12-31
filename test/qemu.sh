#!/bin/sh
# Starts a board in QEMU: test/qemu.sh <container> <flash, in build-qemu/> [more options of QEMU]
# What is written to /tmp/in goes to its console.
set -eu
cd "$(dirname "$0")/.."
IDF_VERSION=$(sed -n 's/^IDF_VERSION := //p' Makefile)
name=$1 flash=$2
shift 2

docker rm -f "$name" >/dev/null 2>&1 || true
docker run -d --name "$name" --network host -v "$PWD/build-qemu:/build" \
	"espressif/idf:$IDF_VERSION" sh -c 'rm -f /tmp/in; mkfifo /tmp/in; exec "$@" <>/tmp/in' _ qemu-system-riscv32 -nographic -machine esp32c3 \
	-drive "file=/build/$flash,if=mtd,format=raw" \
	-global driver=timer.esp32c3.timg,property=wdt_disable,value=true "$@" >/dev/null
