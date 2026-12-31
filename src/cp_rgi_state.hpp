// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI (NBT Evo ID6). Route-guidance state machine + the app-agnostic gate.
//
// Accumulates the iAP2 Route Guidance messages (0x5201 update, 0x5202 maneuver, 0x5204 lanes) into a
// current view that the (reused, car-proven) NBT-AAD kombi_nav Core turns into cluster/HUD frames.
//
// The Waze-critical gate: route guidance is drawn only while sourceSupportsRouteGuidance (0x5201/0x14)
// is 1. iOS sets that flag from the nav app's mapTemplateShouldProvideNavigationMetadata. Apple Maps,
// Google Maps, AMap (with its setting) and Waze 5.4.0+ send 1; older Waze sends 0, so we draw nothing
// (fail-clean) instead of a stale or wrong arrow. The opt-in gate is independent of the app.
//
// Pure, no I/O, strict C++98. Timing (approach, grace, clear, in-place updates) is NOT here; it is the
// reused kombi_nav Core's job. This module only answers "is guidance on?" and "what is the current
// maneuver, in KOMBI terms?" plus diagnostics for the in-car readout.
#ifndef CP_RGI_STATE_HPP
#define CP_RGI_STATE_HPP

#include "iap2_rgi.hpp"
#include "cp_maneuver_map.hpp"
#include "kombi_defs.hpp"

#include <map>

namespace cp {

// One cached maneuver from 0x5202.
struct CachedManeuver {
    bool present;
    bool passed;         // true once the route moved past this index; cleared by a fresh 0x5202
    int type;            // iAP2 maneuver type
    int driving_side;    // 0 RHT, 1 LHT, -1 unknown
    int junction_type;   // 0 intersection, 1 roundabout, -1 unknown
    bool has_exit_angle;
    int exit_angle;
    bool has_dist_between;
    int64_t dist_between_m;
    std::vector<int> junction_angles;
    std::string after_road;
    std::string description;
    CachedManeuver() : present(false), passed(false), type(255), driving_side(-1), junction_type(-1),
                       has_exit_angle(false), exit_angle(0),
                       has_dist_between(false), dist_between_m(0) {}
};

// One lane inside a 0x5204 LaneGuidanceInformation set.
struct CachedLane {
    uint16_t pos;
    uint8_t  status;         // 0 not good, 1 good, 2 preferred
    bool     has_highlight;
    int      highlight_angle;// signed degrees, +/-1000 = none
    std::vector<int> angles; // signed degrees, up to 4
    CachedLane() : pos(0), status(0), has_highlight(false), highlight_angle(1000) {}
};

// One cached lane set keyed by LaneGuidanceIndex (0x5204 / 0x0001).
struct CachedLaneSet {
    bool present;
    std::vector<CachedLane> lanes;
    CachedLaneSet() : present(false) {}
};

// The KOMBI-ready view of the current maneuver (fed to the reused kombi_nav Core / kombi_graph).
struct CpView {
    bool valid;
    int maneuver_index;   // index of the displayed maneuver (>=0), else -1
    int kombi_dir;        // KOMBI Direction enum
    int roundabout_exit;  // 1..19, else 0
    bool has_exit_angle;
    int exit_angle;       // signed degrees from 0x5202/0x000B or junction/description fallback
    bool arrival;
    bool road_is_fallback;// true when road came from 0x5201 current_road (0x5202 after_road empty)
    std::string road;         // road to turn into (after-maneuver road), else current road
    std::string dist_text;    // formatted for the KOMBI locale
    int kombi_unit;           // KOMBI Unit byte
    int64_t dist_m;           // metres to the next maneuver (approach logic lives in the Core)
    bool has_dist;
    CpView() : valid(false), maneuver_index(-1), kombi_dir(kombi::DIR_STRAIGHT), roundabout_exit(0),
               has_exit_angle(false), exit_angle(0), arrival(false), road_is_fallback(false),
               kombi_unit(kombi::U_M), dist_m(0), has_dist(false) {}
};

// Diagnostics for the in-car "is my nav app sending guidance?" readout (and logs).
struct RgiDiag {
    std::string source_name;        // nav app name (0x13), e.g. "Apple Maps", "Waze"
    bool source_supports_known;
    bool source_supports;           // 0x14: does this app/version send cluster metadata?
    int route_state;                // last 0x01
    int maneuver_count;             // last 0x0E
    int lane_total;                 // last 0x11
    bool lane_showing;              // last 0x12
    int last_maneuver_type;         // last 0x5202/0x03
    unsigned n_update;              // count of 0x5201 seen
    unsigned n_maneuver;            // count of 0x5202 seen
    unsigned n_lane;                // count of 0x5204 seen
    RgiDiag() : source_supports_known(false), source_supports(false), route_state(iap2::RS_NO_ROUTE),
                maneuver_count(0), lane_total(0), lane_showing(false), last_maneuver_type(255),
                n_update(0), n_maneuver(0), n_lane(0) {}
};

class RgiState {
public:
    static const int64_t kDefaultLanesWithinM = 800;
    static const int64_t kAppleShowingMaxM    = 1200;
    static const int64_t kLanesSlackM         = 200;
    static const int64_t kLaneHoldBackM       = 150;

