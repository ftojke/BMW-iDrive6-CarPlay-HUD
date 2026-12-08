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
} cp_waze_state_t;

#ifdef __cplusplus
}
#endif

#endif
