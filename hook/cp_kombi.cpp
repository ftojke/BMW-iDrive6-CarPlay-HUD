// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI: the KOMBI output sink used by the hook worker.
//
// This is the integration point for the reused, car-verified NBT-AAD KOMBI stack
// (github.com/Sq00ky/Supra-iDrive6-Android-Auto, milestone-7/src: kombi_client, kombi_graph,
// kombi_graph_template). Those files are vendored at build time (phase P3b) and drive the SOME/IP
// route-guidance service 0xB006 on 160.48.199.96:30502 to draw the arrow on the HUD and cluster.
//
// Build-time switch CP_KOMBI_REAL:
//   - undefined (default here): a self-contained stub that only logs the maneuver, so the hook .so builds
//     and runs end to end without the vendored files. Used for the QNX/QEMU smoke build.
//   - defined: calls the vendored nbt::kombinav::Graph + KombiClient. The adapter below maps our
//     cp_maneuver_t (already in KOMBI vocabulary) onto Graph::start/maneuver/distance + client.send.
#include "cp_bridge.h"
#include "../src/kombi_defs.hpp"
#include "../src/hg_ipc.h"
#include "../src/bmw_route_watch.hpp"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <unistd.h>
#endif

extern "C" void cp_main_log(const char* s);
static void cp_kombi_log(const char* s) { cp_main_log(s); }

#ifdef CP_KOMBI_REAL
// ---- real integration (vendored NBT-AAD KOMBI stack) ------------------------------------------------
#include "kombi/kombi_client.hpp"
#include "kombi/kombi_graph.hpp"

using namespace nbt::kombinav;

