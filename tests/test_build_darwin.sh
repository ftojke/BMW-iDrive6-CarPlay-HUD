#!/usr/bin/env bash
# Checks the payload step of installer/build-darwin.sh against a fake repo
# tree: byte copies, CRLF->LF with a trailing LF, driver hash, license bundle.
set -euo pipefail
here=$(cd "$(dirname "$0")/.." && pwd)
tmp=$(mktemp -d); trap 'rm -rf "$tmp"' EXIT
fake=$tmp/repo; out=$tmp/payload
mkdir -p "$fake/build" "$fake/hook" "$fake/p0" "$fake/installer/guard" "$fake/src/most"
printf '\x7fELF\x00\r\n\xff' >"$fake/build/libnbt_carplay_hud_real.so"
printf 'hg\r\n\x00' >"$fake/build/cphud-hg"
printf 'waze' >"$fake/build/cphud-waze"
printf 'MOST\r\n\x00payload\xff' >"$fake/build/cphud-most"
printf 'MOST license text\n' >"$fake/src/most/NOTICE"
printf 'chk\r\n' >"$fake/installer/guard/check.arm"
printf '#!/bin/sh\r\necho hi\r\nexit 0' >"$fake/hook/mm-ipod-wrapper.sh"
printf 'a=1\r\nb=2\r\n' >"$fake/hook/iap2_ident.cfgfrag"
printf '1.2.3-test\r\n' >"$fake/VERSION"
printf 'FAKE REPO LICENSE\n' >"$fake/LICENSE"
printf '# note\r\nABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789  ipod-drvr-iap2.so\r\n' >"$fake/p0/baseline_hashes.txt"

REPO_ROOT=$fake PAYLOAD_DIR=$out "$here/installer/build-darwin.sh" --payload-only >/dev/null

fail() { echo "FAIL: $*" >&2; exit 1; }
script="$here/installer/build-darwin.sh"
[ "$(grep -Ec '^MACOS_MIN=13\.0$' "$script")" -eq 1 ] || fail "expected one MACOS_MIN=13.0 definition"
if grep -En 'MACOSX_DEPLOYMENT_TARGET=|\-mmacosx-version-min=|LSMinimumSystemVersion' "$script" | grep -Ev '(MACOSX_DEPLOYMENT_TARGET=\$MACOS_MIN|\-mmacosx-version-min=\$MACOS_MIN|<key>LSMinimumSystemVersion</key><string>\$MACOS_MIN</string>)'; then
  fail "macOS minimum setting does not use MACOS_MIN"
fi
if grep -En '12\.[0-9]+|13\.[0-9]+' "$script" | grep -Ev '^[0-9]+:MACOS_MIN=13\.0$'; then
  fail "hard-coded macOS version found outside MACOS_MIN definition"
fi
same() { cmp -s "$1" "$2" || fail "$2 differs from $1"; }
same "$fake/build/libnbt_carplay_hud_real.so" "$out/libnbt_carplay_hud.so"
same "$fake/build/cphud-hg" "$out/cphud-hg"
same "$fake/build/cphud-waze" "$out/cphud-waze"
same "$fake/build/cphud-most" "$out/cphud-most"
same "$fake/installer/guard/check.arm" "$out/check"
printf '#!/bin/sh\necho hi\nexit 0\n' >"$tmp/w"; same "$tmp/w" "$out/mm-ipod-wrapper.sh"
printf 'a=1\nb=2\n' >"$tmp/c"; same "$tmp/c" "$out/iap2_ident.cfgfrag"
printf '1.2.3-test\n' >"$tmp/v"; same "$tmp/v" "$out/VERSION"
printf 'ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789ABCDEF0123456789\n' >"$tmp/d"; same "$tmp/d" "$out/driver.sha256"
grep -q 'FAKE REPO LICENSE' "$out/LICENSE.txt" || fail "repo license missing"
grep -q 'MOST license text' "$out/LICENSE.txt" || fail "MOST license missing"
grep -q 'golang.org/x/crypto' "$out/LICENSE.txt" || fail "x/crypto license missing"
grep -q 'golang.org/x/sys' "$out/LICENSE.txt" || fail "x/sys license missing"
grep -q 'Redistribution' "$out/LICENSE.txt" || fail "BSD text missing"

mv "$fake/build/cphud-most" "$tmp/cphud-most"
if REPO_ROOT=$fake PAYLOAD_DIR=$tmp/p-missing-most "$here/installer/build-darwin.sh" --payload-only >/dev/null 2>&1; then
  fail "missing cphud-most must abort"
fi
mv "$tmp/cphud-most" "$fake/build/cphud-most"
mv "$fake/src/most/NOTICE" "$tmp/most-notice"
if REPO_ROOT=$fake PAYLOAD_DIR=$tmp/p-missing-notice "$here/installer/build-darwin.sh" --payload-only >/dev/null 2>&1; then
  fail "missing MOST NOTICE must abort"
fi
mv "$tmp/most-notice" "$fake/src/most/NOTICE"

printf 'x' >"$fake/p0/baseline_hashes.txt"
if REPO_ROOT=$fake PAYLOAD_DIR=$tmp/p2 "$here/installer/build-darwin.sh" --payload-only >/dev/null 2>&1; then
  fail "missing driver baseline must abort"
fi
echo "PASS test_build_darwin"
