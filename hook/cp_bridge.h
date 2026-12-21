/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * CarPlay -> BMW HUD/KOMBI: C ABI bridge between the C LD_PRELOAD hook (cp_hook.c) and the C++ route-guidance
 * logic (cp_rgi_state.hpp). The hook is plain C on its hot paths; everything with STL lives behind this surface.
 *
 * Threading: the hook feeds incoming control messages from the driver's receive thread (cp_bridge_on_message).
 * A single worker thread (owned by the hook) periodically calls cp_bridge_poll to push the current maneuver to
 * the KOMBI. The bridge serialises its own state with a mutex; callers pass the driver ctx opaquely.
 */
#ifndef CP_BRIDGE_H
#define CP_BRIDGE_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A KOMBI-ready maneuver snapshot the hook's worker sends through the SOME/IP client (kombi_client). All terms are
 * already in KOMBI vocabulary (see src/kombi_defs.hpp). */
typedef struct {
    int      valid;          /* 0 = nothing to show (guidance off / app not supported) */
    int      maneuver_index; /* >= 0 displayed maneuver index, else -1 */
    int      direction;      /* KOMBI ManeuverDescription enum */
    int      roundabout_exit;/* 1..19, else 0 */
    int      has_exit_angle; /* 1 if 0x5202/0x000B (or fallback) was present */
    int      exit_angle;     /* signed degrees (-180..+180) */
    int      arrival;        /* 1 = destination flag */
    int      road_is_fallback;/* 1 = road came from 0x5201 current_road (0x5202 after_road empty) */
    int      unit;           /* KOMBI distance unit byte */
    int      has_distance;
    long     distance_m;     /* metres to the next maneuver */
    char     dist_text[16];  /* formatted distance, KOMBI locale */
    char     road[128];      /* road to turn into */
    int      lane_count;     /* 0..8 */
    uint8_t  lane_kind[8];   /* 1 take, 2 other */
    uint16_t lane_extra[8]; /* additional direction bits */
    uint8_t  lane_arrow[8];  /* KOMBI lane arrow enum */
} cp_maneuver_t;

/* Opt-in diagnostics. Worker drains the queue, receive callbacks never do file I/O. */
#define CP_TRACE_CAP 32768
size_t cp_trace_drain(int enabled, char* dst);
void cp_trace_output(const cp_maneuver_t* raw, const cp_maneuver_t* shown);

/* Apple Maps can repeat an unchanged active maneuver at ~42 s intervals.
 * Keep the shorter watchdog for loading, rerouting and unsupported apps. */
static inline int cp_rg_fresh(int tick, int last, int guiding) {
    return last != 0 && (unsigned)tick - (unsigned)last <= (guiding ? 300u : 150u);
}

/* Lifecycle: called once when the hook attaches to a fresh iAP2 link session (Identify start), and on teardown. */
void cp_bridge_reset(void);

/* Feeds one decoded control-session message (msgid + params after the 2-byte id). Thread: driver recv thread.
 * Only route-guidance ids (0x5201/0x5202/0x5204) and 0x5203 change state; everything else is ignored.
 * Returns 1 if the message was route guidance (so the hook can log it), else 0. */
int cp_bridge_on_message(uint16_t msgid, const uint8_t* params, size_t len);

/* True if route guidance should be shown right now (app opted in via 0x14 AND the route is guiding). */
int cp_bridge_guidance_on(void);

/* True when a supported app is in RS_LOADING / RS_LOCATING (keeps active guidance session alive). */
int cp_bridge_guidance_holding(void);

/* Latest iAP2 RouteGuidanceState (0x5201 / 0x0001): 0=no-route, 1=set, 2=arrived, 3=loading, 4=locating, 5=rerouting, 6=proceed. */
int cp_bridge_route_state(void);

/* Fills *out with the current maneuver (out->valid = 0 when there is nothing to show). Thread: worker. */
void cp_bridge_current(cp_maneuver_t* out);

/* Fills *out with a safe straight-ahead fallback if 0x5202 has not arrived after the hold timeout. */
void cp_bridge_fallback_current(cp_maneuver_t* out);

/* One-line diagnostic (nav app name + whether it sends metadata + route state), for the hook log. */
const char* cp_bridge_describe(void);

/* Per-app route-guidance capability readout, for the always-on on-car diagnostic log. Copies the nav source
 * name (iAP2 0x5201 TLV 0x13, e.g. "Waze"/"Google Maps") into name_out, and reports the metadata gate:
 *   *supports_known = 1 once the phone has sent the 0x14 TLV for this source, else 0;
 *   *supports       = value of sourceSupportsRouteGuidance (0x14): 1 = app emits semantic cluster guidance,
 *                     0 = it does not (nothing the car can do). Thread: worker. */
void cp_bridge_source(char* name_out, int cap, int* supports_known, int* supports);

#ifdef __cplusplus
}
#endif

#endif
