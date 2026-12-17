#!/bin/sh
set -eu
cd "$(dirname "$0")"
work=$(mktemp -d)
cp check.c "$work/"
docker run --network none --rm -v "$work:/w" -w /w qnx65-armv7-toolchain:8.5 sh -ec '
p=arm-unknown-nto-qnx6.5.0eabi
$p-gcc -Wall -Wextra -Werror -std=gnu99 -O2 -static-libgcc check.c -o check
$p-strip check
$p-readelf -d check | grep NEEDED
'
cp "$work/check" check.arm
sha256sum check.arm
