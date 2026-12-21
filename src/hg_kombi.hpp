// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI (NBT Evo ID6, G30 6WB + HUD):
// Pure, header-only High-Guidance (GS 3) SOME/IP frame builder (0xB006) + DisplaySink (0xB009) codec.
//
// Why this exists:
//   On G30 IC High (6WB + 800x480 HUD), the compact Low-Guidance view (GS 2) has no countdown bar widget.
//   BMW's HmiAggrNaviState only enters High Guidance (GS 3 / GS 31 / GS 32) when:
//     1. Resource 0x02000000 (type 2, variant 3, 800x480, depth 0, packaging 1) is registered via
//        methods 0x0002 (ric_checkResource) + 0x0003 (ric_setResource) + 0x0004 (ric_initialize),
//     2. Maneuver 0's GuidingData model 0x07 (method 0x000B, 71 bytes) carries 0x02000000 at bytes 35..38
//        instead of 0xFFFFFFFF ("no HG is available; fall back to GS 2"),
//     3. Car route position (0x11 bytes 22..29) minus maneuver-0 position (3952.0 m) drops at or below
//        maneuver 0's GS 3 threshold in model 0x22 (bytes 38..45, e.g. 220.0 m), and
//     4. DisplaySink (service 0xB009, port 30503) handshake completes for the selected destination
//        (277x160 selection 0 = HUD, or 620x313 selection 1 = 6WB cluster).
//
// Does not modify hook/kombi/* (vendored unchanged from NBT-AAD); wraps nbt::kombinav::Graph cleanly.
// Pure C++98, no I/O, fully host-testable.
#ifndef CP_HG_KOMBI_HPP
#define CP_HG_KOMBI_HPP

#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <string>
#include <vector>

#include "../hook/kombi/kombi_graph.hpp"

