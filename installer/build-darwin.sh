#!/usr/bin/env bash
# Build the macOS installer: payload -> checks -> universal .app -> .dmg.
# Usage: build-darwin.sh [--payload-only] [--tests-only]
# Env overrides (used by tests): REPO_ROOT, PAYLOAD_DIR.
set -euo pipefail

mode=full
for a in "$@"; do
  case $a in
    --payload-only) mode=payload ;;
    --tests-only) mode=tests ;;
    *) echo "unknown flag: $a" >&2; exit 2 ;;
  esac
done

here=$(cd "$(dirname "$0")" && pwd)
repo=${REPO_ROOT:-$(cd "$here/.." && pwd)}
payload=${PAYLOAD_DIR:-$here/payload}
cd "$here"

# Byte copy, or CRLF->LF with a guaranteed trailing LF (build.ps1 Copy-Payload).
copy_payload() { # src name [lf]
  if [ "${3:-}" = lf ]; then
    tr -d '\r' <"$1" >"$payload/$2"
    if [ -s "$payload/$2" ] && [ "$(tail -c1 "$payload/$2" | od -An -tx1 | tr -d ' ')" != 0a ]; then
      printf '\n' >>"$payload/$2"
    fi
  else
    cp "$1" "$payload/$2"
  fi
}

prepare_payload() {
  mkdir -p "$payload"
  copy_payload "$repo/build/libnbt_carplay_hud_real.so" libnbt_carplay_hud.so
  copy_payload "$repo/build/cphud-hg" cphud-hg
  copy_payload "$repo/build/cphud-waze" cphud-waze
  copy_payload "$repo/hook/mm-ipod-wrapper.sh" mm-ipod-wrapper.sh lf
  copy_payload "$repo/hook/iap2_ident.cfgfrag" iap2_ident.cfgfrag lf
  copy_payload "$repo/VERSION" VERSION lf
  copy_payload "$repo/installer/guard/check.arm" check

  local line
  line=$(tr -d '\r' <"$repo/p0/baseline_hashes.txt" | grep -E '^[A-F0-9]{64} +ipod-drvr-iap2\.so$' | head -n1 || true)
  [ -n "$line" ] || { echo "Driver baseline missing" >&2; exit 1; }
  printf '%s\n' "${line:0:64}" >"$payload/driver.sha256"

  local goroot golicense
  goroot=$(go env GOROOT)
  for golicense in "$goroot/LICENSE" "$(dirname "$goroot")/LICENSE"; do
    [ -f "$golicense" ] && break
    golicense=
  done
  [ -n "$golicense" ] || { echo "Go LICENSE not found" >&2; exit 1; }
  {
    cat "$repo/LICENSE"; echo
    cat "$golicense"
    for name in golang.org/x/crypto golang.org/x/sys; do
      echo; echo "$name"; cat "$(go list -m -f '{{.Dir}}' "$name")/LICENSE"
    done
  } >"$payload/LICENSE.txt"
}

prepare_payload
[ "$mode" = payload ] && exit 0