namespace {
Graph*       g_graph  = 0;
KombiClient* g_client = 0;
std::string  g_host;
uint16_t     g_port = 30502;
bool         g_shown = false;
bool         g_inplaceOk = true;
std::string  g_lastRoad;
std::string  g_lastDist;
int          g_lastDir = -1;
int          g_lastUnit = -1;
KombiLanes   g_lastLanes;
int64_t      g_lastPosFeedMs = 0;
uint32_t     g_hgSeq = 0;
bool         g_delegatedToHg = false;

// Same-maneuver stabilization (prevents HUD/cluster redraws on current_road updates or 1-tick arrow/lane blips)
bool         g_stabActive = false;
int          g_stabManIdx = -1;
int          g_stabDir    = -1;
int          g_stabExit   = 0;
int          g_stabHasAng = 0;
int          g_stabAng    = 0;
std::string  g_stabRoad;
cp::kombi::Lanes g_stabLanes;
int64_t      g_lastManChangeMs  = 0;
int64_t      g_lastLaneChangeMs = 0;
bool         g_candManValid  = false;
int          g_candDir       = -1;
std::string  g_candRoad;
int          g_candManTicks  = 0;
bool         g_candLaneValid = false;
cp::kombi::Lanes g_candLanes;
int          g_candLaneTicks = 0;
bool         g_lanesGone     = false;
int64_t      g_lanesGoneMs   = 0;

// Dedup for /dev/shmem/cphud_hg.state writes (writes immediately on any change, else 1 Hz heartbeat)
bool          g_hasLastHg = false;
uint16_t      g_lastHgMode = CP_HG_ACTIVE_NONE;
cp_maneuver_t g_lastHgMan;
int64_t       g_lastHgWriteMs = 0;

#ifndef _WIN32
cp::BmwSlogReader g_bmwSlog;
#endif

int64_t kombiMonoMs() {
#ifdef _WIN32
    return 0;
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
#endif
}

// cp_maneuver_t -> the KombiLanes the graph builder expects.
KombiLanes toLanes(const cp_maneuver_t* m) {
    KombiLanes l;
    for (int i = 0; i < m->lane_count && i < 8; ++i)
        l.push_back(KombiLane(m->lane_kind[i], m->lane_arrow[i]));
    return l;
}

void resetStabilizer() {
    g_stabActive       = false;
    g_stabManIdx       = -1;
    g_stabDir          = -1;
    g_stabExit         = 0;
    g_stabHasAng       = 0;
    g_stabAng          = 0;
    g_stabRoad.clear();
    g_stabLanes.clear();
    g_lastManChangeMs  = 0;
    g_lastLaneChangeMs = 0;
    g_candManValid     = false;
    g_candManTicks     = 0;
    g_candRoad.clear();
    g_candLaneValid    = false;
    g_candLanes.clear();
    g_candLaneTicks    = 0;
    g_lanesGone        = false;
    g_lanesGoneMs      = 0;
}

void stabilizeManeuver(const cp_maneuver_t& in, cp_maneuver_t& out, int64_t now_ms) {
    out = in;
    cp::kombi::Lanes inLanes;
    for (int i = 0; i < in.lane_count && i < 8; ++i)
        inLanes.push_back(cp::kombi::Lane(in.lane_kind[i], in.lane_arrow[i], in.lane_extra[i]));

    if (!g_stabActive || in.maneuver_index < 0 || in.maneuver_index != g_stabManIdx) {
        g_stabActive       = (in.maneuver_index >= 0);
        g_stabManIdx       = in.maneuver_index;
        g_stabDir          = in.direction;
        g_stabExit         = in.roundabout_exit;
        g_stabHasAng       = in.has_exit_angle;
        g_stabAng          = in.exit_angle;
        g_stabRoad         = std::string(in.road);
        g_stabLanes        = inLanes;
        g_lastManChangeMs  = now_ms;
        g_lastLaneChangeMs = now_ms;
        g_candManValid     = false;
        g_candLaneValid    = false;
        g_lanesGone        = false;
        return;
    }

    // Same maneuver index: do not redraw the maneuver block solely because 0x5201 current_road changed,
    // or because after_road changed spelling within 4 s of the maneuver start.
    std::string wantRoad = (in.road_is_fallback && !g_stabRoad.empty())
                               ? g_stabRoad
                               : std::string(in.road);
    if (in.direction == g_stabDir && wantRoad != g_stabRoad && (now_ms - g_lastManChangeMs) < 4000) {
        wantRoad = g_stabRoad;
    }

    if (in.direction != g_stabDir || wantRoad != g_stabRoad) {
        if (g_candManValid && g_candDir == in.direction && g_candRoad == wantRoad) {
            if (++g_candManTicks >= 2) {
                g_stabDir         = in.direction;
                g_stabExit        = in.roundabout_exit;
                g_stabHasAng      = in.has_exit_angle;
                g_stabAng         = in.exit_angle;
                g_stabRoad        = wantRoad;
                g_lastManChangeMs = now_ms;
                g_candManValid    = false;
            }
        } else {
            g_candManValid = true;
            g_candDir      = in.direction;
            g_candRoad     = wantRoad;
            g_candManTicks = 1;
        }
    } else {
        g_candManValid = false;
    }

    // Lane row anti-flap on the same maneuver:
    //   - First appearance (empty -> non-empty): show immediately (e.g. entering <= 800 m gate).
    //   - Brief dropout (non-empty -> empty): hold for 2.5 s before removing.
    //   - Layout change (non-empty -> different non-empty): require 2 steady ticks and >= 2.5 s spacing.
    if (inLanes.empty()) {
        g_candLaneValid = false;
        if (!g_stabLanes.empty()) {
            if (!g_lanesGone) {
                g_lanesGone   = true;
                g_lanesGoneMs = now_ms;
            } else if ((now_ms - g_lanesGoneMs) >= 2500) {
                g_stabLanes.clear();
                g_lastLaneChangeMs = now_ms;
            }
        }
    } else {
        g_lanesGone = false;
        if (g_stabLanes.empty()) {
            g_stabLanes        = inLanes;
            g_lastLaneChangeMs = now_ms;
            g_candLaneValid    = false;
        } else if (inLanes == g_stabLanes) {
            g_candLaneValid = false;
        } else {
            if (g_candLaneValid && g_candLanes == inLanes) {
                ++g_candLaneTicks;
                if (g_candLaneTicks >= 2 && (now_ms - g_lastLaneChangeMs) >= 2500) {
                    g_stabLanes        = inLanes;
                    g_lastLaneChangeMs = now_ms;
                    g_candLaneValid    = false;
                }
            } else {
                g_candLaneValid = true;
                g_candLanes     = inLanes;
                g_candLaneTicks = 1;
            }
        }
    }

    out.direction       = g_stabDir;
    out.roundabout_exit = g_stabExit;
    out.has_exit_angle  = g_stabHasAng;
    out.exit_angle      = g_stabAng;
    memset(out.road, 0, sizeof(out.road));
    strncpy(out.road, g_stabRoad.c_str(), sizeof(out.road) - 1);
    out.lane_count = (int)(g_stabLanes.size() <= 8 ? g_stabLanes.size() : 8);
    memset(out.lane_kind,  0, sizeof(out.lane_kind));
    memset(out.lane_arrow, 0, sizeof(out.lane_arrow));
    memset(out.lane_extra, 0, sizeof(out.lane_extra));
    for (int i = 0; i < out.lane_count; ++i) {
        out.lane_kind[i]  = g_stabLanes[(size_t)i].kind;
        out.lane_arrow[i] = g_stabLanes[(size_t)i].arrow;
        out.lane_extra[i] = g_stabLanes[(size_t)i].extra;
    }
}

bool samePublishedMan(const cp_maneuver_t& a, const cp_maneuver_t& b) {
    if (a.direction != b.direction || a.roundabout_exit != b.roundabout_exit ||
        a.has_exit_angle != b.has_exit_angle || a.exit_angle != b.exit_angle ||
        a.arrival != b.arrival || a.unit != b.unit ||
        a.has_distance != b.has_distance || a.distance_m != b.distance_m ||
        a.lane_count != b.lane_count) {
        return false;
    }
    for (int i = 0; i < a.lane_count && i < 8; ++i) {
        if (a.lane_kind[i] != b.lane_kind[i] || a.lane_arrow[i] != b.lane_arrow[i] ||
            a.lane_extra[i] != b.lane_extra[i]) return false;
    }
    return strcmp(a.dist_text, b.dist_text) == 0 && strcmp(a.road, b.road) == 0;
}

void publishHgState(const cp_maneuver_t* m, uint16_t active_mode, int64_t now_ms) {
    if (g_hasLastHg && g_lastHgMode == active_mode) {
        if (active_mode != CP_HG_ACTIVE_GUIDING) return;
        if (m && samePublishedMan(*m, g_lastHgMan) && (now_ms - g_lastHgWriteMs) < 1000) return;
    }
    cp_hg_state_t st;
    memset(&st, 0, sizeof(st));
    uint32_t seq = ++g_hgSeq;
    if (seq == 0) seq = ++g_hgSeq;
    st.magic     = CP_HG_STATE_MAGIC;
    st.version   = CP_HG_STATE_VERSION;
    st.active    = active_mode;
    st.seq_begin = seq;
    st.ts_ms     = now_ms;
#ifndef _WIN32
    st.owner_pid = (int32_t)getpid();
#endif
    if (active_mode == CP_HG_ACTIVE_GUIDING && m && m->valid) {
        st.direction       = m->direction;
        st.roundabout_exit = m->roundabout_exit;
        st.has_exit_angle  = m->has_exit_angle;
        st.exit_angle      = m->exit_angle;
        st.arrival         = m->arrival;
        st.unit            = m->unit;
        st.has_distance    = m->has_distance;
        st.distance_m      = (int32_t)m->distance_m;
        st.lane_count      = (m->lane_count > 8) ? 8 : (m->lane_count < 0 ? 0 : m->lane_count);
        for (int i = 0; i < st.lane_count; ++i) {
            st.lane_kind[i]  = m->lane_kind[i];
            st.lane_arrow[i] = m->lane_arrow[i];
            st.lane_extra[i] = m->lane_extra[i];
        }
        strncpy(st.dist_text, m->dist_text, sizeof(st.dist_text) - 1);
        strncpy(st.road, m->road, sizeof(st.road) - 1);
        g_lastHgMan = *m;
    } else {
        memset(&g_lastHgMan, 0, sizeof(g_lastHgMan));
    }
    st.seq_end = st.extra_seq = seq;
#ifndef _WIN32
    int fd = open(CP_HG_STATE_PATH, O_WRONLY | O_CREAT, 0666);
    if (fd >= 0) {
        ssize_t wr = pwrite(fd, &st, sizeof(st), 0);
        (void)wr;
        close(fd);
    }
#endif
    g_hasLastHg     = true;
    g_lastHgMode    = active_mode;
    g_lastHgWriteMs = now_ms;
}

bool isHgSidecarReady() {
#ifdef _WIN32
    return false;
#else
    const char* e = getenv("NBT_CARPLAY_HG");
    if (e && e[0] == '0') return false;
    FILE* f = fopen(CP_HG_READY_PATH, "rb");
    if (!f) return false;
    char buf[64];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    int en = 0;
    long pid = 0;
    if (sscanf(buf, "%d %ld", &en, &pid) != 2 || en != 1 || pid <= 1) return false;
    return (kill((pid_t)pid, 0) == 0 || errno == EPERM);
#endif
}

void resetDirectKombiTracking() {
    g_shown         = false;
    g_inplaceOk     = true;
    g_lastDir       = -1;
    g_lastUnit      = -1;
    g_lastPosFeedMs = 0;
    g_lastRoad.clear();
    g_lastDist.clear();
    g_lastLanes.clear();
}

void feedLanePositionIfDue(const cp_maneuver_t& m, int64_t now_ms, bool force) {
    if (!g_client || !g_graph || g_lastLanes.empty()) return;
    if (!force && (now_ms - g_lastPosFeedMs) < 250) return;
    double pos = 0.0;
    if (!g_graph->feedPosition(m.has_distance != 0 && m.distance_m >= 0, (double)m.distance_m, pos)) return;
    std::vector<Frame> pf;
    if (!g_graph->position(pos, pf) || pf.empty()) return;
    std::string detail;
    if (g_client->send(pf, &detail) == KombiClient::kOk) {
        g_lastPosFeedMs = now_ms;
    }
}
} // namespace