    RgiState()
        : cur_index_(-1), last_index_(-1), dist_m_(0), has_dist_(false),
          phone_dist_unit_(kombi::U_FT), unit_system_(kombi::USYS_METRIC),
          lane_index_(0), has_lane_index_(false), has_lane_showing_(false),
          lanes_within_m_(kDefaultLanesWithinM), auto_lane_range_(true),
          lanes_near_(false), lanes_near_idx_(-1) {}

    void setLanesWithinMeters(int64_t m) {
        lanes_within_m_ = (m >= 0) ? m : kDefaultLanesWithinM;
        auto_lane_range_ = (m < 0);
    }

    // Feeds one parsed control-session message. Returns true if it was a Route Guidance message.
    bool onMessage(uint16_t msgid, const uint8_t* params, size_t len) {
        switch (msgid) {
            case iap2::MSG_RG_UPDATE:   onUpdate(params, len);   return true;
            case iap2::MSG_RG_MANEUVER: onManeuver(params, len); return true;
            case iap2::MSG_RG_LANE:     onLane(params, len);     return true;
            case iap2::MSG_STOP_RG:     reset();                 return true;
            default:                    return false;
        }
    }

    // Convenience: parse a 40 40-framed message and feed it.
    bool onFramedMessage(const uint8_t* buf, size_t n) {
        uint16_t msgid; const uint8_t* params; size_t plen;
        if (!iap2::parseControlMessage(buf, n, msgid, params, plen)) return false;
        return onMessage(msgid, params, plen);
    }

    // The gate. Guidance is drawn only when the app opts in AND the route is in a guiding state.
    bool guidanceOn() const {
        if (!diag_.source_supports_known || !diag_.source_supports) return false;
        int s = diag_.route_state;
        return s == iap2::RS_ROUTE_SET || s == iap2::RS_REROUTING || s == iap2::RS_PROCEED ||
               s == iap2::RS_ARRIVED;   // ARRIVED draws the destination flag once, then the app clears
    }

    // True when a supported app is in RS_LOADING / RS_LOCATING (mid-route recalculation / acquisition):
    // keeps the active guidance session alive and refreshes the reroute grace window.
    bool guidanceHolding() const {
        if (!diag_.source_supports_known || !diag_.source_supports) return false;
        int s = diag_.route_state;
        return s == iap2::RS_LOADING || s == iap2::RS_LOCATING;
    }

    // The current maneuver as a KOMBI-ready view. False when there is nothing to show (or 0x5202 for
    // the current maneuver index has not arrived yet).
    bool currentView(CpView& out) const {
        out = CpView();
        if (!guidanceOn()) return false;
        int shown_idx = -1;
        const CachedManeuver* man = resolveCurrentManeuver(shown_idx);
        if (!man || !man->present) return false;

        ManeuverIn mi;
        mi.type = man->type;
        mi.driving_side = man->driving_side;
        mi.has_exit_angle = man->has_exit_angle;
        mi.exit_angle = man->exit_angle;

        out.valid = true;
        out.maneuver_index = shown_idx;
        out.kombi_dir = cpManeuverToKombi(mi);
        out.roundabout_exit = cpRoundaboutExit(man->type);
        out.has_exit_angle = man->has_exit_angle;
        out.exit_angle = man->exit_angle;
        out.arrival = cpIsArrival(man->type);
        if ((out.arrival || diag_.route_state == iap2::RS_ARRIVED) && !destination_.empty()) {
            out.road = destination_;
            out.road_is_fallback = false;
        } else if (diag_.source_name == "Apple Maps" && !out.arrival &&
                   diag_.route_state != iap2::RS_ARRIVED && usefulInstruction(*man)) {
            out.road = man->description;
            out.road_is_fallback = false;
        } else if (!man->after_road.empty()) {
            out.road = man->after_road;
            out.road_is_fallback = false;
        } else {
            out.road = current_road_;
            out.road_is_fallback = !current_road_.empty();
        }
        resolveEffectiveDistance(man, out.has_dist, out.dist_m);
        if (out.has_dist) {
            std::string text; int unit;
            formatManeuverDistance(out.dist_m, text, unit);
            out.dist_text = text;
            out.kombi_unit = unit;
        } else {
            out.kombi_unit = kombi::shortUnitForSystem(unit_system_);
        }
        return true;
    }

