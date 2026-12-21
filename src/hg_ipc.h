/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * CarPlay -> BMW HUD/KOMBI: shared-memory IPC contract between hook/cp_kombi.cpp (inside mm-ipod)
 * and the standalone G30 High-Guidance / countdown-bar sidecar daemon (cphud-hg).
 *
 * All files live in /dev/shmem (QNX RAM filesystem, zero flash I/O, cleaned automatically on reboot).
 * Keeping QNX Screen Display 1 + DisplaySink (0xB009) + vlan73 alias management in a separate process
 * guarantees that mm-ipod and CarPlay stay 100% isolated. If cphud-hg is absent, disabled, or exits
 * on preflight failure, cp_kombi.cpp seamlessly falls back to standard GS 2 arrows.
 */
#ifndef CP_HG_IPC_H
#define CP_HG_IPC_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_HG_STATE_PATH       "/dev/shmem/cphud_hg.state"
#define CP_HG_READY_PATH       "/dev/shmem/cphud_hg.ready"
#define CP_HG_PID_PATH         "/dev/shmem/cphud_hg.pid"
#define CP_HG_ALIAS_PATH       "/dev/shmem/cphud_hg.alias"
#define CP_HG_LOG_PATH         "/dev/shmem/cphud_hg.log"
#define CP_HG_OFF_SHMEM_PATH   "/dev/shmem/cphud_hg.off"
#define CP_HG_OFF_VAR_PATH     "/var/opt/aa-cp/hg.off"

#define CP_HG_STATE_MAGIC      0x43504847u /* "CPHG" */
#define CP_HG_STATE_VERSION    1u

#define CP_HG_ACTIVE_NONE      0u /* guidance cleared (send 0xB006 cancel + release PiP) */
#define CP_HG_ACTIVE_GUIDING   1u /* active CarPlay/Waze maneuver */
#define CP_HG_ACTIVE_YIELD     2u /* BMW factory nav active: release Display 1 + 0xB009 WITHOUT 0xB006 cancel */

/* Fixed-size seqlock-framed maneuver snapshot written in place (pwrite @ 0) by cp_kombi.cpp
 * and read by cphud-hg. QNX /dev/shmem does not support rename() (ENOSYS), so matching odd/even-free
 * nonzero seq_begin == seq_end guards against torn reads without blocking either process. */
typedef struct {
    uint32_t magic;           /* CP_HG_STATE_MAGIC */
    uint16_t version;         /* CP_HG_STATE_VERSION */
    uint16_t active;          /* CP_HG_ACTIVE_NONE / CP_HG_ACTIVE_GUIDING / CP_HG_ACTIVE_YIELD */
    uint32_t seq_begin;       /* increments on each write; valid snapshot requires seq_begin == seq_end != 0 */
    int32_t  owner_pid;       /* mm-ipod PID; cphud-hg auto-clears if owner_pid disappears */
    int64_t  ts_ms;           /* CLOCK_MONOTONIC milliseconds when written */
    int32_t  direction;       /* cp::kombi::Direction */
    int32_t  roundabout_exit; /* 1..19 if roundabout exit known, else 0 */
    int32_t  has_exit_angle;  /* 1 if exit_angle valid */
    int32_t  exit_angle;      /* signed degrees (-180..+180) */
    int32_t  arrival;         /* 1 = destination reached */
    int32_t  unit;            /* cp::kombi::Unit (0=km,1=mi,3=m,4=yd,5=ft) */
    int32_t  has_distance;    /* 1 if distance_m valid */
    int32_t  distance_m;      /* metres to next maneuver */
    int32_t  lane_count;      /* 0..8 */
    uint8_t  lane_kind[8];
    uint8_t  lane_arrow[8];
    char     dist_text[16];   /* formatted distance number without unit, e.g. "120", "1.4" */
    char     road[128];       /* UTF-8 street / exit name */
    uint32_t seq_end;         /* must match seq_begin */
    /* Optional trailer. Keep the v1 prefix and its seq_end for older readers. */
    uint16_t lane_extra[8];
    uint32_t extra_seq;
} cp_hg_state_t;

#ifdef __cplusplus
}
#endif

#endif