extern "C" int cp_kombi_open(void) {
    if (g_client) return 1;
    const char* host = getenv("NBT_KOMBI_HOST");
    g_host = host ? host : "160.48.199.96";
    g_graph  = new Graph(0xC8, 255);
    g_client = new KombiClient(g_host, g_port);
#ifndef _WIN32
    g_bmwSlog.init(cp_kombi_log, 2000);
#endif
    cp_kombi_log("kombi: client created");
    return 1;
}

extern "C" int cp_kombi_poll_bmw_nav(int new_carplay_route_started) {
#ifdef _WIN32
    (void)new_carplay_route_started;
    return 0;
#else
    int64_t now_ms = kombiMonoMs();
    g_bmwSlog.poll(now_ms);
    if (g_bmwSlog.active() && new_carplay_route_started) {
        g_bmwSlog.release();
        cp_kombi_log("kombi: BMW-route yield released (new CarPlay route started)");
        return 0;
    }
    return g_bmwSlog.active() ? 1 : 0;
#endif
}

extern "C" void cp_kombi_send(const cp_maneuver_t* raw_m) {
    if (!g_client || !g_graph || !raw_m || !raw_m->valid) return;
    int64_t now_ms = kombiMonoMs();
    cp_maneuver_t eff;
    stabilizeManeuver(*raw_m, eff, now_ms);
    // Keep the cached name for the approach, suppress only distant turn labels.
    if (eff.has_distance && !eff.arrival && !eff.road_is_fallback &&
        eff.distance_m > (eff.unit == cp::kombi::U_MI ? 1609 : 1500))
        eff.road[0] = 0;
    cp_trace_output(raw_m, &eff);
    const cp_maneuver_t* m = &eff;

    publishHgState(m, CP_HG_ACTIVE_GUIDING, now_ms);
    if (isHgSidecarReady()) {
        if (!g_delegatedToHg) {
            cp_kombi_log("kombi: delegating output to cphud-hg sidecar");
            g_delegatedToHg = true;
        }
        if (g_shown) {
            g_client->close();
            resetDirectKombiTracking();
        }
        return;
    }
    if (g_delegatedToHg) {
        cp_kombi_log("kombi: cphud-hg inactive, resuming direct GS 2 output");
        g_delegatedToHg = false;
    }
    // Match NBT-AAD nav_core.cpp + j29_display.cpp:
    //   1. An unnamed road is " " (never "", which leaves "Main Street" from the Supra template).
    //   2. A missing distance keeps the last shown distance, else "-" (never "", which leaves "600 ft").
    //   3. If the KOMBI rejects an in-place maneuver() update, fall back to a full start() graph.
    std::string rawRoad = cp::kombi::formatRoundaboutRoad(
        (m->road[0] != '\0') ? std::string(m->road) : std::string(),
        m->roundabout_exit);
    std::string road = !rawRoad.empty() ? utf8Prefix(rawRoad, 40) : std::string(" ");
    std::string dist = (m->dist_text[0] != '\0') ? utf8Prefix(std::string(m->dist_text), 8) : std::string();
    int unit = m->unit;
    if (dist.empty()) {
        if (g_shown && !g_lastDist.empty() && g_lastDist != "-") {
            dist = g_lastDist;
            unit = g_lastUnit;
        } else {
            dist = "-";
            if (unit != cp::kombi::U_KM && unit != cp::kombi::U_MI &&
                unit != cp::kombi::U_M  && unit != cp::kombi::U_YD && unit != cp::kombi::U_FT) {
                unit = cp::kombi::U_M;
            }
        }
    }

    std::vector<Frame> frames;
    KombiLanes lanes = toLanes(m);
    const KombiLanes* lp = lanes.empty() ? 0 : &lanes;
    bool sameManeuver = (m->direction == g_lastDir && g_lastRoad == road && lanes == g_lastLanes);
    std::string detail;

    if (g_shown && sameManeuver) {
        if (dist != g_lastDist || unit != g_lastUnit) {
            if (!g_graph->distance(dist, unit, frames)) return;
            if (g_client->send(frames, &detail) == KombiClient::kOk) {
                g_lastDist = dist;
                g_lastUnit = unit;
            }
        }
        feedLanePositionIfDue(*m, now_ms, false);
        return;
    }

    const int glyph = cp::kombi::nativeManeuverGlyph(m->direction);
    if (g_shown && g_inplaceOk && g_graph->maneuver(glyph, road, dist, unit, frames, lp)) {
        KombiClient::Result r = g_client->send(frames, &detail);
        if (r == KombiClient::kOk) {
            g_lastDir   = m->direction;
            g_lastRoad  = road;
            g_lastDist  = dist;
            g_lastUnit  = unit;
            g_lastLanes = lanes;
            feedLanePositionIfDue(*m, now_ms, true);
            return;
        }
        if (r == KombiClient::kRejected) {
            cp_kombi_log("kombi: in-place maneuver update rejected, falling back to full graph");
            g_inplaceOk = false;
        } else {
            return;
        }
    }

    if (!g_graph->start(glyph, road, dist, unit, frames, lp)) return;
    if (g_client->send(frames, &detail) == KombiClient::kOk) {
        g_shown     = true;
        g_lastDir   = m->direction;
        g_lastRoad  = road;
        g_lastDist  = dist;
        g_lastUnit  = unit;
        g_lastLanes = lanes;
        feedLanePositionIfDue(*m, now_ms, true);
    }
}