    // Fallback straight-ahead view used only if 0x5201 has named a maneuver index whose 0x5202 details
    // still have not arrived after the worker's hold timeout (3s initial / 8s with an arrow shown).
    bool fallbackCurrentView(CpView& out) const {
        out = CpView();
        if (!guidanceOn()) return false;
        out.valid = true;
        out.maneuver_index = cur_index_;
        out.kombi_dir = kombi::DIR_STRAIGHT;
        out.road = current_road_;
        out.road_is_fallback = !current_road_.empty();
        if (has_dist_) {
            out.has_dist = true;
            out.dist_m = dist_m_;
            std::string text; int unit;
            formatManeuverDistance(out.dist_m, text, unit);
            out.dist_text = text;
            out.kombi_unit = unit;
        } else {
            out.kombi_unit = kombi::shortUnitForSystem(unit_system_);
        }
        return true;
    }

    kombi::UnitSystem unitSystem() const { return unit_system_; }

    const RgiDiag& diag() const { return diag_; }

    // Decoded 0x5204 KOMBI lane row for the currently displayed maneuver, with:
    //   1. Smart lane hold: retains a maneuver's lanes if the app sends them once and clears
    //      LaneGuidanceShowing before the turn is reached (released on maneuver change, arrival, or
    //      driving > kLaneHoldBackM past the minimum distance seen).
    //   2. Default 800 m (+200 m slack), or up to 1200 m for an explicit Apple Maps
    //      show request with a decoded row. Manual distance overrides take precedence.
    bool kombiLanes(kombi::Lanes& out) const {
        out.clear();
        if (!guidanceOn() || diag_.route_state == iap2::RS_ARRIVED) {
            lane_hold_.active = false;
            lanes_near_ = false;
            return false;
        }

        int shown_idx = -1;
        const CachedManeuver* man = resolveCurrentManeuver(shown_idx);
        bool has_eff_dist = false;
        int64_t eff_dist_m = 0;
        if (man) resolveEffectiveDistance(man, has_eff_dist, eff_dist_m);

        kombi::Lanes live;
        if (has_lane_index_ && (!has_lane_showing_ || diag_.lane_showing)) {
            std::map<int, CachedLaneSet>::const_iterator it = lane_sets_.find(lane_index_);
            if (it != lane_sets_.end() && it->second.present) {
                convertLaneSet(it->second, live);
            }
        }

        kombi::Lanes chosen;
        if (!man || !man->present) {
            lane_hold_.active = false;
            chosen = live;
        } else if (!live.empty()) {
            lane_hold_.active         = true;
            lane_hold_.man_index      = shown_idx;
            lane_hold_.man_type       = man->type;
            lane_hold_.man_step_m     = man->has_dist_between ? man->dist_between_m : -1;
            lane_hold_.man_road       = man->after_road;
            lane_hold_.has_least_dist = has_eff_dist;
            lane_hold_.least_dist_m   = eff_dist_m;
            lane_hold_.lanes          = live;
            chosen = live;
        } else if (lane_hold_.active) {
            int64_t step_m = man->has_dist_between ? man->dist_between_m : -1;
            bool same_man = (shown_idx == lane_hold_.man_index &&
                             man->type == lane_hold_.man_type &&
                             step_m == lane_hold_.man_step_m &&
                             man->after_road == lane_hold_.man_road);
            bool drove_away = (has_eff_dist && lane_hold_.has_least_dist &&
                               eff_dist_m > lane_hold_.least_dist_m + kLaneHoldBackM);
            if (!same_man || drove_away) {
                lane_hold_.active = false;
            } else {
                if (has_eff_dist && (!lane_hold_.has_least_dist || eff_dist_m < lane_hold_.least_dist_m)) {
                    lane_hold_.has_least_dist = true;
                    lane_hold_.least_dist_m   = eff_dist_m;
                }
                chosen = lane_hold_.lanes;
            }
        }

        if (chosen.empty()) return false;

        if (shown_idx != lanes_near_idx_) {
            lanes_near_     = false;
            lanes_near_idx_ = shown_idx;
        }
        if (lanes_within_m_ > 0 && has_eff_dist && eff_dist_m > 0) {
            int64_t limit = lanes_within_m_ + (lanes_near_ ? kLanesSlackM : 0);
            // Keep an already visible row across a brief showing=0, but never
            // activate a previously hidden, cached row at the extended range.
            if (auto_lane_range_ && man && man->present && diag_.source_name == "Apple Maps" &&
                has_lane_showing_ && ((!live.empty() && diag_.lane_showing) ||
                                      (live.empty() && lanes_near_)))
                limit = kAppleShowingMaxM;
            lanes_near_ = (eff_dist_m <= limit);
            if (!lanes_near_) return false;
        }

        out.swap(chosen);
        return true;
    }