namespace cp {
namespace hg {

const uint32_t kPipResourceId       = 0x02000000u;
const uint32_t kNoResourceId        = 0xFFFFFFFFu;
const uint16_t kBackingWidth        = 800;
const uint16_t kBackingHeight       = 480;
const uint8_t  kPipColorDepth       = 0;
const uint8_t  kPipPackaging        = 1;

const uint16_t kHudSinkWidth        = 277;
const uint16_t kHudSinkHeight       = 160;
const uint8_t  kHudSinkSelection    = 0;

const uint16_t kClusterSinkWidth    = 620;
const uint16_t kClusterSinkHeight   = 313;
const uint8_t  kClusterSinkSelection= 1;

const uint16_t kSupraSinkWidth      = 460;
const uint16_t kSupraSinkHeight     = 237;

const double   kTemplateM0PosM      = 3952.0;
const long     kDefaultHgThresholdM = 220;
const long     kMaxGs2DistanceM     = 1500; // stays strictly below 0x22 thr[1]=3000m so GS 2 arrow stays up

// KOMBI re-evaluates lanes on a position update. After a graph or PiP change,
// send one more position on the next daemon tick, once the display has committed.
// Only a successful send consumes the refresh. Refresh native lanes after 250 ms of silence.
struct LaneRefresh {
    bool pending;
    LaneRefresh() : pending(false) {}
    void graphSent(bool has_lanes) { pending = has_lanes; }
    void positionSent() { pending = false; }
    bool due(bool has_lanes, int64_t elapsed_ms) const {
        return has_lanes && (pending || elapsed_ms >= 250);
    }
};

enum SinkKind {
    SINK_UNKNOWN = 0,
    SINK_HUD     = 1,  // 277x160, selection 0 (HUD windshield plane 0)
    SINK_CLUSTER = 2,  // 620x313, selection 1 (6WB cluster right dial plane 1)
    SINK_SUPRA   = 3   // 460x237, selection 1 (J29 IC Mid cluster plane 1)
};

struct SinkInfo {
    SinkKind kind;
    uint16_t width;
    uint16_t height;
    uint8_t  selection;
    SinkInfo() : kind(SINK_UNKNOWN), width(0), height(0), selection(0) {}
};

inline void putBE16(uint8_t* p, uint16_t v) {
    p[0] = (uint8_t)(v >> 8);
    p[1] = (uint8_t)v;
}

inline void putBE32(uint8_t* p, uint32_t v) {
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

inline uint16_t getBE16(const uint8_t* p) {
    return (uint16_t)(((uint16_t)p[0] << 8) | p[1]);
}

inline uint32_t getBE32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

// Clamps distance to [0, kMaxGs2DistanceM] and maps onto template maneuver-0 coordinate (3952.0 + d).
// Missing/negative distance defaults to (hg_threshold_m + 380) so KOMBI stays cleanly in GS 2.
inline double computeRoutePositionM(bool has_dist, long dist_m, long hg_threshold_m) {
    if (!has_dist || dist_m < 0) {
        return kTemplateM0PosM + (double)(hg_threshold_m + 380);
    }
    long d = dist_m;
    if (d > kMaxGs2DistanceM) d = kMaxGs2DistanceM;
    return kTemplateM0PosM + (double)d;
}

// 0xB006 PiP resource registration sequence:
//   1. method 0x0002 (ric_checkResource, 9 B)
//   2. method 0x0003 (ric_setResource,  28 B)
//   3. method 0x0004 (ric_initialize,    4 B)
inline void buildPipSetupFrames(uint32_t handle, std::vector<nbt::kombinav::Frame>& out,
                                uint16_t width = kBackingWidth, uint16_t height = kBackingHeight) {
    out.clear();
    uint8_t desc[28];
    memset(desc, 0, sizeof(desc));
    putBE32(desc + 0,  handle);
    putBE32(desc + 4,  kPipResourceId);
    desc[8] = 2;
    putBE32(desc + 9,  11);
    putBE32(desc + 13, 3);
    putBE32(desc + 17, kPipResourceId);
    desc[21] = 2;
    putBE16(desc + 22, width);
    putBE16(desc + 24, height);
    desc[26] = kPipColorDepth;
    desc[27] = kPipPackaging;

    nbt::kombinav::Frame chk;
    chk.method = 0x0002;
    chk.body.assign(desc, desc + 9);
    out.push_back(chk);

    nbt::kombinav::Frame setr;
    setr.method = 0x0003;
    setr.body.assign(desc, desc + 28);
    out.push_back(setr);

    nbt::kombinav::Frame init;
    init.method = 0x0004;
    init.body.assign(desc, desc + 4);
    out.push_back(init);
}

// Detaches PipResourceId (writes 0xFFFFFFFF back to maneuver 0's 0x07 model at offset 35 + commit 0x0004)
// before route cancellation so KOMBI never retains a dangling HG resource reference.
inline void buildPipDetachFrames(uint32_t handle, std::vector<nbt::kombinav::Frame>& out) {
    out.clear();
    for (size_t i = 0; i < nbt::kombinav::tmpl::phase_b_count; ++i) {
        const nbt::kombinav::tmpl::Frame& t = nbt::kombinav::tmpl::phase_b[i];
        if (t.method == 0x000B && t.len == 71 && t.body[8] == 7) {
            nbt::kombinav::Frame f;
            f.method = 0x000B;
            f.body.assign(t.body, t.body + t.len);
            nbt::kombinav::putU32(f.body, 0, handle);
            if (nbt::kombinav::modelIndex(f.body) == 0) {
                nbt::kombinav::putU32(f.body, 35, kNoResourceId);
                out.push_back(f);
                break;
            }
        }
    }
    if (!out.empty()) {
        nbt::kombinav::Frame cf;
        cf.method = 0x0004;
        cf.body.resize(4);
        nbt::kombinav::putU32(cf.body, 0, handle);
        out.push_back(cf);
    }
}

// Appends 0x11 (car route position) + 0x21 (GuidanceState d47 = pos_m * 10) frames.
inline void appendPositionAndState(const nbt::kombinav::Graph& g, double route_pos_m,
                                   std::vector<nbt::kombinav::Frame>& out) {
    std::vector<nbt::kombinav::Frame> pos_frames;
    if (g.position(route_pos_m, pos_frames) && !pos_frames.empty()) {
        out.insert(out.end(), pos_frames.begin(), pos_frames.end());
    }
    if (nbt::kombinav::tmpl::phase_b_count > 0) {
        const nbt::kombinav::tmpl::Frame& t =
            nbt::kombinav::tmpl::phase_b[nbt::kombinav::tmpl::phase_b_count - 1];
        if (t.method == 0x0009 && t.len >= 55 && t.body[8] == 33 && t.body[30] == 2) {
            nbt::kombinav::Frame sf;
            sf.method = t.method;
            sf.body.assign(t.body, t.body + t.len);
            nbt::kombinav::putU32(sf.body, 0, g.handle());
            nbt::kombinav::putF64(sf.body, 47, route_pos_m * 10.0);
            out.push_back(sf);
        }
    }
}

inline void appendCommit(uint32_t handle, std::vector<nbt::kombinav::Frame>& out) {
    nbt::kombinav::Frame cf;
    cf.method = 0x0004;
    cf.body.resize(4);
    nbt::kombinav::putU32(cf.body, 0, handle);
    out.push_back(cf);
}

// Patches a Graph::start() or Graph::maneuver() frame list for GS 2 <-> GS 3 operation:
//   - Attaches kPipResourceId (0x02000000) to maneuver 0's 0x07 GuidingData (when attach_pip=true)
//   - Sets maneuver 0's 0x22 thr[2] (GS 3 entry threshold) to hg_threshold_m (when attach_pip=true)
//   - Widens maneuver 0's 0x1B LaneGuidingData section span to cover [3952.0, 3952.0 + 1600.0] so
//     HmiAggrNaviLaneGuiding keeps the lane row lit across the full [0, 800..1500 m] GS 2/GS 3 range
//   - Updates all non-zero 0x11 route positions and 0x21 d47 GuidanceState positions to route_pos_m
inline void patchGraphForHg(const nbt::kombinav::Graph& g,
                            std::vector<nbt::kombinav::Frame>& frames,
                            bool attach_pip,
                            double hg_threshold_m,
                            double route_pos_m,
                            bool append_pos_tail) {
    for (size_t i = 0; i < frames.size(); ++i) {
        nbt::kombinav::Frame& f = frames[i];
        if (f.method == 0x000B && f.body.size() == 71 && f.body[8] == 7 &&
            nbt::kombinav::modelIndex(f.body) == 0) {
            nbt::kombinav::putU32(f.body, 35, attach_pip ? kPipResourceId : kNoResourceId);
        } else if (f.method == 0x000A && f.body.size() == 59 && f.body[8] == 34 &&
                   nbt::kombinav::modelIndex(f.body) == 0) {
            nbt::kombinav::putF64(f.body, 38, attach_pip ? hg_threshold_m : 180.0);
        } else if (f.method == 0x0010 && f.body.size() >= 42 && f.body[8] == 0x1B) {
            size_t tail = f.body.size() - 25;
            double d2_hg = (double)kMaxGs2DistanceM + 100.0;
            double d0_hg = kTemplateM0PosM + d2_hg;
            nbt::kombinav::putF64(f.body, tail + 0,  d0_hg);
            nbt::kombinav::putF64(f.body, tail + 8,  d0_hg);
            nbt::kombinav::putF64(f.body, tail + 16, d2_hg);
        } else if (f.method == 0x0009 && f.body.size() >= 30 && f.body[8] == 17) {
            if (nbt::kombinav::getF64(&f.body[22]) > 0.0) {
                nbt::kombinav::putF64(f.body, 22, route_pos_m);
            }
        } else if (f.method == 0x0009 && f.body.size() >= 55 && f.body[8] == 33 && f.body[30] == 2) {
            if (nbt::kombinav::getF64(&f.body[47]) > 0.0) {
                nbt::kombinav::putF64(f.body, 47, route_pos_m * 10.0);
            }
        }
    }
    if (append_pos_tail) {
        // Insert 0x11 route_pos_m BEFORE the 0x0004 commit inside maneuver() so KOMBI never commits
        // a new street name against the previous maneuver's (<220m GS 3) route position, and also
        // append position + state + commit at the tail.
        std::vector<nbt::kombinav::Frame> pre_pos;
        if (g.position(route_pos_m, pre_pos) && !pre_pos.empty()) {
            for (size_t i = frames.size(); i-- > 0;) {
                if (frames[i].method == 0x0004) {
                    frames.insert(frames.begin() + (ptrdiff_t)i, pre_pos.begin(), pre_pos.end());
                    break;
                }
            }
        }
        appendPositionAndState(g, route_pos_m, frames);
        appendCommit(g.handle(), frames);
    }
}

// Surgical GS 2 <-> GS 3 toggle on the same maneuver without touching TextResource or ManeuverList:
//   0x07 (kPipResourceId or kNoResourceId) -> 0x22 (thr[2]) -> 0x11 (pos_m) -> 0x21 -> 0x1D (dist) -> 0x0004.
inline bool buildPipToggleUpdateFrames(const nbt::kombinav::Graph& g,
                                       bool attach_pip,
                                       double hg_threshold_m,
                                       const std::string& dist,
                                       int unit,
                                       double route_pos_m,
                                       std::vector<nbt::kombinav::Frame>& out) {
    out.clear();
    bool got_07 = false, got_22 = false;
    for (size_t i = 0; i < nbt::kombinav::tmpl::phase_b_count; ++i) {
        const nbt::kombinav::tmpl::Frame& t = nbt::kombinav::tmpl::phase_b[i];
        if (!got_07 && t.method == 0x000B && t.len == 71 && t.body[8] == 7) {
            nbt::kombinav::Frame f;
            f.method = 0x000B;
            f.body.assign(t.body, t.body + t.len);
            nbt::kombinav::putU32(f.body, 0, g.handle());
            if (nbt::kombinav::modelIndex(f.body) == 0) {
                nbt::kombinav::putU32(f.body, 35, attach_pip ? kPipResourceId : kNoResourceId);
                out.push_back(f);
                got_07 = true;
            }
        } else if (!got_22 && t.method == 0x000A && t.len == 59 && t.body[8] == 34) {
            nbt::kombinav::Frame f;
            f.method = 0x000A;
            f.body.assign(t.body, t.body + t.len);
            nbt::kombinav::putU32(f.body, 0, g.handle());
            if (nbt::kombinav::modelIndex(f.body) == 0) {
                nbt::kombinav::putF64(f.body, 38, attach_pip ? hg_threshold_m : 180.0);
                out.push_back(f);
                got_22 = true;
            }
        }
        if (got_07 && got_22) break;
    }
    if (!got_07) return false;
    std::vector<nbt::kombinav::Frame> df;
    if (!g.distance(dist, unit, df) || df.empty()) return false;
    appendPositionAndState(g, route_pos_m, out);
    out.insert(out.end(), df.begin(), df.end());
    appendCommit(g.handle(), out);
    return true;
}

// Builds a complete G30 distance + route-position update sequence:
//   0x11 (pos_m) -> 0x21 (d47=pos_m*10) -> 0x1D (dist_text, unit) -> 0x0004 (commit).
inline bool buildDistanceUpdateFrames(const nbt::kombinav::Graph& g,
                                      const std::string& dist,
                                      int unit,
                                      double route_pos_m,
                                      std::vector<nbt::kombinav::Frame>& out) {
    out.clear();
    std::vector<nbt::kombinav::Frame> df;
    if (!g.distance(dist, unit, df) || df.empty()) return false;
    appendPositionAndState(g, route_pos_m, out);
    out.insert(out.end(), df.begin(), df.end());
    appendCommit(g.handle(), out);
    return true;
}

// ---- DisplaySink (SOME/IP service 0xB009 + SOME/IP-SD 0xFFFF:0x8100) -------------------------------

// Encodes the 56-byte SOME/IP-SD SubscribeEventgroup (ttl > 0) or StopSubscribeEventgroup (ttl == 0)
// UDP datagram for DisplaySink (service 0xB009, instance 1, eventgroup 1) advertising producer_ip_be:tcp_port.
inline void encodeDisplaySinkSdSubscribe(uint8_t (&pkt)[56],
                                         uint16_t& sd_session,
                                         bool& sd_reboot,
                                         const uint8_t producer_ip[4],
                                         uint16_t local_tcp_port,
                                         uint8_t ttl_seconds) {
    memset(pkt, 0, sizeof(pkt));
    putBE16(pkt + 0,  0xFFFF);
    putBE16(pkt + 2,  0x8100);
    putBE32(pkt + 4,  48);
    putBE16(pkt + 10, sd_session);
    pkt[12] = 1;
    pkt[13] = 1;
    pkt[14] = 2; // NOTIFICATION
    pkt[15] = 0;
    pkt[16] = sd_reboot ? 0xC0 : 0x40;
    putBE32(pkt + 20, 16); // entries length

    if (sd_session == 0xFFFF) {
        sd_session = 1;
        sd_reboot = false;
    } else {
        ++sd_session;
    }

    pkt[24] = 0x06; // SubscribeEventgroup
    pkt[27] = 0x10; // 1 option in run 1
    putBE16(pkt + 28, 0xB009);
    putBE16(pkt + 30, 1);
    pkt[32] = 1;
    pkt[35] = ttl_seconds;
    putBE16(pkt + 38, 1); // eventgroup 1

    putBE32(pkt + 40, 12); // options length
    putBE16(pkt + 44, 9);  // IPv4 Endpoint Option length
    pkt[46] = 0x04;        // IPv4 Endpoint Option
    pkt[48] = producer_ip[0];
    pkt[49] = producer_ip[1];
    pkt[50] = producer_ip[2];
    pkt[51] = producer_ip[3];
    pkt[53] = 0x06;        // IPPROTO_TCP
    putBE16(pkt + 54, local_tcp_port);
}

// Parses a 29-byte DisplaySink.newDisplaySink (0xB009 / 0x8001) notification received on TCP :30503.
inline bool parseDisplaySinkNotification(const uint8_t* pkt, size_t len, SinkInfo& out) {
    out = SinkInfo();
    if (!pkt || len != 29) return false;
    if (getBE32(pkt) != 0xB0098001u || getBE32(pkt + 4) != 21u) return false;
    if (pkt[12] != 1 || pkt[13] != 1 || pkt[14] != 2 || pkt[15] != 0) return false;

    uint16_t w = getBE16(pkt + 24);
    uint16_t h = getBE16(pkt + 26);
    uint8_t sel = pkt[28];

    if (w == kHudSinkWidth && h == kHudSinkHeight && sel == kHudSinkSelection) {
        out.kind = SINK_HUD;
    } else if (w == kClusterSinkWidth && h == kClusterSinkHeight && sel == kClusterSinkSelection) {
        out.kind = SINK_CLUSTER;
    } else if (w == kSupraSinkWidth && h == kSupraSinkHeight && sel == kClusterSinkSelection) {
        out.kind = SINK_SUPRA;
    } else {
        return false;
    }
    out.width = w;
    out.height = h;
    out.selection = sel;
    return true;
}

// Encodes the 18-byte DisplaySink.SinkSwitchCompleted (0xB009 / 0x0001, REQUEST_NO_RETURN 0x01) message.
inline void encodeDisplaySinkCompletion(uint8_t (&pkt)[18], uint8_t selection) {
    memset(pkt, 0, sizeof(pkt));
    putBE32(pkt + 0, 0xB0090001u);
    putBE32(pkt + 4, 10u);
    putBE16(pkt + 8, 1u);
    pkt[12] = 1;
    pkt[13] = 1;
    pkt[14] = 1; // REQUEST_NO_RETURN
    pkt[15] = 0;
    pkt[16] = selection;
    pkt[17] = 0;
}

} // namespace hg
} // namespace cp

#endif
