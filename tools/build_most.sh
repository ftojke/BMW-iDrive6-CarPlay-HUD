#!/bin/bash
set -eu
cd "$(dirname "$0")/.."
mkdir -p build
docker run --rm --network none -v "$PWD/src:/src:ro" -v "$PWD/build:/out" \
  qnx65-armv7-toolchain:8.5 sh -ec '
  P=arm-unknown-nto-qnx6.5.0eabi
  $P-g++ -std=gnu++11 -Wno-narrowing -O2 -fno-strict-aliasing -fno-exceptions -fno-rtti -ffunction-sections -fdata-sections \
    /src/most_daemon.cpp -static-libgcc -static-libstdc++ -Wl,--gc-sections -lsocket -o /tmp/cphud-most
  $P-strip /tmp/cphud-most
  $P-readelf -d /tmp/cphud-most | grep NEEDED
  cp /tmp/cphud-most /out/cphud-most'