    // One-line diagnostic string for the in-car readout / log.
    std::string describe() const {
        std::string s = "nav='";
        s += diag_.source_name.empty() ? "?" : diag_.source_name;
        s += "' supports=";
        s += !diag_.source_supports_known ? "unknown" : (diag_.source_supports ? "yes" : "no");
        s += " state=";
        s += routeStateName(diag_.route_state);
        s += diag_.source_supports_known && !diag_.source_supports
                 ? "  (app/version does not send cluster guidance; update it)" : "";
        return s;
    }

    void reset() {
        maneuvers_.clear();
        lane_sets_.clear();
        cur_index_ = -1;
        last_index_ = -1;
        current_road_.clear();
        destination_.clear();
        has_dist_ = false;
        dist_m_ = 0;
        phone_dist_text_.clear();
        lane_index_ = 0;
        has_lane_index_ = false;
        has_lane_showing_ = false;
        lane_hold_.active = false;
        lane_hold_.lanes.clear();
        lanes_near_ = false;
        lanes_near_idx_ = -1;
        // keep diag source fields; just mark route inactive
        diag_.route_state = iap2::RS_NO_ROUTE;
        diag_.lane_showing = false;
    }

    static const char* routeStateName(int s) {
        switch (s) {
            case iap2::RS_NO_ROUTE:  return "no-route";
            case iap2::RS_ROUTE_SET: return "guiding";
            case iap2::RS_ARRIVED:   return "arrived";
            case iap2::RS_LOADING:   return "loading";
            case iap2::RS_LOCATING:  return "locating";
            case iap2::RS_REROUTING: return "rerouting";
            case iap2::RS_PROCEED:   return "proceed-to-route";
            default:                 return "?";
        }
    }

private:
    struct LaneHoldState {
        bool         active;
        int          man_index;
        int          man_type;
        int64_t      man_step_m;
        std::string  man_road;
        bool         has_least_dist;
        int64_t      least_dist_m;
        kombi::Lanes lanes;
        LaneHoldState()
            : active(false), man_index(-1), man_type(255), man_step_m(-1),
              has_least_dist(false), least_dist_m(0) {}
    };

    static void convertLaneSet(const CachedLaneSet& src, kombi::Lanes& out) {
        out.clear();
        if (src.lanes.empty() || src.lanes.size() > kombi::LANE_MAX) return;
        for (size_t i = 0; i < src.lanes.size(); ++i) {
            const CachedLane& L = src.lanes[i];
            int angle = 1000;
            if (L.has_highlight && L.highlight_angle >= -360 && L.highlight_angle <= 360) {
                angle = L.highlight_angle;
            } else if (!L.angles.empty() && L.angles[0] >= -360 && L.angles[0] <= 360) {
                angle = L.angles[0];
            }
            if (angle == 1000) {
                out.clear();
                return;
            }
            uint8_t kind  = (L.status != 0) ? kombi::LANE_TAKE : kombi::LANE_OTHER;
            uint8_t arrow = (uint8_t)cpLaneArrowFromAngle(angle);
            // Highlight may be absent from the list of additional legal directions.
            uint16_t extra = 0;
            for (size_t j = 0; j < L.angles.size(); ++j) {
                int a = L.angles[j];
                if (a < -360 || a > 360) continue;
                int alt = cpLaneArrowFromAngle(a);
                if (alt != arrow) extra |= (uint16_t)(1u << alt);
            }
            out.push_back(kombi::Lane(kind, arrow, extra));
        }
    }

    static bool isRoundaboutType(int t) {
        return t == IM_ENTER_ROUNDABOUT || t == IM_EXIT_ROUNDABOUT ||
               (t >= IM_ROUNDABOUT_EXIT_1 && t <= IM_ROUNDABOUT_EXIT_19);
    }

    static bool namedTarget(const std::string& text, const std::string& prefix) {
        // tlvStr normalizes line breaks to " / ". An empty line is not a target.
        return text.compare(0, prefix.size(), prefix) == 0 &&
               text.find_first_not_of(" /", prefix.size()) != std::string::npos &&
               text[text.size() - 1] != ' ';
    }

