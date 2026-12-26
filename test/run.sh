#!/bin/sh
# Starts the QEMU build and a stand-in server, then runs the browser tests.
set -eu
cd "$(dirname "$0")/.."
IDF_VERSION=$(sed -n 's/^IDF_VERSION := //p' Makefile)

cp dist/solidping-esp32-agent-qemu.bin build-qemu/flash.bin
truncate -s 4M build-qemu/flash.bin
rm -rf build-qemu/site

docker rm -f esp32-agent-qemu >/dev/null 2>&1 || true
docker run -d --name esp32-agent-qemu --network host -v "$PWD/build-qemu:/build" \
	"espressif/idf:$IDF_VERSION" sh -c 'rm -f /tmp/in; mkfifo /tmp/in; exec "$@" <>/tmp/in' _ qemu-system-riscv32 -nographic -machine esp32c3 \
	-drive file=/build/flash.bin,if=mtd,format=raw \
	-global driver=timer.esp32c3.timg,property=wdt_disable,value=true \
	-object filter-dump,id=dump,netdev=net,file=/build/network.pcap \
	-nic user,id=net,model=open_eth,hostfwd=tcp:127.0.0.1:8071-:80 >/dev/null
trap 'docker logs esp32-agent-qemu >build-qemu/console.log 2>&1; docker rm -f esp32-agent-qemu >/dev/null' EXIT

node test/portal.test.cjs
