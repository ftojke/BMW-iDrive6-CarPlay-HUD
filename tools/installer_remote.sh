#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# Invoked only after the Windows preflight and byte-for-byte upload verification.
set -eu
ACTION=$1
STAGE=$2
DEST=/fs/sda0/opt/aa-cp
DATA=/var/opt/aa-cp
BIN=/fs/sda0/opt/conn/bin/carplay/mm-ipod
CFG=/var/opt/conn/carplay/iap2_Wifi.cfg
LOCK=/tmp/cphud-installer.lock
WRITABLE=0
SNAPSHOT=0
COMMITTED=0
HAD_DEST=0
HAD_REAL=0
HAD_ORIG=0
HAD_DATA=0

case "$ACTION" in install|uninstall) ;; *) echo "Invalid action" >&2; exit 1 ;; esac
case "$STAGE" in /tmp/cphud-installer-*) ;; *) echo "Invalid staging path" >&2; exit 1 ;; esac
test -d "$STAGE"
test ! -L "$DEST"
test ! -L "$DATA"
test ! -L "$BIN"
test ! -L "$BIN.real"
test ! -L "$CFG"
test ! -L "$CFG.orig"
test ! -e "$BIN.new"
mkdir "$LOCK" || { echo "Another operation or an interrupted installer holds $LOCK. Inspect before retrying." >&2; exit 1; }

finish() {
    result=$?
    trap - 0 HUP INT TERM
    if [ "$SNAPSHOT" = 1 ] && [ "$COMMITTED" = 0 ]; then
        echo "Operation failed. Restoring previous files..." >&2
        # Attempt every restore even if one fails; preserve STAGE for manual recovery.
        cp -p "$STAGE/previous-mm-ipod" "$BIN" || result=1
        cp -p "$STAGE/previous-config" "$CFG" || result=1
        if [ "$HAD_DEST" = 1 ]; then
            rm -rf "$DEST" && cp -Rp "$STAGE/previous-aa-cp" "$DEST" || result=1
        else
            rm -rf "$DEST" || result=1
        fi
        if [ "$HAD_REAL" = 0 ]; then rm -f "$BIN.real" || result=1; fi
        if [ "$HAD_ORIG" = 0 ]; then
            rm -f "$CFG.orig" || result=1
        else
            cp -p "$STAGE/previous-config-orig" "$CFG.orig" || result=1
        fi
        if [ "$ACTION" = uninstall ] && [ "$HAD_DATA" = 1 ]; then
            rm -rf "$DATA" && cp -Rp "$STAGE/previous-data" "$DATA" || result=1
        fi
        rm -f "$BIN.new" || result=1
        echo "Recovery files retained in $STAGE. Reboot only after checking the restored files." >&2
    fi
    if [ "$WRITABLE" = 1 ]; then
        sync || result=1
        mount -ur /fs/sda0 || { echo "ERROR: Could not remount /fs/sda0 read-only." >&2; result=1; }
    fi
    rmdir "$LOCK" || result=1
    if [ "$result" = 0 ]; then echo "[7/7] Applying and verifying files... OK"; fi
    exit "$result"
}
trap finish 0
trap 'exit 1' HUP INT TERM

if [ "$ACTION" = uninstall ]; then
    test -f "$BIN.real" && test -f "$CFG.orig"
fi

# Snapshot before changing persistent files, including an existing installation on update.
cp -p "$BIN" "$STAGE/previous-mm-ipod"
cp -p "$CFG" "$STAGE/previous-config"
cmp "$STAGE/previous-mm-ipod" "$STAGE/expected-mm-ipod"
cmp "$STAGE/previous-config" "$STAGE/expected-config"
if [ -d "$DEST" ]; then
    cp -Rp "$DEST" "$STAGE/previous-aa-cp"
    HAD_DEST=1
fi
if [ -f "$BIN.real" ]; then HAD_REAL=1; fi
if [ -f "$CFG.orig" ]; then
    cp -p "$CFG.orig" "$STAGE/previous-config-orig"
    HAD_ORIG=1
fi
if [ "$ACTION" = uninstall ] && [ -d "$DATA" ]; then
    cp -Rp "$DATA" "$STAGE/previous-data"
    HAD_DATA=1
fi

if [ "$ACTION" = install ]; then
    echo "[6/7] Running self-tests..."
    chmod 755 "$STAGE/libnbt_carplay_hud.so" "$STAGE/cphud-waze" "$STAGE/cphud-hg"
    LD_PRELOAD="$STAGE/libnbt_carplay_hud.so" NBT_CARPLAY_SELFTEST=1 /bin/uname
    "$STAGE/cphud-waze" --selftest
    "$STAGE/cphud-hg" --selftest
    echo "[6/7] Running self-tests... OK"
fi

# Refuse a live update: running binaries must not be overwritten. No process is killed here.
if pidin ar > "$STAGE/processes"; then
    if grep -E 'mm-ipod.*iap2_wifi|cphud-waze|cphud-hg' "$STAGE/processes" > /dev/null; then
        echo "Disconnect CarPlay, reboot the head unit, and retry before reconnecting the phone." >&2
        exit 1
    else
        grep_result=$?
        if [ "$grep_result" != 1 ]; then
            echo "Could not inspect running CarPlay processes." >&2
            exit 1
        fi
    fi
else
    echo "Could not check running CarPlay processes." >&2
    exit 1
fi

echo "[7/7] Applying and verifying files..."
mount -uw /fs/sda0
WRITABLE=1
SNAPSHOT=1
if [ "$ACTION" = install ]; then
    mkdir -p "$DEST"
    for file in libnbt_carplay_hud.so cphud-waze cphud-hg mm-ipod-wrapper.sh VERSION; do
        cp "$STAGE/$file" "$DEST/$file.new"
        if [ "$file" != VERSION ]; then chmod 755 "$DEST/$file.new"; fi
        cmp "$STAGE/$file" "$DEST/$file.new"
        mv -f "$DEST/$file.new" "$DEST/$file"
    done
    if [ "$HAD_REAL" = 0 ]; then cp -p "$BIN" "$BIN.real"; fi
    cmp "$BIN.real" "$STAGE/stock-mm-ipod"
    if [ "$HAD_ORIG" = 0 ] || [ "$HAD_DEST" = 0 ]; then cp -p "$CFG" "$CFG.orig"; fi
    cp -p "$CFG" "$STAGE/new-config"
    if grep -q '^\[ident\]' "$STAGE/new-config"; then
        :
    else
        grep_result=$?
        test "$grep_result" = 1
        cat "$STAGE/iap2_ident.cfgfrag" >> "$STAGE/new-config"
    fi
    cp "$STAGE/new-config" "$CFG"
    cmp "$STAGE/new-config" "$CFG"
    cp "$DEST/mm-ipod-wrapper.sh" "$BIN.new"
    chmod 755 "$BIN.new"
    cmp "$DEST/mm-ipod-wrapper.sh" "$BIN.new"
    mv -f "$BIN.new" "$BIN"
    cmp "$DEST/mm-ipod-wrapper.sh" "$BIN"
else
    cp -p "$BIN.real" "$BIN.new"
    cmp "$BIN.real" "$BIN.new"
    mv -f "$BIN.new" "$BIN"
    cp -p "$CFG.orig" "$CFG"
    cmp "$STAGE/stock-mm-ipod" "$BIN"
    cmp "$CFG.orig" "$CFG"
    rm -rf "$DEST"
    rm -rf "$DATA"
fi
sync
# Keep the originals even after uninstall, so interrupted cleanup cannot destroy recovery copies.
COMMITTED=1
