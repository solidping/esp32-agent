#!/bin/sh
# Starts the QEMU builds and a stand-in server, then runs the browser tests: the wired board, then the one with a hotspot.
set -eu
cd "$(dirname "$0")/.."

cp dist/solidping-esp32-agent-qemu-eth.bin build-qemu/wired.bin
truncate -s 4M build-qemu/wired.bin
test/qemu.sh esp32-agent-qemu-eth wired.bin \
	-nic user,model=open_eth,hostfwd=tcp:127.0.0.1:8072-:80,hostfwd=udp:127.0.0.1:5454-:5353
trap 'docker logs esp32-agent-qemu-eth >build-qemu/wired.log 2>&1; docker rm -f esp32-agent-qemu-eth >/dev/null' EXIT
node test/wired.test.cjs
docker logs esp32-agent-qemu-eth >build-qemu/wired.log 2>&1
docker rm -f esp32-agent-qemu-eth >/dev/null

cp dist/solidping-esp32-agent-qemu.bin build-qemu/flash.bin
truncate -s 4M build-qemu/flash.bin
rm -rf build-qemu/site

test/qemu.sh esp32-agent-qemu flash.bin -nic user,id=net,model=open_eth,hostfwd=tcp:127.0.0.1:8071-:80 \
	-object filter-dump,id=dump,netdev=net,file=/build/network.pcap
trap 'docker logs esp32-agent-qemu >build-qemu/console.log 2>&1; docker rm -f esp32-agent-qemu >/dev/null' EXIT

node test/portal.test.cjs
