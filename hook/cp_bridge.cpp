// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI: C++ side of the bridge. Wraps cp::RgiState behind the cp_bridge.h C ABI.
//
// Mutex-guarded so the driver's receive thread (cp_bridge_on_message) and the hook's worker thread
// (cp_bridge_current / cp_bridge_guidance_on) can touch the same RGI state safely. No I/O here; the
// actual SOME/IP push to the KOMBI is done by the hook worker using the reused NBT-AAD kombi_client,
// fed from the cp_maneuver_t this bridge produces.
#include "cp_bridge.h"
#include "../src/cp_rgi_state.hpp"
#include "../src/kombi_defs.hpp"

#include <pthread.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>

namespace {

cp::RgiState g_state;
pthread_mutex_t g_mu = PTHREAD_MUTEX_INITIALIZER;
bool g_cfgLoaded = false;

bool tracing = false;
char trace[CP_TRACE_CAP];
size_t used = 0;
unsigned dropped = 0;
char previous[192] = "";

void recordPacket(uint16_t id, const uint8_t* p, size_t n) {
    if (!tracing || id < 0x5201 || id > 0x5204) return;
    if (n > (sizeof(trace)-64)/2 || used + 2*n + 64 > sizeof(trace)) {
        ++dropped;
        return;
    }
    static const char digits[] = "0123456789abcdef";
    used += snprintf(trace+used, 16, "RG %04x ", (unsigned)id);
    for (size_t i=0; i<n; ++i) {
        trace[used++] = digits[p[i] >> 4];
        trace[used++] = digits[p[i] & 15];
    }
    trace[used++] = '\n';
}

struct Lock {
    Lock()  { pthread_mutex_lock(&g_mu); }
    ~Lock() { pthread_mutex_unlock(&g_mu); }
};

void ensureCfgLocked() {
    if (g_cfgLoaded) return;
    g_cfgLoaded = true;
    const char* e = getenv("NBT_LANES_WITHIN_M");
    if (e && e[0]) {
        long v = strtol(e, 0, 10);
        if (v == 0 || (v >= 100 && v <= 5000)) {
            g_state.setLanesWithinMeters((int64_t)v);
        }
    }
}

void copyStr(char* dst, size_t cap, const std::string& s) {
    size_t n = s.size() < cap - 1 ? s.size() : cap - 1;
    memcpy(dst, s.data(), n);
    dst[n] = 0;
}

void fillFromView(const cp::CpView& v, cp_maneuver_t* out) {
    out->valid            = 1;
    out->maneuver_index   = v.maneuver_index;
    out->direction        = v.kombi_dir;
    out->roundabout_exit  = v.roundabout_exit;
    out->has_exit_angle   = v.has_exit_angle ? 1 : 0;
    out->exit_angle       = v.exit_angle;
    out->arrival          = v.arrival ? 1 : 0;
    out->road_is_fallback = v.road_is_fallback ? 1 : 0;
    out->unit             = v.kombi_unit;
    out->has_distance     = v.has_dist ? 1 : 0;
    out->distance_m       = (long)v.dist_m;
    copyStr(out->dist_text, sizeof(out->dist_text), v.dist_text);
    copyStr(out->road, sizeof(out->road), v.road);
}

} // namespace

extern "C" size_t cp_trace_drain(int enabled, char* dst) {
    Lock lk;
    if (!enabled) {
        tracing = false;
        used = dropped = 0;
        previous[0] = 0;
        return 0;
    }
    tracing = true;
    if (dropped) used += snprintf(trace+used, 48, "DROP %u\n", dropped);
    memcpy(dst, trace, used);
    size_t n = used;
    used = dropped = 0;
    return n;
}

extern "C" void cp_trace_output(const cp_maneuver_t* raw, const cp_maneuver_t* shown) {
    Lock lk;
    if (!tracing) return;
    char line[192];
    int n = snprintf(line, sizeof(line),
        "OUT idx=%d dir=%d m=%ld display=%.15s unit=%d lanes=%d->%d\n",
        shown->maneuver_index, shown->direction, shown->has_distance ? shown->distance_m : -1L,
        shown->dist_text, shown->unit, raw->lane_count, shown->lane_count);
    if (n <= 0 || n >= (int)sizeof(line) || !strcmp(previous,line)) return;
    if (used+n+48 > sizeof(trace)) { ++dropped; return; }
    memcpy(previous,line,n+1);
    memcpy(trace+used,line,n);
    used += n;
}

extern "C" void cp_bridge_reset(void) {
    Lock lk;
    ensureCfgLocked();
    g_state.reset();
}

extern "C" int cp_bridge_on_message(uint16_t msgid, const uint8_t* params, size_t len) {
    Lock lk;
    ensureCfgLocked();
    recordPacket(msgid, params, len);
    return g_state.onMessage(msgid, params, len) ? 1 : 0;
}

extern "C" int cp_bridge_guidance_on(void) {
    Lock lk;
    return g_state.guidanceOn() ? 1 : 0;
}

extern "C" int cp_bridge_guidance_holding(void) {
    Lock lk;
    return g_state.guidanceHolding() ? 1 : 0;
}

extern "C" int cp_bridge_route_state(void) {
    Lock lk;
    return g_state.diag().route_state;
}

extern "C" void cp_bridge_current(cp_maneuver_t* out) {
    Lock lk;
    ensureCfgLocked();
    memset(out, 0, sizeof(*out));
    out->maneuver_index = -1;
    cp::CpView v;
    if (!g_state.currentView(v)) return;

    fillFromView(v, out);

    cp::kombi::Lanes lanes;
    if (g_state.kombiLanes(lanes) && !lanes.empty() && lanes.size() <= 8) {
        out->lane_count = (int)lanes.size();
        for (size_t i = 0; i < lanes.size(); ++i) {
            out->lane_kind[i] = lanes[i].kind;
            out->lane_arrow[i] = lanes[i].arrow;
            out->lane_extra[i] = lanes[i].extra;
        }
    }
}

extern "C" void cp_bridge_fallback_current(cp_maneuver_t* out) {
    Lock lk;
    ensureCfgLocked();
    memset(out, 0, sizeof(*out));
    out->maneuver_index = -1;
    cp::CpView v;
    if (!g_state.fallbackCurrentView(v)) return;
    fillFromView(v, out);
}

extern "C" const char* cp_bridge_describe(void) {
    // describe() returns a std::string; keep a static buffer for the C ABI.
    static char buf[256];
    Lock lk;
    copyStr(buf, sizeof(buf), g_state.describe());
    return buf;
}

extern "C" void cp_bridge_source(char* name_out, int cap, int* supports_known, int* supports) {
    Lock lk;
    const cp::RgiDiag& d = g_state.diag();
    if (name_out && cap > 0) copyStr(name_out, (size_t)cap, d.source_name);
    if (supports_known) *supports_known = d.source_supports_known ? 1 : 0;
    if (supports)       *supports       = d.source_supports ? 1 : 0;
}