    // Apple sometimes names the road *after* the merge in after_road.
    // Only accept a standalone label with a named target and matching maneuver,
    // or a concise instruction when CarPlay provides no target road name (e.g. parking lot).
    static bool usefulInstruction(const CachedManeuver& m) {
        const std::string& text = m.description;
        const std::string& road = m.after_road;
        if (text.empty() || text.size() > 40 || isRoundaboutType(m.type) || m.junction_type == 1)
            return false;
        for (size_t i=0; i<text.size(); ++i)
            if ((unsigned char)text[i] < 32) return false;
        if (m.type == IM_START_ROUTE || m.type == IM_START_ROUTE_U_TURN)
            return namedTarget(text, "Start on ");
        if ((m.type == IM_STRAIGHT || m.type == IM_ON_RAMP) && namedTarget(text, "Merge onto "))
            return true;
        if (road.empty()) {
            return text[0] != ' ' && text[text.size() - 1] != ' ' &&
                   text.find_first_not_of(" /") != std::string::npos;
        }
        // For all other instructions require a complete road label, not a substring.
        if (text.size() <= road.size()) return false;
        size_t at = text.find(road);
        if (at == std::string::npos) return false;
        size_t end = at + road.size();
        return (at == 0 || text[at-1] == ' ') && (end == text.size() || text[end] == ' ');
    }

    // Parses 1..12 immediately preceding pos `e` (optional single space allowed).
    static int clockNumberBefore(const std::string& s, size_t e) {
        if (e > 0 && s[e - 1] == ' ') --e;
        int v = 0, mul = 1, nd = 0;
        while (e > 0 && nd < 2 && s[e - 1] >= '0' && s[e - 1] <= '9') {
            v += (int)(s[e - 1] - '0') * mul;
            mul *= 10;
            --e;
            ++nd;
        }
        if (nd == 0 || (e > 0 && s[e - 1] >= '0' && s[e - 1] <= '9')) return 0;
        return (v >= 1 && v <= 12) ? v : 0;
    }

    // Extracts "<1..12> o'clock" (or UTF-8 curly apostrophe o’clock) as signed degrees.
    static bool clockAngleFromDesc(const std::string& s, int& out_deg) {
        size_t n = s.size();
        for (size_t i = 0; i < n; ++i) {
            int clk = 0;
            if (i + 7 <= n && s.compare(i, 7, "o'clock") == 0) {
                clk = clockNumberBefore(s, i);
            } else if (i + 9 <= n && s[i] == 'o' &&
                       (uint8_t)s[i + 1] == 0xE2 && (uint8_t)s[i + 2] == 0x80 && (uint8_t)s[i + 3] == 0x99 &&
                       s.compare(i + 4, 5, "clock") == 0) {
                clk = clockNumberBefore(s, i);
            }
            if (clk > 0) {
                int a = clk * 30;
                out_deg = (a == 360) ? 0 : (a > 180 ? a - 360 : a);
                return true;
            }
        }
        return false;
    }

    // Computes exact exit angle for roundabout exit `nth` (1..19) from 0x5202 field 10 junction road angles.
    static bool nthRoundaboutExitAngle(const CachedManeuver& m, int nth, int& out_deg) {
        if (nth <= 0) return false;
        std::vector<int> r;
        for (size_t i = 0; i < m.junction_angles.size() && r.size() < 16; ++i) {
            int a = m.junction_angles[i];
            if (a > -160 && a < 160) r.push_back(a); // exclude entry road behind (+/-180)
        }
        if ((size_t)nth > r.size()) return false;
        // Sort in traversal order around roundabout: RHT (CCW) meets highest positive angle first; LHT (CW) lowest first.
        for (size_t i = 1; i < r.size(); ++i) {
            for (size_t j = i; j > 0; --j) {
                bool swap_needed = (m.driving_side == 1) ? (r[j] < r[j - 1]) : (r[j] > r[j - 1]);
                if (!swap_needed) break;
                int tmp = r[j]; r[j] = r[j - 1]; r[j - 1] = tmp;
            }
        }
        out_deg = r[(size_t)(nth - 1)];
        return true;
    }

    static void applyExitAngleFallback(CachedManeuver& m) {
        if (m.has_exit_angle && m.exit_angle >= -360 && m.exit_angle <= 360) return;
        bool rb = isRoundaboutType(m.type) || m.junction_type == 1;
        if (!rb && m.type != IM_NO_TURN && m.type != IM_STRAIGHT && m.type != IM_FOLLOW_ROAD) return;
        int a = 0;
        if (!m.description.empty() && clockAngleFromDesc(m.description, a)) {
            m.has_exit_angle = true;
            m.exit_angle = a;
        } else if (m.type >= IM_ROUNDABOUT_EXIT_1 && m.type <= IM_ROUNDABOUT_EXIT_19 &&
                   nthRoundaboutExitAngle(m, m.type - IM_ROUNDABOUT_EXIT_1 + 1, a)) {
            m.has_exit_angle = true;
            m.exit_angle = a;
        }
    }

