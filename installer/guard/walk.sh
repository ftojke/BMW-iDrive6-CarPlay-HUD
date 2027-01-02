#!/bin/sh
# SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0

# Some shells interpret backslashes in echo even without an option.
echo_probe=$(echo '\c')
emit() {
    case "$2" in
        *[[:cntrl:]]*) exit 1 ;; # The listing and manifest use line delimiters.
    esac
    tail=$2
    escaped=
    if test -z "$echo_probe"; then
        while :; do
            case "$tail" in
                *\\*)
                    escaped=$escaped${tail%%\\*}'\\'
                    tail=${tail#*\\}
                    ;;
                *) break ;;
            esac
        done
    fi
    echo "$1 $escaped$tail"
}

walk() {
    case "$1" in
        @EXCLUDE@) emit X "$1"; return ;;
    esac
    if test -L "$1"; then
        emit L "$1"
    elif test -d "$1"; then
        emit D "$1"
        for entry in "$1"/* "$1"/.[!.]* "$1"/..?*; do
            if test -L "$entry" || test -e "$entry"; then
                walk "$entry"
            fi
        done
    elif test -f "$1"; then
        emit F "$1"
    elif test -e "$1"; then
        emit S "$1"
    else
        emit M "$1"
    fi
}

for root in @ROOTS@; do
    walk "$root"
done
echo CPHUD_WALK_END
