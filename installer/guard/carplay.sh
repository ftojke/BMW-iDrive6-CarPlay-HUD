# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
# QNX pidin -p NAME arg prints a header even when NAME isn't running.
# Validate the query against pidin itself. Never expose process arguments.
carplay_rows() {
    read -r col1 col2 || return 2
    test "$col1 $col2" = "pid Arguments" || return 2
    seen=0
    while read -r number program args; do
        case "$number" in ''|*[!0-9]*) return 2 ;; esac
        test "${program##*/}" = "$1" || return 2
        seen=1
        if test "$1" = pidin; then continue; fi
        case "$args" in
            *iap2_wifi*|*iap2_Wifi.cfg*|*/dev/ipod_wifi*|*type=wifi*) return 1 ;;
            */dev/ipod_bt*iap2_bt*) ;; # Known Bluetooth-only instance
            *) return 2 ;;
        esac
    done
    if test "$1" = pidin && test "$seen" = 0; then return 2; fi
    return 0
}
carplay_state() {
    for target in pidin mm-ipod mm-ipod.real; do
        rows=$(pidin -p "$target" arg 2>&1) || { echo UNKNOWN; return; }
        # The stock head unit has shell echo but no printf utility.
        echo "$rows" | carplay_rows "$target"
        case $? in
            0) ;;
            1) echo ACTIVE; return ;;
            *) echo UNKNOWN; return ;;
        esac
    done
    echo CLEAR
}
