// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI (NBT Evo ID6). KOMBI target enums + distance formatting.
//
// The KOMBI (instrument cluster + windscreen HUD) draws BMW's own route-guidance graph. The enum values
// here are the ManeuverDescription / lane-arrow / unit codes of the BMW.IC.Guidance (SOME/IP 0xB006)
// service, as reverse-engineered and car-verified by nanaisu's NBT-AAD
// (github.com/Sq00ky/Supra-iDrive6-Android-Auto, milestone-7/src/kombi_nav_msg.hpp). Reused here under
// the same PolyForm Noncommercial license for this personal, non-commercial CarPlay integration.
//
// This header only defines the KOMBI-side vocabulary and host-side distance formatting; the actual
// SOME/IP frame builder and client (kombi_graph / kombi_client) are reused unchanged from NBT-AAD on
// the car. Pure, no I/O, strict C++98.
#ifndef CP_KOMBI_DEFS_HPP
#define CP_KOMBI_DEFS_HPP

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <string>
#include <vector>

namespace cp {
namespace kombi {

// KOMBI ManeuverDescription enum (BMW.IC.Guidance). Car-verified values from NBT-AAD: LEFT 6 / RIGHT 7
// and destination 10; the rest follow the KOMBI enum names.
enum Direction {
    DIR_STRAIGHT      = 1,   // STRAIGHT_ON
    DIR_HALF_LEFT     = 2,
    DIR_HALF_RIGHT    = 3,
    DIR_TIGHT_LEFT    = 4,
    DIR_TIGHT_RIGHT   = 5,
    DIR_LEFT          = 6,
    DIR_RIGHT         = 7,
    DIR_UTURN_LEFT    = 8,
    DIR_UTURN_RIGHT   = 9,
    DIR_DESTINATION   = 10,
    DIR_ROUNDABOUT_CW        = 14,  // left-hand traffic (generic)
    DIR_ROUNDABOUT_CCW       = 15,  // right-hand traffic (Serbia / EU, generic)
    DIR_ROUNDABOUT_CCW_STR   = 16,  // RHT roundabout: straight (0 deg)
    DIR_ROUNDABOUT_CCW_HR    = 17,  // RHT roundabout: half right (+45 deg)
    DIR_ROUNDABOUT_CCW_R     = 18,  // RHT roundabout: right (+90 deg)
    DIR_ROUNDABOUT_CCW_TR    = 19,  // RHT roundabout: sharp right (+135 deg)
    DIR_ROUNDABOUT_CCW_UTURN = 20,  // RHT roundabout: U-turn / back (+/-180 deg)
    DIR_ROUNDABOUT_CCW_TL    = 21,  // RHT roundabout: sharp left (-135 deg)
    DIR_ROUNDABOUT_CCW_L     = 22,  // RHT roundabout: left (-90 deg)
    DIR_ROUNDABOUT_CCW_HL    = 23,  // RHT roundabout: half left (-45 deg)
    DIR_HIGHWAY_IN_L         = 25,
    DIR_HIGHWAY_IN_R  = 26,
    DIR_HIGHWAY_OUT_L = 28,
    DIR_HIGHWAY_OUT_R = 29,
    DIR_LANE_CHANGE_L = 32,
    DIR_LANE_CHANGE_R = 33,
    DIR_FORK_LEFT     = 37,
    DIR_FORK_RIGHT    = 38
};

// Use a single diagonal for forks and exits instead of the factory "OUT" glyph for ramps
// to make the active branch clearer at night. Keep the original direction for maneuver tracking,
// lane recommendations and the separate High-Guidance renderer.
inline int nativeManeuverGlyph(int direction) {
    if (direction == DIR_HIGHWAY_OUT_L || direction == DIR_FORK_LEFT) return DIR_HALF_LEFT;
    if (direction == DIR_HIGHWAY_OUT_R || direction == DIR_FORK_RIGHT) return DIR_HALF_RIGHT;
    return direction;
}

// KOMBI distance unit byte that follows the distance text (read off a J29 HUD by NBT-AAD):
//   0 km, 1 mi, 3 m, 4 yd, 5 ft.
enum Unit {
    U_KM = 0x00,
    U_MI = 0x01,
    U_M  = 0x03,
    U_YD = 0x04,
    U_FT = 0x05
};

// Distance unit system inferred from the phone's CarPlay route guidance metadata.
enum UnitSystem {
    USYS_METRIC      = 0,   // km / m
    USYS_IMPERIAL_FT = 1,   // mi / ft (US)
    USYS_IMPERIAL_YD = 2    // mi / yd (UK)
};

inline int shortUnitForSystem(UnitSystem sys) {
    switch (sys) {
        case USYS_IMPERIAL_FT: return U_FT;
        case USYS_IMPERIAL_YD: return U_YD;
        default:               return U_M;
    }
}

// One KOMBI lane as the cluster draws it. kind 1 = a lane to take (highlighted), 2 = another lane.
// arrow uses the same enum as Direction (STRAIGHT_ON 1, HALF_* 2/3, TIGHT_* 4/5, LEFT/RIGHT 6/7,
// UTURN_* 8/9). Only the primary is sent to the native KOMBI lane model.
struct Lane {
    uint8_t kind;
    uint8_t arrow;
    uint16_t extra; // bit 1..9: additional allowed directions for the PiP renderer
    Lane() : kind(0), arrow(0), extra(0) {}
    Lane(uint8_t k, uint8_t a, uint16_t mask = 0) : kind(k), arrow(a), extra(mask) {}
    bool operator==(const Lane& o) const { return kind == o.kind && arrow == o.arrow && extra == o.extra; }
};
typedef std::vector<Lane> Lanes;
const uint8_t LANE_TAKE  = 1;
const uint8_t LANE_OTHER = 2;
const size_t  LANE_MAX   = 8;   // factory lane models seen: 2..7 lanes

inline const char* unitName(int u) {
    switch (u) {
        case U_KM: return "km";
        case U_MI: return "mi";
        case U_M:  return "m";
        case U_YD: return "yd";
        case U_FT: return "ft";
        default:   return "?";
    }
}

inline const char* directionName(int d) {
    switch (d) {
        case DIR_STRAIGHT:       return "STRAIGHT_ON";
        case DIR_HALF_LEFT:      return "HALF_LEFT";
        case DIR_HALF_RIGHT:     return "HALF_RIGHT";
        case DIR_TIGHT_LEFT:     return "TIGHT_LEFT";
        case DIR_TIGHT_RIGHT:    return "TIGHT_RIGHT";
        case DIR_LEFT:           return "LEFT";
        case DIR_RIGHT:          return "RIGHT";
        case DIR_UTURN_LEFT:     return "UTURN_LEFT";
        case DIR_UTURN_RIGHT:    return "UTURN_RIGHT";
        case DIR_DESTINATION:    return "DESTINATION";
        case DIR_ROUNDABOUT_CW:        return "ROUNDABOUT_CW";
        case DIR_ROUNDABOUT_CCW:       return "ROUNDABOUT_CCW";
        case DIR_ROUNDABOUT_CCW_STR:   return "ROUNDABOUT_CCW_STRAIGHT";
        case DIR_ROUNDABOUT_CCW_HR:    return "ROUNDABOUT_CCW_HALF_RIGHT";
        case DIR_ROUNDABOUT_CCW_R:     return "ROUNDABOUT_CCW_RIGHT";
        case DIR_ROUNDABOUT_CCW_TR:    return "ROUNDABOUT_CCW_TIGHT_RIGHT";
        case DIR_ROUNDABOUT_CCW_UTURN: return "ROUNDABOUT_CCW_UTURN";
        case DIR_ROUNDABOUT_CCW_TL:    return "ROUNDABOUT_CCW_TIGHT_LEFT";
        case DIR_ROUNDABOUT_CCW_L:     return "ROUNDABOUT_CCW_LEFT";
        case DIR_ROUNDABOUT_CCW_HL:    return "ROUNDABOUT_CCW_HALF_LEFT";
        case DIR_HIGHWAY_IN_L:         return "HIGHWAY_IN_LEFT";
        case DIR_HIGHWAY_IN_R:   return "HIGHWAY_IN_RIGHT";
        case DIR_HIGHWAY_OUT_L:  return "HIGHWAY_OUT_LEFT";
        case DIR_HIGHWAY_OUT_R:  return "HIGHWAY_OUT_RIGHT";
        case DIR_LANE_CHANGE_L:  return "LANE_CHANGE_LEFT";
        case DIR_LANE_CHANGE_R:  return "LANE_CHANGE_RIGHT";
        case DIR_FORK_LEFT:      return "FORK_LEFT";
        case DIR_FORK_RIGHT:     return "FORK_RIGHT";
        default:                 return "?";
    }
}

// ---- integer-only distance formatting (the daemon does not link libm) ------------------------------
inline std::string fmtInt(int64_t v) {
    char b[32];
    snprintf(b, sizeof(b), "%lld", (long long)v);
    return std::string(b);
}

// One decimal place, integer math: v_milli is value*1000 (e.g. 1.3 -> 1300).
inline std::string fmt1FromMilli(int64_t v_milli) {
    bool neg = v_milli < 0;
    int64_t a = neg ? -v_milli : v_milli;
    int64_t whole = a / 1000;
    int64_t frac1 = (a % 1000) / 100;            // tenths, truncated
    char b[48];
    snprintf(b, sizeof(b), "%s%lld.%lld", neg ? "-" : "", (long long)whole, (long long)frac1);
    return std::string(b);
}

// Metric display from metres, Google-Maps style: >=1 km -> one-decimal km; below that metres in
// 10 m steps under 100 m, else 50 m steps; floor 10 m. Sets text + KOMBI unit byte. Mirrors NBT-AAD.
inline void metricDisplay(int64_t m, std::string& text, int& unit) {
    if (m >= 1000) {
        // round to nearest 100 m for the one-decimal km value
        int64_t km_milli = ((m + 50) / 100) * 100;   // metres rounded to 100 m
        text = fmt1FromMilli(km_milli);              // km_milli is metres == value*1000 of km
        unit = U_KM;
        return;
    }
    int64_t step = (m < 100) ? 10 : 50;
    int64_t r = (m / step) * step;
    if (r < 10) r = 10;
    text = fmtInt(r);
    unit = U_M;
}

// UK uses tens through 300 m. US uses tens below 100 ft, otherwise fifties.
// Ratios are in ten-thousandths of a metre (1 ft = 0.3048 m, 1 yd = 0.9144 m).
inline void imperialDisplay(int64_t m, int short_unit, std::string& text, int& unit) {
    const bool yards = short_unit == U_YD;
    if (m >= (yards ? 301 : 305)) {
        int64_t mi_tenths = (m * 10000 + 804672) / 1609344;
        if (mi_tenths < 1) mi_tenths = 1;
        text = fmt1FromMilli(mi_tenths * 100);
        unit = U_MI;
        return;
    }
    const int64_t ratio = yards ? 9144 : 3048;
    const int64_t scaled = (m > 0) ? m * 10000 : 0;
    const int64_t step = (yards || scaled < 100 * ratio) ? 10 : 50;
    const int64_t divisor = step * ratio;
    int64_t r = ((scaled + divisor / 2) / divisor) * step;
    if (r < 10 && (!yards || m > 0)) r = 10;
    text = fmtInt(r);
    unit = short_unit;
}

inline void imperialFeetDisplay(int64_t m, std::string& text, int& unit) {
    imperialDisplay(m, U_FT, text, unit);
}

inline void imperialYardsDisplay(int64_t m, std::string& text, int& unit) {
    imperialDisplay(m, U_YD, text, unit);
}

inline void formatDistance(int64_t m, UnitSystem sys, std::string& text, int& unit) {
    switch (sys) {
        case USYS_IMPERIAL_FT: imperialFeetDisplay(m, text, unit);  break;
        case USYS_IMPERIAL_YD: imperialYardsDisplay(m, text, unit); break;
        default:               metricDisplay(m, text, unit);        break;
    }
}

// Prepends a short exit-number prefix ("Exit N - <road>", or "Exit N" if road is blank) for
// roundabout maneuvers since KOMBI ManeuverDescription 0x0F has no exit-number field inside the glyph.
inline std::string formatRoundaboutRoad(const std::string& road, int exit_num) {
    if (exit_num <= 0) return road;
    size_t b = 0;
    while (b < road.size() && (road[b] == ' ' || road[b] == '\t')) ++b;
    size_t e = road.size();
    while (e > b && (road[e - 1] == ' ' || road[e - 1] == '\t')) --e;
    std::string prefix = "Exit " + fmtInt(exit_num);
    if (b == e) return prefix;
    return prefix + " - " + road.substr(b, e - b);
}

} // namespace kombi
} // namespace cp

#endif