extern "C" void cp_kombi_yield(void) {
    int64_t now_ms = kombiMonoMs();
    resetStabilizer();
    publishHgState(0, CP_HG_ACTIVE_YIELD, now_ms);
    g_delegatedToHg = false;
    if (g_client) {
        // Close TCP socket WITHOUT sending 0xB006 cancel: BMW's factory navigation owns handle 0xC8 now.
        g_client->close();
    }
    resetDirectKombiTracking();
}

extern "C" void cp_kombi_clear(void) {
    int64_t now_ms = kombiMonoMs();
    resetStabilizer();
    publishHgState(0, CP_HG_ACTIVE_NONE, now_ms);
    g_delegatedToHg = false;
    if (!g_client || !g_graph || !g_shown) return;
    g_client->cancel(*g_graph);
    resetDirectKombiTracking();
    cp_kombi_log("kombi: cleared");
}

extern "C" void cp_kombi_close(void) {
    int64_t now_ms = kombiMonoMs();
    resetStabilizer();
    if (g_lastHgMode != CP_HG_ACTIVE_YIELD) {
        publishHgState(0, CP_HG_ACTIVE_NONE, now_ms);
    }
#ifndef _WIN32
    g_bmwSlog.stop();
#endif
    delete g_client; g_client = 0;
    delete g_graph;  g_graph = 0;
}

