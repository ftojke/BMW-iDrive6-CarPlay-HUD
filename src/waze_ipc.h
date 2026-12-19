/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * CarPlay -> BMW HUD/KOMBI: shared-memory IPC contract between hook/cp_hook.c (inside mm-ipod)
 * and the standalone Waze screen-capture daemon (cphud-waze).
 *
 * All files live in /dev/shmem (QNX RAM filesystem, zero flash I/O, cleaned automatically on reboot).
 * Keeping screen capture out of mm-ipod guarantees that a libscreen stall or crash can never affect
 * CarPlay or native iAP2 route guidance (Apple Maps / Google Maps).
 */
#ifndef CP_WAZE_IPC_H
#define CP_WAZE_IPC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CP_WAZE_CTL_PATH       "/dev/shmem/cphud_waze.ctl"
#define CP_WAZE_STATE_PATH     "/dev/shmem/cphud_waze.state"
#define CP_WAZE_STATE_TMP_PATH "/dev/shmem/cphud_waze.state.tmp"
#define CP_WAZE_PID_PATH       "/dev/shmem/cphud_waze.pid"
#define CP_WAZE_LOG_PATH       "/dev/shmem/cphud_waze.log"
#define CP_WAZE_REC_VAR_DIR    "/var/opt/aa-cp/waze_rec"
#define CP_WAZE_REC_SHMEM_DIR  "/dev/shmem/waze_rec"

#define CP_WAZE_STATE_MAGIC    0x57415A45u /* "WAZE" */
#define CP_WAZE_STATE_VERSION  1u
#define CP_WAZE_STALE_MS       4500        /* max age before hook considers daemon output stale */
#define CP_WAZE_HAS_LANES      0x0100u     /* low byte of flags retains the layout */
#define CP_WAZE_MAX_LANES      8

/* Fixed-size snapshot written atomically by cphud-waze and read by cp_hook.c's worker thread. */
typedef struct {
    uint32_t magic;
    uint16_t version;
    uint16_t flags;
    int64_t  ts_ms;          /* CLOCK_MONOTONIC milliseconds when written */
    int32_t  valid;          /* 1 = active Waze maneuver, 0 = cleared / no card */
    int32_t  direction;      /* cp::kombi::Direction */
    int32_t  roundabout_exit;/* 1..9 if parsed inside roundabout ring, else 0 */
    int32_t  arrival;        /* 1 = destination flag */
    int32_t  unit;           /* cp::kombi::Unit (0=km,1=mi,3=m,4=yd,5=ft) */
    int32_t  distance_m;     /* approximate distance in metres (diagnostics) */
    char     dist_text[16];  /* formatted distance string without unit, e.g. "260", "1.2" */
    char     road[128];      /* UTF-8 street / exit name, e.g. "Prvomajska" */
    /* Optional v1 extension. Older hooks read only the original prefix. */
    int32_t  lane_count;
    uint8_t  lane_kind[CP_WAZE_MAX_LANES];
    uint8_t  lane_arrow[CP_WAZE_MAX_LANES];
} cp_waze_state_t;

#define CP_WAZE_BASE_SIZE offsetof(cp_waze_state_t, lane_count)

/* Older writers can leave a previous extension in shared memory. Require
 * the flag, a complete snapshot and a valid row before using any of it. */
static inline int cp_waze_lane_count(const cp_waze_state_t* st, size_t bytes) {
    int i, take = 0;
    if (bytes != sizeof(*st) || st->flags != CP_WAZE_HAS_LANES ||
        !st->valid || st->arrival || st->lane_count < 2 || st->lane_count > CP_WAZE_MAX_LANES)
        return 0;
    for (i = 0; i < st->lane_count; ++i) {
        if (st->lane_kind[i] == 1) ++take;
        else if (st->lane_kind[i] != 2) return 0;
        if (st->lane_arrow[i] < 1 || st->lane_arrow[i] > 9) return 0;
    }
    return take ? st->lane_count : 0;
}

#ifdef __cplusplus
}
#endif

#endif