    void markPassedManeuvers(int new_cur_idx) {
        if (new_cur_idx <= 0) return;
        for (std::map<int, CachedManeuver>::iterator it = maneuvers_.begin(); it != maneuvers_.end(); ++it) {
            if (it->first < new_cur_idx) {
                it->second.passed = true;
            }
        }
        // Keep map bounded on very long routes by pruning old passed entries well behind cur_index_.
        while (maneuvers_.size() > 128) {
            std::map<int, CachedManeuver>::iterator first = maneuvers_.begin();
            if (first->first >= new_cur_idx) break;
            maneuvers_.erase(first);
        }
    }

    void observeIap2Unit(uint32_t du) {
        switch (du) {
            case iap2::DU_KM:
            case iap2::DU_M:
                unit_system_ = kombi::USYS_METRIC;
                break;
            case iap2::DU_YARDS:
                unit_system_ = kombi::USYS_IMPERIAL_YD;
                break;
            case iap2::DU_FEET:
                unit_system_ = kombi::USYS_IMPERIAL_FT;
                break;
            case iap2::DU_MILES:
                // Keep UK miles+yards if already observed; otherwise default miles to US miles+feet.
                if (unit_system_ != kombi::USYS_IMPERIAL_YD) {
                    unit_system_ = kombi::USYS_IMPERIAL_FT;
                }
                break;
            default:
                break;
        }
    }

    // Accepts a plain number such as "0.2", "1,000" or "900". Anything else is rejected so
    // the caller falls back to formatting the metres.
    static bool normalizeUsDistance(const std::string& in, int unit, std::string& out) {
        out.clear();
        if (in.empty() || in.size() > 7) return false;
        bool point = false;
        for (size_t i = 0; i < in.size(); ++i) {
            const char c = in[i];
            if (c >= '0' && c <= '9') { out += c; continue; }
            if ((c != '.' && c != ',') || i == 0 || i + 1 == in.size() || point) return false;
            if (c == ',' && in.size() - i == 4) continue;   // thousands separator
            if (unit == kombi::U_FT) return false;
            out += '.';
            point = true;
        }
        return true;
    }

    // Apple Maps and Google Maps switch units and round differently, so US distances repeat
    // the phone's own text. It is only valid together with the metres from the same update.
    void observePhoneDistance(const uint8_t* p, size_t n, bool got_dist) {
        iap2::Tlv field;
        const bool has_text = iap2::tlvFind(p, n, iap2::RGU_DIST_MAN_STR, field);
        if (!got_dist && !has_text) return;
        phone_dist_text_.clear();
        uint32_t du;
        if (!iap2::tlvU(p, n, iap2::RGU_DIST_MAN_UNITS, du)) return;
        if (du != iap2::DU_MILES && du != iap2::DU_FEET) return;
        phone_dist_unit_ = du == iap2::DU_MILES ? kombi::U_MI : kombi::U_FT;
        std::string text;
        if (normalizeUsDistance(iap2::tlvStr(p, n, iap2::RGU_DIST_MAN_STR), phone_dist_unit_, text))
            phone_dist_text_ = text;
    }

    void formatManeuverDistance(int64_t m, std::string& text, int& unit) const {
        if (has_dist_ && unit_system_ == kombi::USYS_IMPERIAL_FT && !phone_dist_text_.empty()) {
            text = phone_dist_text_;
            unit = phone_dist_unit_;
            return;
        }
        kombi::formatDistance(m, unit_system_, text, unit);
    }

