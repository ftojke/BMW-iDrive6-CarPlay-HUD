#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# CarPlay -> BMW HUD/KOMBI: mm-ipod wrapper (deployed as /opt/conn/bin/carplay/mm-ipod).
#
# Connectivity launches TWO mm-ipod instances from the same path: one for Bluetooth iAP2 (iap2.cfg) and one
# for the CarPlay Wi-Fi transport (iap2_Wifi.cfg). We preload the route-guidance hook ONLY for the CarPlay
# Wi-Fi instance; the Bluetooth instance runs byte-for-byte stock. The real binary is kept as mm-ipod.real.
#
# Fail-safe: if the hook .so is missing/unreadable, LD_PRELOAD of a missing lib is ignored by the loader and
# mm-ipod still starts. Removing the hook = restore mm-ipod.real over this wrapper (see rollback).
#
# SAFETY SELF-TEST: before preloading the hook into the real mm-ipod, we load it in a throwaway /bin/uname.
# If the QNX loader can't map/relocate the .so (or its constructor faults), uname exits non-zero and we do NOT
# set LD_PRELOAD -> mm-ipod runs byte-for-byte stock. This is what stops a bad build from ever crashing CarPlay
# (the system auto-launches this wrapper whenever CarPlay Wi-Fi is probed, so it must be crash-proof here).
HOOK=/opt/aa-cp/libnbt_carplay_hud.so
case "$*" in
    *iap2_wifi*)
        if [ -r "$HOOK" ] && LD_PRELOAD="$HOOK" NBT_CARPLAY_SELFTEST=1 /bin/uname >/dev/null 2>&1; then
            # Start standalone sidecars BEFORE exporting hook env vars so helper daemons run clean.
            WAZE_BIN=/opt/aa-cp/cphud-waze
            if [ -x "$WAZE_BIN" ]; then
                WAZE_PID=""
                [ -r /dev/shmem/cphud_waze.pid ] && WAZE_PID=`cat /dev/shmem/cphud_waze.pid 2>/dev/null`
                if [ -z "$WAZE_PID" ] || ! kill -0 "$WAZE_PID" 2>/dev/null; then
                    "$WAZE_BIN" </dev/null >/dev/null 2>&1 &
                fi
            fi
            HG_BIN=/opt/aa-cp/cphud-hg
            if [ -x "$HG_BIN" ] && "$HG_BIN" --selftest >/dev/null 2>&1; then
                HG_PID=""
                [ -r /dev/shmem/cphud_hg.pid ] && HG_PID=`cat /dev/shmem/cphud_hg.pid 2>/dev/null`
                if [ -z "$HG_PID" ] || ! kill -0 "$HG_PID" 2>/dev/null; then
                    "$HG_BIN" </dev/null >/dev/null 2>&1 &
                fi
            fi
            export LD_PRELOAD="$HOOK"
            export NBT_CARPLAY_HUD=1
            export NBT_CARPLAY_LOG=/dev/shmem/cphud.log
            [ -f /dev/shmem/cphud.debug ] && export NBT_CARPLAY_DEBUG=1
        fi
        ;;
esac
exec /opt/conn/bin/carplay/mm-ipod.real "$@"
