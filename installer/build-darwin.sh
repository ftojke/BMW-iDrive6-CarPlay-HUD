#!/usr/bin/env bash
# Build the macOS installer: payload -> checks -> universal .app -> .dmg.
# Usage: build-darwin.sh [--payload-only] [--tests-only]
# Env overrides (used by tests): REPO_ROOT, PAYLOAD_DIR.
set -euo pipefail
MACOS_MIN=13.0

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
  copy_payload "$repo/build/cphud-most" cphud-most
  copy_payload "$repo/hook/mm-ipod-wrapper.sh" mm-ipod-wrapper.sh lf
  copy_payload "$repo/hook/iap2_ident.cfgfrag" iap2_ident.cfgfrag lf
  copy_payload "$repo/VERSION" VERSION lf
  copy_payload "$repo/installer/guard/check.arm" check

  local line
  line=$(tr -d '\r' <"$repo/p0/baseline_hashes.txt" | grep -E '^[A-F0-9]{64} +ipod-drvr-iap2\.so$' | head -n1 || true)
  [ -n "$line" ] || { echo "Driver baseline missing" >&2; exit 1; }
  printf '%s\n' "${line:0:64}" >"$payload/driver.sha256"

  go mod download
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
      dir=$(go list -m -f '{{.Dir}}' "$name")
      [ -f "$dir/LICENSE" ] || { echo "License missing for $name" >&2; exit 1; }
      echo; echo "$name"; cat "$dir/LICENSE"
    done
    echo; cat "$repo/src/most/NOTICE"
  } >"$payload/LICENSE.txt"
}

prepare_payload
if [ "$mode" = payload ]; then exit 0; fi

go mod verify
go vet ./...
go test -p 2 -timeout 300s -count=1 ./...
if [ "$mode" = tests ]; then exit 0; fi

version=$(tr -d '\r\n' <"$payload/VERSION")
numeric=$(printf '%s' "${version#v}" | sed -E 's/^([0-9]+(\.[0-9]+){0,2}).*/\1/')
dest=$repo/build/macos-installer
app="$dest/BMW CarPlay HUD Installer.app"
dmg=$dest/BMW-CarPlay-HUD-Installer-$version.dmg
work=$(mktemp -d); trap 'rm -rf "$work"' EXIT
rm -rf "$app" "$dmg"
mkdir -p "$dest"

export CGO_ENABLED=1 GOOS=darwin MACOSX_DEPLOYMENT_TARGET=$MACOS_MIN
export CGO_CFLAGS=-mmacosx-version-min=$MACOS_MIN CGO_LDFLAGS=-mmacosx-version-min=$MACOS_MIN
GOARCH=arm64 CC='clang -arch arm64' go build -buildvcs=false -trimpath -o "$work/arm64" .
GOARCH=amd64 CC='clang -arch x86_64' go build -buildvcs=false -trimpath -o "$work/amd64" .

mkdir -p "$app/Contents/MacOS" "$app/Contents/Resources"
lipo -create "$work/arm64" "$work/amd64" -output "$app/Contents/MacOS/CarPlay HUD Installer"
cat >"$app/Contents/Info.plist" <<PLIST
<?xml version="1.0" encoding="UTF-8"?>
<!DOCTYPE plist PUBLIC "-//Apple//DTD PLIST 1.0//EN" "http://www.apple.com/DTDs/PropertyList-1.0.dtd">
<plist version="1.0">
<dict>
  <key>CFBundleIdentifier</key><string>io.github.ftojke.carplayhud.installer</string>
  <key>CFBundleName</key><string>CarPlay HUD Installer</string>
  <key>CFBundleDisplayName</key><string>BMW CarPlay HUD Installer</string>
  <key>CFBundleExecutable</key><string>CarPlay HUD Installer</string>
  <key>CFBundlePackageType</key><string>APPL</string>
  <key>CFBundleShortVersionString</key><string>${version#v}</string>
  <key>CFBundleVersion</key><string>${numeric}</string>
  <key>LSMinimumSystemVersion</key><string>$MACOS_MIN</string>
  <key>NSHighResolutionCapable</key><true/>
  <key>NSPrincipalClass</key><string>NSApplication</string>
  <key>NSLocalNetworkUsageDescription</key><string>The installer connects over Ethernet to the BMW head unit you enter.</string>
</dict>
</plist>
PLIST
plutil -lint "$app/Contents/Info.plist" >/dev/null

codesign --force --deep --sign - "$app"
codesign --verify --strict --verbose=2 "$app"

stage=$work/dmg
mkdir -p "$stage"
cp -R "$app" "$stage/"
ln -s /Applications "$stage/Applications"
hdiutil create -quiet -volname "CarPlay HUD Installer" -srcfolder "$stage" -format UDZO -ov "$dmg"
echo "lipo: $(lipo -archs "$app/Contents/MacOS/CarPlay HUD Installer")"
shasum -a 256 "$dmg"