    void onUpdate(const uint8_t* p, size_t n) {
        diag_.n_update++;
        uint32_t u;
        if (iap2::tlvU(p, n, iap2::RGU_ROUTE_STATE, u)) diag_.route_state = (int)u;
        std::string road = iap2::tlvStr(p, n, iap2::RGU_CURRENT_ROAD);
        if (!road.empty()) current_road_ = road;
        std::string dest = iap2::tlvStr(p, n, iap2::RGU_DESTINATION);
        if (!dest.empty()) destination_ = dest;
        std::string src = iap2::tlvStr(p, n, iap2::RGU_SOURCE_NAME);
        if (!src.empty()) diag_.source_name = src;
        if (iap2::tlvU(p, n, iap2::RGU_SOURCE_SUPPORTS, u)) {
            diag_.source_supports_known = true;
            diag_.source_supports = (u != 0);
        }
        if (iap2::tlvU(p, n, iap2::RGU_MANEUVER_COUNT, u)) diag_.maneuver_count = (int)u;
        if (iap2::tlvU(p, n, iap2::RGU_LANE_CUR_INDEX, u)) {
            lane_index_ = (int)u;
            has_lane_index_ = true;
        }
        if (iap2::tlvU(p, n, iap2::RGU_LANE_TOTAL, u)) diag_.lane_total = (int)u;
        if (iap2::tlvU(p, n, iap2::RGU_LANE_SHOWING, u)) {
            has_lane_showing_ = true;
            diag_.lane_showing = (u != 0);
        }
        if (iap2::tlvU(p, n, iap2::RGU_DIST_REM_UNITS, u)) observeIap2Unit(u);
        if (iap2::tlvU(p, n, iap2::RGU_DIST_MAN_UNITS, u)) observeIap2Unit(u);
        bool got_dist = iap2::tlvU(p, n, iap2::RGU_DIST_MANEUVER, u);
        if (got_dist) { dist_m_ = (int64_t)u; has_dist_ = true; }
        observePhoneDistance(p, n, got_dist);
        // CarPlay's first index stays active, including Start Route, until the phone advances it.
        iap2::Tlv list;
        if (iap2::tlvFind(p, n, iap2::RGU_MANEUVER_LIST, list) && list.len >= 2) {
            int next_idx = (int)iap2::rdBE16(list.data);
            if (next_idx != cur_index_ && !got_dist) {
                has_dist_ = false;
                phone_dist_text_.clear();
            }
            if (next_idx > cur_index_) markPassedManeuvers(next_idx);
            cur_index_ = next_idx;
        }
    }

    void onManeuver(const uint8_t* p, size_t n) {
        diag_.n_maneuver++;
        uint32_t u;
        int idx = 0;
        if (iap2::tlvU(p, n, iap2::RGM_INDEX, u)) idx = (int)u;
        // A 0x5202 with RGM_TYPE is a full maneuver snapshot; reset the slot so stale fields
        // (especially exit_angle) from an earlier route/maneuver at the same index never leak.
        // A partial 0x5202 without RGM_TYPE merges into an existing maneuver without resetting its type.
        uint32_t ty = 0;
        bool has_type = iap2::tlvU(p, n, iap2::RGM_TYPE, ty);
        std::map<int, CachedManeuver>::const_iterator prev = maneuvers_.find(idx);
        CachedManeuver m = (!has_type && prev != maneuvers_.end()) ? prev->second : CachedManeuver();
        if (has_type) {
            m.present = true;
            m.passed  = false;
            m.type    = (int)ty;
        }
        if (iap2::tlvU(p, n, iap2::RGM_DRIVING_SIDE, u)) m.driving_side = (int)u;
        if (iap2::tlvU(p, n, iap2::RGM_JUNCTION_TYPE, u)) m.junction_type = (int)u;
        if (iap2::tlvU(p, n, iap2::RGM_DIST_BETWEEN, u)) { m.has_dist_between = true; m.dist_between_m = (int64_t)u; }
        if (iap2::tlvU(p, n, iap2::RGM_DIST_UNITS, u)) observeIap2Unit(u);
        int a;
        if (iap2::tlvI16(p, n, iap2::RGM_EXIT_ANGLE, a)) {
            m.has_exit_angle = (a >= -360 && a <= 360);
            m.exit_angle     = m.has_exit_angle ? a : 0;
        }
        // Collect all JunctionElementAngle values (packed s16 array or repeated 0x000A TLVs).
        {
            bool saw_junc_angles = false;
            iap2::TlvReader r(p, n);
            iap2::Tlv t;
            while (r.next(t)) {
                if (t.id == iap2::RGM_JUNCTION_ANGLE) {
                    if (!saw_junc_angles) {
                        m.junction_angles.clear();
                        saw_junc_angles = true;
                    }
                    for (size_t q = 0; q + 2 <= t.len && m.junction_angles.size() < 16; q += 2) {
                        m.junction_angles.push_back((int)iap2::rdBE16s(t.data + q));
                    }
                }
            }
        }
        std::string desc = iap2::tlvStr(p, n, iap2::RGM_DESCRIPTION);
        iap2::Tlv desc_field;
        if (iap2::tlvFind(p, n, iap2::RGM_DESCRIPTION, desc_field)) m.description = desc;
        std::string ar = iap2::tlvStr(p, n, iap2::RGM_AFTER_ROAD);
        if (!ar.empty()) m.after_road = ar;

        applyExitAngleFallback(m);

        maneuvers_[idx] = m;
        if (m.present) diag_.last_maneuver_type = m.type;
        if (cur_index_ < 0 && m.present) cur_index_ = idx; // no list yet: track the latest
        last_index_ = idx;
    }