#else
// ---- stub: log only (the hook .so still builds and runs end to end) ---------------------------------
extern "C" int cp_kombi_open(void) {
    cp_kombi_log("kombi(stub): open");
    return 1;
}
extern "C" int cp_kombi_poll_bmw_nav(int new_carplay_route_started) {
    (void)new_carplay_route_started;
    return 0;
}
extern "C" void cp_kombi_send(const cp_maneuver_t* m) {
    char buf[256];
    if (!m->valid) return;
    std::string road = cp::kombi::formatRoundaboutRoad(
        (m->road[0] != '\0') ? std::string(m->road) : std::string(),
        m->roundabout_exit);
    snprintf(buf, sizeof(buf), "kombi(stub): dir=%d exit=%d arrival=%d %s %s road='%s' lanes=%d",
             m->direction, m->roundabout_exit, m->arrival, m->dist_text,
             m->unit == 0 ? "km" : m->unit == 1 ? "mi" : m->unit == 3 ? "m" : m->unit == 4 ? "yd" : "ft",
             road.c_str(), m->lane_count);
    cp_kombi_log(buf);
}
extern "C" void cp_kombi_yield(void) { cp_kombi_log("kombi(stub): yield"); }
extern "C" void cp_kombi_clear(void) { cp_kombi_log("kombi(stub): clear"); }
extern "C" void cp_kombi_close(void) { cp_kombi_log("kombi(stub): close"); }
#endif
