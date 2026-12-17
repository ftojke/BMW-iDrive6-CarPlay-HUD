#!/bin/sh
# Embedded in the installer. Sent as ONE complete SSH exec request.
# Tokens come only from fixed operation names and a random hexadecimal nonce.
set +e
PATH=/bin:/usr/bin:/sbin:/usr/sbin
export PATH
id=@TOKEN@
op=@OP@
p=/dev/shmem/cphud_$id
app=/fs/sda0/opt/aa-cp
bin=/fs/sda0/opt/conn/bin/carplay/mm-ipod
cfg=/var/opt/conn/carplay/iap2_Wifi.cfg
lock=/dev/shmem/cphud_install.lock
files="libnbt_carplay_hud.so cphud-waze cphud-hg mm-ipod-wrapper.sh VERSION"
pending=
saved=
created=
committed=0
armed=0
step=preflight
mode() { "$p.check"; }
@CARPLAY_GUARD@
require_disconnected() {
    case "$(carplay_state)" in
        CLEAR) return 0 ;;
        ACTIVE) step=carplay-active; exit 75 ;;
        *) step=carplay-unknown; exit 75 ;;
    esac
}

# Each target stays in place until its replacement is complete.
# All destination paths below are fixed strings without whitespace.
prepare() {
    pending="$2 $pending"
    if test "$2" = "$cfg" || test "$2" = "$cfg.orig"; then
        cp -p "$cfg" "$2.new.$id" && cat "$1" > "$2.new.$id"
    else
        cp "$1" "$2.new.$id" && chmod "$3" "$2.new.$id"
    fi
}
publish() {
    if test -f "$1"; then
        cp -p "$1" "$1.old.$id" || { rm -f "$1.old.$id"; return 1; }
        saved="$1 $saved"
    else
        created="$1 $created"
    fi
    mv -f "$1.new.$id" "$1"
}
withdraw() {
    if test -f "$1"; then
        mv -f "$1" "$1.old.$id" || return 1
        saved="$1 $saved"
    fi
    return 0
}

restore() {
    # Ignore termination signals while recovering. Never let cleanup errors
    # skip remount. Check the kernel flag even when mount returns success.
    for delay in 0 1 2; do
        if test "$delay" != 0; then sleep "$delay" 2>/dev/null || :; fi
        mount -ur /fs/sda0
        if test "$(mode)" = RO; then return 0; fi
    done
    return 1
}

finish() {
    result=$1
    trap '' 1 2 13 15
    trap - 0
    rollback=ok
    cleanup=ok
    state=UNCHANGED
    if test "$armed" = 1; then
        if test "$committed" = 0; then
            for dest in $saved; do
                mv -f "$dest.old.$id" "$dest" || rollback=failed
            done
            for dest in $created; do
                rm -f "$dest" || rollback=failed
            done
        else
            for dest in $saved; do
                rm -f "$dest.old.$id" || cleanup=failed
            done
        fi
        for dest in $pending; do
            rm -f "$dest.new.$id" || cleanup=failed
        done
        if command -v sync >/dev/null 2>&1; then sync || cleanup=failed; fi
        if restore; then state=RO; else state=UNVERIFIED; result=90; fi
    fi
    rm -f "$lock" || cleanup=failed
    if test "$cleanup" != ok || test "$rollback" != ok; then result=91; fi
    echo "CPHUD_END $state $step $rollback $cleanup"
    exit "$result"
}

apply() {
    if test "$op" = uninstall; then
        step=prepare-stock
        prepare "$bin.real" "$bin" 755 || return 1
        if test -f "$cfg.orig"; then prepare "$cfg.orig" "$cfg" 644 || return 1; fi
        step=restore-stock
        publish "$bin" || return 1
        if test -f "$cfg.orig"; then
            publish "$cfg" && withdraw "$cfg.orig" || return 1
        fi
        withdraw "$bin.real" || return 1
        step=remove-payload
        for f in $files; do withdraw "$app/$f" || return 1; done
        withdraw /var/opt/aa-cp/hg.off || return 1
    else
        step=prepare-payload
        mkdir -p "$app" || return 1
        for f in $files; do
            step=copy-$f
            prepare "$p.$f" "$app/$f" 755 || return 1
        done
        step=prepare-wrapper
        prepare "$p.mm-ipod-wrapper.sh" "$bin" 755 || return 1
        if test "$op" = install; then
            prepare "$bin" "$bin.real" 755 && publish "$bin.real" || return 1
        fi
        step=prepare-config
        if test -f "$p.config"; then
            if ! test -f "$cfg.orig"; then
                prepare "$cfg" "$cfg.orig" 644 && publish "$cfg.orig" || return 1
            fi
            prepare "$p.config" "$cfg" 644 || return 1
        fi
        step=activate-payload
        for f in $files; do publish "$app/$f" || return 1; done
        if test -f "$p.config"; then publish "$cfg" || return 1; fi
        step=activate-wrapper
        publish "$bin" || return 1
    fi
    step=complete
    committed=1
    return 0
}

# Refuse a competing operation or a changed installation state.
( set -C; echo "$id" > "$lock" ) 2>/dev/null || exit 70
trap 'finish $?' 0
trap 'exit 71' 1 2 15
trap '' 13
test "$(mode)" = RO || exit 72
case "$op" in
    install) test ! -f "$bin.real" || exit 73 ;;
    update|uninstall) test -f "$bin.real" || exit 73 ;;
    *) exit 74 ;;
esac
require_disconnected
slay -s TERM -Q cphud-hg 2>/dev/null || :
sleep 1 2>/dev/null || :
slay -Q cphud-waze 2>/dev/null || :
slay -Q cphud-hg 2>/dev/null || :
rm -f /dev/shmem/cphud_hg.pid /dev/shmem/cphud_hg.ready /dev/shmem/cphud_waze.pid /dev/shmem/cphud_waze.state.tmp || exit 76
require_disconnected
step=mount
armed=1
mount -uw /fs/sda0 || exit 77
test "$(mode)" = RW || exit 78
apply || exit 79
exit 0
