#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
out=$(mktemp -d /tmp/cphud-most.XXXXXXXX)
cp -r src tests "$out/"
docker run --rm --network none -v "$out:/w" -w /w qnx65-armv7-toolchain:8.5 arm-unknown-nto-qnx6.5.0eabi-g++ -std=gnu++11 -Wno-narrowing -fno-strict-aliasing -O2 -static-libgcc -static-libstdc++ tests/test_most_qnx.cpp -lsocket -o most
export QEMU_TIMEOUT=32 QEMU_RUN_SECS=15
/root/qnx65-armv7-toolchain/tests/qemu-run.sh "$out/most" 8.5 | tee "$out/run.log"
grep -q 'RC4 MOST PASS' "$out/run.log"