    void onLane(const uint8_t* p, size_t n) {
        diag_.n_lane++;
        uint32_t idx_u = 0;
        if (!iap2::tlvU(p, n, iap2::RGL_INDEX, idx_u)) return;
        int idx = (int)idx_u;

        CachedLaneSet set;
        set.present = true;

        iap2::TlvReader r(p, n);
        iap2::Tlv t;
        while (r.next(t)) {
            if (t.id != iap2::RGL_LANE_INFORMATIONS) continue;
            iap2::TlvReader sub(t.data, t.len);
            iap2::Tlv st;
            bool have_cur = false;
            while (sub.next(st)) {
                if (st.id == iap2::RGLI_POSITION || !have_cur) {
                    if (set.lanes.size() >= kombi::LANE_MAX) break;
                    CachedLane nl;
                    if (st.id == iap2::RGLI_POSITION && st.len >= 1) {
                        nl.pos = (st.len >= 2) ? iap2::rdBE16(st.data) : (uint16_t)st.data[0];
                    } else {
                        nl.pos = (uint16_t)set.lanes.size();
                    }
                    set.lanes.push_back(nl);
                    have_cur = true;
                }
                CachedLane& cur = set.lanes.back();
                if (st.id == iap2::RGLI_STATUS && st.len >= 1) {
                    cur.status = st.data[0];
                } else if (st.id == iap2::RGLI_ANGLES) {
                    for (size_t q = 0; q + 2 <= st.len && cur.angles.size() < 4; q += 2) {
                        cur.angles.push_back((int)iap2::rdBE16s(st.data + q));
                    }
                } else if (st.id == iap2::RGLI_HIGHLIGHT && st.len >= 2) {
                    cur.has_highlight = true;
                    cur.highlight_angle = (int)iap2::rdBE16s(st.data);
                }
            }
        }

        // Stable insertion sort by position left-to-right.
        for (size_t i = 1; i < set.lanes.size(); ++i) {
            for (size_t j = i; j > 0 && set.lanes[j - 1].pos > set.lanes[j].pos; --j) {
                CachedLane tmp = set.lanes[j];
                set.lanes[j] = set.lanes[j - 1];
                set.lanes[j - 1] = tmp;
            }
        }

        lane_sets_[idx] = set;
        while (lane_sets_.size() > 64) {
            std::map<int, CachedLaneSet>::iterator it = lane_sets_.begin();
            if (has_lane_index_ && it->first == lane_index_) {
                ++it;
                if (it == lane_sets_.end()) break;
            }
            lane_sets_.erase(it);
        }
    }

    void resolveEffectiveDistance(const CachedManeuver* man,
                                  bool& out_has_dist, int64_t& out_dist_m) const {
        out_has_dist = false;
        out_dist_m = 0;
        if (has_dist_) {
            out_has_dist = true;
            out_dist_m = dist_m_;
        } else if (man && man->has_dist_between) {
            out_has_dist = true;
            out_dist_m = man->dist_between_m;
        }
    }

    const CachedManeuver* resolveCurrentManeuver(int& out_idx) const {
        out_idx = -1;
        int idx = cur_index_ >= 0 ? cur_index_ : last_index_;
        std::map<int, CachedManeuver>::const_iterator it = maneuvers_.find(idx);
        if (it != maneuvers_.end() && it->second.present && !it->second.passed) {
            out_idx = idx;
            return &it->second;
        }
        return 0;
    }

    std::map<int, CachedManeuver> maneuvers_;
    std::map<int, CachedLaneSet>  lane_sets_;
    int cur_index_;
    int last_index_;
    std::string current_road_;
    std::string destination_;
    int64_t dist_m_;
    bool has_dist_;
    std::string phone_dist_text_;   // US text as shown on CarPlay, empty = format dist_m_ ourselves
    int phone_dist_unit_;
    kombi::UnitSystem unit_system_;
    int  lane_index_;
    bool has_lane_index_;
    bool has_lane_showing_;
    int64_t lanes_within_m_;
    bool auto_lane_range_;
    mutable LaneHoldState lane_hold_;
    mutable bool lanes_near_;
    mutable int  lanes_near_idx_;
    RgiDiag diag_;
};

} // namespace cp

#endif
