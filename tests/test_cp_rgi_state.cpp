// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests for the RGI state machine and the app-agnostic gate (the Waze on/off behaviour).
#include "../src/cp_rgi_state.hpp"
#include "iap2_build.hpp"
#include "test_util.hpp"

#include <cstring>

using namespace cp;

// Builds a 0x5201 RouteGuidanceUpdate.
static std::vector<uint8_t> update(int routeState, const char* source, int supports /*-1 = omit*/,
                                   int curIndex /*-1 = omit*/, int distManeuverM /*-1 = omit*/,
                                   int maneuverCount) {
    std::vector<uint8_t> p;
    t::u8(p, iap2::RGU_ROUTE_STATE, (uint8_t)routeState);
    if (source) t::str(p, iap2::RGU_CURRENT_ROAD, "Current Rd");
    if (source) t::str(p, iap2::RGU_SOURCE_NAME, source);
    if (supports >= 0) t::u8(p, iap2::RGU_SOURCE_SUPPORTS, (uint8_t)supports);
    if (maneuverCount >= 0) t::u16(p, iap2::RGU_MANEUVER_COUNT, (uint16_t)maneuverCount);
    if (curIndex >= 0) t::u16(p, iap2::RGU_MANEUVER_LIST, (uint16_t)curIndex);
    if (distManeuverM >= 0) t::u32(p, iap2::RGU_DIST_MANEUVER, (uint32_t)distManeuverM);
    return t::framed(iap2::MSG_RG_UPDATE, p);
}

// Builds a 0x5202 RouteGuidanceManeuverUpdate.
static std::vector<uint8_t> maneuver(int index, int type, const char* afterRoad, int side) {
    std::vector<uint8_t> p;
    t::u16(p, iap2::RGM_INDEX, (uint16_t)index);
    t::u8(p, iap2::RGM_TYPE, (uint8_t)type);
    if (afterRoad) t::str(p, iap2::RGM_AFTER_ROAD, afterRoad);
    if (side >= 0) t::u8(p, iap2::RGM_DRIVING_SIDE, (uint8_t)side);
    return t::framed(iap2::MSG_RG_MANEUVER, p);
}

static void feed(RgiState& st, const std::vector<uint8_t>& m) {
    st.onFramedMessage(&m[0], m.size());
}

// Apple Maps / Google Maps / Waze 5.4.0+: supports=1, a real turn shows on the cluster.
static int test_supported_app_draws() {
    RgiState st;
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 250, 3));
    feed(st, maneuver(0, IM_LEFT_TURN, "Knez Mihailova", 0));
    CHECK(st.guidanceOn());
    CpView v;
    CHECK(st.currentView(v));
    CHECK(v.valid);
    CHECK_EQ(v.kombi_dir, kombi::DIR_LEFT);
    CHECK_STR(v.road, "Knez Mihailova");
    CHECK(v.has_dist);
    CHECK_STR(v.dist_text, "250");
    CHECK_EQ(v.kombi_unit, kombi::U_M);
    CHECK_EQ(st.diag().maneuver_count, 3);
    return 0;
}

// Old Waze build: supports=0 -> nothing drawn (fail-clean), and the readout says to update.
static int test_old_waze_fail_clean() {
    RgiState st;
    feed(st, update(iap2::RS_ROUTE_SET, "Waze", 0, 0, 250, 3));
    feed(st, maneuver(0, IM_RIGHT_TURN, "Terazije", 0));
    CHECK(!st.guidanceOn());
    CpView v;
    CHECK(!st.currentView(v));
    CHECK(!v.valid);
    // diagnostics still populated, and describe() explains why nothing shows
    CHECK(st.diag().source_supports_known);
    CHECK(!st.diag().source_supports);
    CHECK_STR(st.diag().source_name, "Waze");
    CHECK(std::strstr(st.describe().c_str(), "update") != 0);
    return 0;
}

// supports flag not received yet -> conservative: draw nothing until we know.
static int test_supports_unknown() {
    RgiState st;
    std::vector<uint8_t> p;
    t::u8(p, iap2::RGU_ROUTE_STATE, iap2::RS_ROUTE_SET);
    t::u16(p, iap2::RGU_MANEUVER_LIST, 0);
    std::vector<uint8_t> m = t::framed(iap2::MSG_RG_UPDATE, p);
    feed(st, m);
    feed(st, maneuver(0, IM_LEFT_TURN, "X", 0));
    CHECK(!st.diag().source_supports_known);
    CHECK(!st.guidanceOn());
    CpView v;
    CHECK(!st.currentView(v));
    return 0;
}

// A supported app but the route is still loading -> off until it is guiding.
static int test_loading_state_off() {
    RgiState st;
    feed(st, update(iap2::RS_LOADING, "Apple Maps", 1, 0, 250, 1));
    feed(st, maneuver(0, IM_LEFT_TURN, "X", 0));
    CHECK(!st.guidanceOn());
    return 0;
}

// Distance >= 1 km formats as one-decimal kilometres.
static int test_distance_km() {
    RgiState st;
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 1500, 1));
    feed(st, maneuver(0, IM_RIGHT_TURN, "A1", 0));
    CpView v;
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "1.5");
    CHECK_EQ(v.kombi_unit, kombi::U_KM);
    return 0;
}

// Roundabout exit from the 28..46 maneuver types: angle-driven exit glyph + exit-number fallback,
// plus non-leakage of stale exit_angle when an index is reused by a newer maneuver.
static int test_roundabout_exit_view() {
    RgiState st;
    feed(st, update(iap2::RS_ROUTE_SET, "Google Maps", 1, 0, 120, 1));
    feed(st, maneuver(0, /*ROUNDABOUT_EXIT_3*/30, "Vojvode Stepe", 0));
    CpView v;
    CHECK(st.currentView(v));
    CHECK_EQ(v.kombi_dir, kombi::DIR_ROUNDABOUT_CCW_L);
    CHECK_EQ(v.roundabout_exit, 3);
    CHECK(!v.has_exit_angle);
    CHECK_STR(kombi::formatRoundaboutRoad(v.road, v.roundabout_exit), "Exit 3 - Vojvode Stepe");

    // Explicit exit angle (+45 deg on exit 1) wins over exit-number heuristic.
    std::vector<uint8_t> p;
    t::u16(p, iap2::RGM_INDEX, 0);
    t::u8(p, iap2::RGM_TYPE, /*ROUNDABOUT_EXIT_1*/28);
    t::u8(p, iap2::RGM_DRIVING_SIDE, 0);
    t::i16(p, iap2::RGM_EXIT_ANGLE, 45);
    t::str(p, iap2::RGM_AFTER_ROAD, "Bulevar");
    feed(st, t::framed(iap2::MSG_RG_MANEUVER, p));
    CHECK(st.currentView(v));
    CHECK_EQ(v.kombi_dir, kombi::DIR_ROUNDABOUT_CCW_HR);
    CHECK_EQ(v.roundabout_exit, 1);
    CHECK(v.has_exit_angle);
    CHECK_EQ(v.exit_angle, 45);

    // Reusing index 0 with a new roundabout maneuver that omits RGM_EXIT_ANGLE must NOT inherit +45 deg.
    feed(st, maneuver(0, /*ROUNDABOUT_EXIT_3*/30, "Vojvode Stepe", 0));
    CHECK(st.currentView(v));
    CHECK(!v.has_exit_angle);
    CHECK_EQ(v.kombi_dir, kombi::DIR_ROUNDABOUT_CCW_L);

    // Road formatting edge cases: empty/whitespace road and non-roundabout maneuver.
    CHECK_STR(kombi::formatRoundaboutRoad("", 2), "Exit 2");
    CHECK_STR(kombi::formatRoundaboutRoad("   ", 2), "Exit 2");
    CHECK_STR(kombi::formatRoundaboutRoad("  Vojvode Stepe  ", 2), "Exit 2 - Vojvode Stepe");
    CHECK_STR(kombi::formatRoundaboutRoad("Knez Mihailova", 0), "Knez Mihailova");
    return 0;
}

// Arrival draws the destination flag.
static int test_arrival_view() {
    RgiState st;
    feed(st, update(iap2::RS_ARRIVED, "Apple Maps", 1, 0, 0, 1));
    feed(st, maneuver(0, IM_ARRIVE_A, "Oak Ave", -1));
    CpView v;
    CHECK(st.currentView(v));
    CHECK(v.arrival);
    CHECK_EQ(v.kombi_dir, kombi::DIR_DESTINATION);
    CHECK_STR(v.road, "Oak Ave");

    // When 0x5201 RGU_DESTINATION is provided, arrival shows the destination name/address instead of the last street.
    {
        std::vector<uint8_t> u;
        t::str(u, iap2::RGU_DESTINATION, "123 Main St");
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK(v.arrival);
    CHECK_STR(v.road, "123 Main St");

    // Non-arrival maneuver still shows the maneuver's after_road, not the destination.
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 1, 200, 1));
    feed(st, maneuver(1, IM_RIGHT_TURN, "Elm St", 0));
    CHECK(st.currentView(v));
    CHECK(!v.arrival);
    CHECK_STR(v.road, "Elm St");
    return 0;
}

// StopRouteGuidance clears the route.
static int test_stop_resets() {
    RgiState st;
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 250, 1));
    feed(st, maneuver(0, IM_LEFT_TURN, "X", 0));
    CHECK(st.guidanceOn());
    std::vector<uint8_t> stop = cp::iap2::buildStopRouteGuidance(0x001E);
    feed(st, stop);
    CHECK(!st.guidanceOn());
    return 0;
}

// iAP2 NUL-terminated strings (incl. 1-byte "\0" empty string) + 0x5202 initialDistance fallback.
static int test_nul_strings_and_maneuver_distance_fallback() {
    RgiState st;
    // Build a 0x5201 where strings carry trailing NULs (as on the real iAP2 wire) and 0x000A is omitted.
    std::vector<uint8_t> u;
    t::u8(u, iap2::RGU_ROUTE_STATE, iap2::RS_ROUTE_SET);
    const char src_nul[] = "Apple Maps";
    iap2::putTlv(u, iap2::RGU_SOURCE_NAME, (const uint8_t*)src_nul, sizeof(src_nul)); // includes '\0'
    const char rd_nul[] = "Vidakoviceva";
    iap2::putTlv(u, iap2::RGU_CURRENT_ROAD, (const uint8_t*)rd_nul, sizeof(rd_nul));  // includes '\0'
    t::u8(u, iap2::RGU_SOURCE_SUPPORTS, 1);
    t::u16(u, iap2::RGU_MANEUVER_LIST, 0);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, u));

    // describe() must not be truncated by an embedded NUL after "Apple Maps".
    CHECK(std::strstr(st.describe().c_str(), "supports=yes") != 0);

    // Build a 0x5202 with a 1-byte "\0" empty AfterManeuverRoadName and a 350 m initialDistance (0x0005).
    std::vector<uint8_t> m;
    t::u16(m, iap2::RGM_INDEX, 0);
    t::u8(m, iap2::RGM_TYPE, IM_RIGHT_TURN);
    const uint8_t empty_nul[1] = { 0 };
    iap2::putTlv(m, iap2::RGM_AFTER_ROAD, empty_nul, 1);
    t::u32(m, iap2::RGM_DIST_BETWEEN, 350);
    feed(st, t::framed(iap2::MSG_RG_MANEUVER, m));

    CpView v;
    CHECK(st.currentView(v));
    // Empty NUL after-road must fall back to current_road ("Vidakoviceva"), never become "\0" / "".
    CHECK_STR(v.road, "Vidakoviceva");
    // Distance falls back to 0x5202 RGM_DIST_BETWEEN (350 m) when 0x5201 0x000A hasn't arrived yet.
    CHECK(v.has_dist);
    CHECK_STR(v.dist_text, "350");
    CHECK_EQ(v.kombi_unit, kombi::U_M);
    CHECK(v.road_is_fallback);
    return 0;
}

// 0x5204 LaneGuidanceInformation: sorting by position, highlight override, smart lane hold, and 800m gate.
static int test_lanes_decode_hold_and_distance_gate() {
    RgiState st;
    // Build 0x5204 set #3 out of position order: pos 2 (right only, not good), pos 0 (left+straight, preferred -90),
    // pos 1 (left, good).
    std::vector<uint8_t> lp;
    t::u16(lp, iap2::RGL_INDEX, 3);
    const int a_right[1] = { 90 };
    const int a_ls[2]    = { 0, -90 };
    const int a_left[1]  = { -90 };
    t::laneInfo(lp, 2, 0, a_right, 1, 1000);
    t::laneInfo(lp, 0, 2, a_ls,    2, -90);
    t::laneInfo(lp, 1, 1, a_left,  1, -90);
    feed(st, t::framed(iap2::MSG_RG_LANE, lp));

    feed(st, maneuver(0, IM_LEFT_TURN, "Jurija Gagarina", 0));

    // Outside the Apple Maps ceiling, even an explicit show request is gated.
    std::vector<uint8_t> u1;
    t::u8(u1,  iap2::RGU_ROUTE_STATE,     iap2::RS_ROUTE_SET);
    t::str(u1, iap2::RGU_SOURCE_NAME,     "Apple Maps");
    t::u8(u1,  iap2::RGU_SOURCE_SUPPORTS, 1);
    t::u16(u1, iap2::RGU_MANEUVER_LIST,   0);
    t::u32(u1, iap2::RGU_DIST_MANEUVER,   1201);
    t::u16(u1, iap2::RGU_LANE_CUR_INDEX,  3);
    t::u8(u1,  iap2::RGU_LANE_SHOWING,    1);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, u1));

    kombi::Lanes kl;
    CHECK(!st.kombiLanes(kl));

    // A hidden row cannot start early on a clear. The normal hold still works at 750 m.
    std::vector<uint8_t> u2;
    t::u8(u2,  iap2::RGU_LANE_SHOWING,  0);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, u2));
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 0, 950, 1));
    CHECK(!st.kombiLanes(kl));
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 0, 750, 1));
    CHECK(st.kombiLanes(kl));
    CHECK_EQ(kl.size(), 3u);
    CHECK_EQ(kl[0].kind,  kombi::LANE_TAKE);
    CHECK_EQ(kl[0].arrow, kombi::DIR_LEFT);
    CHECK_EQ(kl[0].extra, 1u << kombi::DIR_STRAIGHT);
    CHECK_EQ(kl[1].kind,  kombi::LANE_TAKE);
    CHECK_EQ(kl[1].arrow, kombi::DIR_LEFT);
    CHECK_EQ(kl[2].kind,  kombi::LANE_OTHER);
    CHECK_EQ(kl[2].arrow, kombi::DIR_RIGHT);

    // Small GPS jump to 840 m (within +150 m hold-back AND <= 800 + 200 m slack) keeps lanes lit.
    std::vector<uint8_t> u3;
    t::u32(u3, iap2::RGU_DIST_MANEUVER, 840);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, u3));
    CHECK(st.kombiLanes(kl));
    CHECK_EQ(kl.size(), 3u);

    // Driving down to 50 m, then > 150 m away (missed turn -> 250 m) drops held lanes cleanly.
    std::vector<uint8_t> u4;
    t::u32(u4, iap2::RGU_DIST_MANEUVER, 50);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, u4));
    CHECK(st.kombiLanes(kl));

    std::vector<uint8_t> u5;
    t::u32(u5, iap2::RGU_DIST_MANEUVER, 250);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, u5));
    CHECK(!st.kombiLanes(kl));
    return 0;
}

// Start-marker skip (type 11 within 30 m), roundabout nth_exit + o'clock fallbacks, partial 0x5202 merge,
// and reroute stale-maneuver protection.
static int test_follow_start_marker_and_fallbacks() {
    RgiState st;

    // Maneuver 0 = IM_START_ROUTE, Maneuver 1 = IM_RIGHT_TURN (180 m step length).
    feed(st, maneuver(0, IM_START_ROUTE, "Start Rd", 0));
    {
        std::vector<uint8_t> m1;
        t::u16(m1, iap2::RGM_INDEX, 1);
        t::u8(m1,  iap2::RGM_TYPE, IM_RIGHT_TURN);
        t::str(m1, iap2::RGM_AFTER_ROAD, "Nemanjina");
        t::u32(m1, iap2::RGM_DIST_BETWEEN, 180);
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, m1));
    }
    {
        std::vector<uint8_t> u;
        t::u8(u,  iap2::RGU_ROUTE_STATE, iap2::RS_ROUTE_SET);
        t::str(u, iap2::RGU_SOURCE_NAME, "Google Maps");
        t::u8(u,  iap2::RGU_SOURCE_SUPPORTS, 1);
        uint8_t list[4] = { 0, 0, 0, 1 };       // [0, 1]
        iap2::putTlv(u, iap2::RGU_MANEUVER_LIST, list, sizeof(list));
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }

    CpView v;
    CHECK(st.currentView(v));
    CHECK_EQ(v.maneuver_index, 0);
    CHECK(!v.has_dist); // Never borrow the upcoming turn's 180 m.

    // Distance-only updates must not advance the instruction, even at zero.
    const int distances[] = {30, 10, 0};
    for (int i = 0; i < 3; ++i) {
        feed(st, update(iap2::RS_ROUTE_SET, 0, -1, -1, distances[i], 2));
        CHECK(st.currentView(v));
        CHECK_EQ(v.maneuver_index, 0);
        CHECK_EQ(v.kombi_dir, kombi::DIR_STRAIGHT);
        CHECK_STR(v.road, "Start Rd");
        CHECK(v.has_dist);
        CHECK_EQ(v.dist_m, distances[i]);
    }

    // Only the phone's index change advances to the cached right turn.
    feed(st, update(iap2::RS_ROUTE_SET, 0, -1, 1, 140, 2));
    CHECK(st.currentView(v));
    CHECK_EQ(v.maneuver_index, 1);
    CHECK_EQ(v.kombi_dir, kombi::DIR_RIGHT);
    CHECK_STR(v.road, "Nemanjina");
    CHECK_EQ(v.dist_m, 140);

    // Partial 0x5202 update on maneuver 1 (without RGM_TYPE) updates road without wiping IM_RIGHT_TURN.
    {
        std::vector<uint8_t> pm;
        t::u16(pm, iap2::RGM_INDEX, 1);
        t::str(pm, iap2::RGM_AFTER_ROAD, "Nemanjina St");
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, pm));
    }
    CHECK(st.currentView(v));
    CHECK_EQ(v.kombi_dir, kombi::DIR_RIGHT);
    CHECK_STR(v.road, "Nemanjina St");

    // Reroute jumps maneuver_list back to [0] BEFORE fresh 0x5202(0) arrives -> must NOT flash old passed 0!
    feed(st, update(iap2::RS_ROUTE_SET, 0, -1, 0, 220, 2));
    CHECK(!st.currentView(v));

    // Fresh 0x5202(0): 3-arm Y-roundabout (junction angles: +180 entry, +45 exit 1, -135 exit 2) with NO field 11.
    {
        std::vector<uint8_t> rb;
        t::u16(rb, iap2::RGM_INDEX, 0);
        t::u8(rb,  iap2::RGM_TYPE, /*ROUNDABOUT_EXIT_2*/29);
        t::u8(rb,  iap2::RGM_DRIVING_SIDE, 0);
        t::u8(rb,  iap2::RGM_JUNCTION_TYPE, 1);
        uint8_t angs[6] = {
            0x00, 0xB4, // +180 (entry)
            0x00, 0x2D, // +45  (exit 1)
            0xFF, 0x79  // -135 (exit 2)
        };
        iap2::putTlv(rb, iap2::RGM_JUNCTION_ANGLE, angs, sizeof(angs));
        t::str(rb, iap2::RGM_AFTER_ROAD, "Autokomanda");
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, rb));
    }
    CHECK(st.currentView(v));
    CHECK(v.has_exit_angle);
    CHECK_EQ(v.exit_angle, -135);
    CHECK_EQ(v.kombi_dir, kombi::DIR_ROUNDABOUT_CCW_TL);

    // Description clock fallback ("Take the 9 o'clock exit") when field 11 is absent.
    {
        std::vector<uint8_t> rb2;
        t::u16(rb2, iap2::RGM_INDEX, 0);
        t::u8(rb2,  iap2::RGM_TYPE, IM_EXIT_ROUNDABOUT);
        t::u8(rb2,  iap2::RGM_DRIVING_SIDE, 0);
        t::str(rb2, iap2::RGM_DESCRIPTION, "Take the 9 o'clock exit");
        t::str(rb2, iap2::RGM_AFTER_ROAD, "Slavija");
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, rb2));
    }
    CHECK(st.currentView(v));
    CHECK(v.has_exit_angle);
    CHECK_EQ(v.exit_angle, -90);
    CHECK_EQ(v.kombi_dir, kombi::DIR_ROUNDABOUT_CCW_L);
    return 0;
}

// Auto-detection of imperial units (US mi/ft and UK mi/yd) from iAP2 unit TLVs + switching back to metric.
static int test_auto_unit_detection() {
    RgiState st;
    feed(st, maneuver(0, IM_RIGHT_TURN, "Main St", 0));

    // 1. US imperial via 0x5201 RGU_DIST_MAN_UNITS = DU_FEET (4)
    {
        std::vector<uint8_t> u;
        t::u8(u,  iap2::RGU_ROUTE_STATE,     iap2::RS_ROUTE_SET);
        t::str(u, iap2::RGU_SOURCE_NAME,     "Apple Maps");
        t::u8(u,  iap2::RGU_SOURCE_SUPPORTS, 1);
        t::u16(u, iap2::RGU_MANEUVER_LIST,   0);
        t::u32(u, iap2::RGU_DIST_MANEUVER,   120); // 120 m = 393.7 ft -> 400 ft
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS,  iap2::DU_FEET);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CpView v;
    CHECK(st.currentView(v));
    CHECK_EQ(st.unitSystem(), kombi::USYS_IMPERIAL_FT);
    CHECK_STR(v.dist_text, "400");
    CHECK_EQ(v.kombi_unit, kombi::U_FT);

    // The reported 500 ft mismatch, step boundaries and the final feet before miles.
    const struct { int metres; const char* text; } cases[] = {
        {152, "500"}, {144, "450"}, {145, "500"}, {91, "300"},
        {30, "100"}, {29, "100"}, {28, "90"}, {15, "50"},
        {4, "10"}, {5, "20"}, {0, "10"}, {304, "1000"}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        feed(st, update(iap2::RS_ROUTE_SET, 0, -1, 0, cases[i].metres, 1));
        CHECK(st.currentView(v));
        CHECK_EQ(v.kombi_unit, kombi::U_FT);
        CHECK_STR(v.dist_text, cases[i].text);
    }

    // 900 ft (275 m) stays in feet (< 1000 ft threshold).
    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  275); // 275 m = 902.2 ft -> 900 ft
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_FEET);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "900");
    CHECK_EQ(v.kombi_unit, kombi::U_FT);

    // Below 100 ft uses 10 ft steps; very short US distance floors at 10 ft.
    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  8); // 8 m = 26.2 ft -> 30 ft
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_FEET);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "30");
    CHECK_EQ(v.kombi_unit, kombi::U_FT);

    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  2); // 2 m = 6.5 ft -> 10 ft floor
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_FEET);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "10");
    CHECK_EQ(v.kombi_unit, kombi::U_FT);

    // >= 1000 ft (305 m) formats in one-decimal miles.
    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  305); // 305 m = 0.19 mi -> 0.2 mi
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_MILES);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "0.2");
    CHECK_EQ(v.kombi_unit, kombi::U_MI);

    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  2414); // 1.5 mi
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_MILES);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "1.5");
    CHECK_EQ(v.kombi_unit, kombi::U_MI);

    // 2. UK imperial via 0x5202 RGM_DIST_UNITS = DU_YARDS (3), preserved across DU_MILES updates.
    {
        std::vector<uint8_t> m;
        t::u16(m, iap2::RGM_INDEX, 0);
        t::u8(m,  iap2::RGM_DIST_UNITS, iap2::DU_YARDS);
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, m));
    }
    CHECK_EQ(st.unitSystem(), kombi::USYS_IMPERIAL_YD);
    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  1609); // 1.0 mi
        t::u8(u,  iap2::RGU_DIST_REM_UNITS, iap2::DU_MILES);
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_MILES);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK_EQ(st.unitSystem(), kombi::USYS_IMPERIAL_YD);
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "1.0");
    CHECK_EQ(v.kombi_unit, kombi::U_MI);

    // UK distances round once in yards and retain their own switch to miles.
    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  140); // 140 m = 153.1 yd -> 150 yd
        t::u8(u,  iap2::RGU_DIST_MAN_UNITS, iap2::DU_YARDS);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "150");
    CHECK_EQ(v.kombi_unit, kombi::U_YD);

    const struct { int metres; const char* text; } uk[] = {
        {301, "0.2"}, {300, "330"}, {250, "270"}, {153, "170"}, {152, "170"}, {115, "130"}, {114, "120"},
        {92, "100"}, {91, "100"}, {87, "100"}, {86, "90"},
        {73, "80"}, {46, "50"}, {37, "40"}, {27, "30"},
        {14, "20"}, {13, "10"}, {9, "10"}, {1, "10"}, {0, "0"}
    };
    for (size_t i = 0; i < sizeof(uk)/sizeof(uk[0]); ++i) {
        feed(st, update(iap2::RS_ROUTE_SET, 0, -1, 0, uk[i].metres, 1));
        CHECK(st.currentView(v));
        CHECK_EQ(v.kombi_unit, uk[i].metres >= 301 ? kombi::U_MI : kombi::U_YD);
        CHECK_STR(v.dist_text, uk[i].text);
        CHECK_EQ(v.dist_m, uk[i].metres);
    }

    // 3. Unknown unit enum value is ignored; DU_KM / DU_M switches back to metric.
    {
        std::vector<uint8_t> u;
        t::u8(u, iap2::RGU_DIST_MAN_UNITS, 99);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK_EQ(st.unitSystem(), kombi::USYS_IMPERIAL_YD);

    {
        std::vector<uint8_t> u;
        t::u32(u, iap2::RGU_DIST_MANEUVER,  1500);
        t::u8(u,  iap2::RGU_DIST_REM_UNITS, iap2::DU_KM);
        feed(st, t::framed(iap2::MSG_RG_UPDATE, u));
    }
    CHECK_EQ(st.unitSystem(), kombi::USYS_METRIC);
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "1.5");
    CHECK_EQ(v.kombi_unit, kombi::U_KM);
    return 0;
}

static std::vector<uint8_t> phoneDistance(int metres, const char* text, int unit, int index) {
    std::vector<uint8_t> p;
    if (metres >= 0) t::u32(p, iap2::RGU_DIST_MANEUVER, (uint32_t)metres);
    if (text) t::str(p, iap2::RGU_DIST_MAN_STR, std::string(text) + '\0');
    if (unit >= 0) t::u8(p, iap2::RGU_DIST_MAN_UNITS, (uint8_t)unit);
    if (index >= 0) t::u16(p, iap2::RGU_MANEUVER_LIST, (uint16_t)index);
    return t::framed(iap2::MSG_RG_UPDATE, p);
}

// US distances repeat the phone's text, so each app keeps its own thresholds and steps.
static void test_us_phone_distance_text() {
    RgiState st;
    CpView v;
    feed(st, update(iap2::RS_ROUTE_SET, "Google Maps", 1, 0, 400, 2));
    feed(st, maneuver(0, IM_RIGHT_TURN, "Main St", 0));
    feed(st, maneuver(1, IM_LEFT_TURN, "Oak Ave", 0));

    const struct { int metres; const char* phone; int du; const char* text; int unit; } cases[] = {
        {152, "0.1",   iap2::DU_MILES, "0.1",  kombi::U_MI},   // Google Maps stays in miles
        {0,   "0",     iap2::DU_FEET,  "0",    kombi::U_FT},   // and counts down to zero
        {300, "0.2",   iap2::DU_MILES, "0.2",  kombi::U_MI},   // Apple Maps above 900 ft
        {260, "800",   iap2::DU_FEET,  "800",  kombi::U_FT},   // 100 ft steps, not 850
        {304, "1,000", iap2::DU_FEET,  "1000", kombi::U_FT},
        {322, "0,2",   iap2::DU_MILES, "0.2",  kombi::U_MI},   // decimal comma
        {152, "",      iap2::DU_FEET,  "500",  kombi::U_FT},   // unusable text: format metres
        {152, "500 ft",iap2::DU_FEET,  "500",  kombi::U_FT},
        {152, "4.5",   iap2::DU_FEET,  "500",  kombi::U_FT},
        {152, "1.2.3", iap2::DU_MILES, "500",  kombi::U_FT},
        {152, 0,       iap2::DU_FEET,  "500",  kombi::U_FT}
    };
    for (size_t i = 0; i < sizeof(cases)/sizeof(cases[0]); ++i) {
        feed(st, phoneDistance(cases[i].metres, cases[i].phone, cases[i].du, 0));
        CHECK(st.currentView(v));
        CHECK_STR(v.dist_text, cases[i].text);
        CHECK_EQ(v.kombi_unit, cases[i].unit);
        CHECK_EQ(v.dist_m, cases[i].metres);
    }

    // Old text never outlives its metres or its maneuver.
    feed(st, phoneDistance(260, "800", iap2::DU_FEET, 0));
    feed(st, phoneDistance(91, 0, -1, 0));
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "300");
    feed(st, phoneDistance(260, "800", iap2::DU_FEET, 0));
    feed(st, phoneDistance(-1, 0, -1, 1));
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "");

    // UK and metric keep their existing formatting.
    feed(st, phoneDistance(304, "330", iap2::DU_YARDS, 1));
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "0.2");
    CHECK_EQ(v.kombi_unit, kombi::U_MI);
    feed(st, phoneDistance(260, "260", iap2::DU_M, 1));
    CHECK(st.currentView(v));
    CHECK_STR(v.dist_text, "250");
    CHECK_EQ(v.kombi_unit, kombi::U_M);
}

static void test_apple_lane_range() {
    RgiState st;
    kombi::Lanes lanes;
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 1096, 2));
    feed(st, maneuver(0, IM_STRAIGHT, "Main Road", 1));
    std::vector<uint8_t> lp, idx, show, hide;
    const int straight[] = {0};
    t::u16(lp, iap2::RGL_INDEX, 3);
    t::laneInfo(lp, 0, 1, straight, 1, 0);
    t::u16(idx, iap2::RGU_LANE_CUR_INDEX, 3);
    t::u8(show, iap2::RGU_LANE_SHOWING, 1);
    t::u8(hide, iap2::RGU_LANE_SHOWING, 0);
    feed(st, t::framed(iap2::MSG_RG_UPDATE, idx));
    feed(st, t::framed(iap2::MSG_RG_LANE, lp));
    CHECK(!st.kombiLanes(lanes)); // no explicit show
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 0, 800, 2));
    CHECK(st.kombiLanes(lanes));
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 0, 1096, 2));
    CHECK(!st.kombiLanes(lanes));
    feed(st, t::framed(iap2::MSG_RG_UPDATE, show));
    CHECK(st.kombiLanes(lanes));
    CHECK_EQ(lanes.size(), 1);
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 0, 1200, 2));
    CHECK(st.kombiLanes(lanes));
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 0, 1201, 2));
    CHECK(!st.kombiLanes(lanes)); // no slack above 1200
    feed(st, update(iap2::RS_ROUTE_SET, "Google Maps", 1, 0, 1096, 2));
    CHECK(!st.kombiLanes(lanes));
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 1096, 2));
    st.setLanesWithinMeters(800);
    CHECK(!st.kombiLanes(lanes));
    st.setLanesWithinMeters(-1);
    CHECK(st.kombiLanes(lanes));
    feed(st, t::framed(iap2::MSG_RG_UPDATE, hide));
    CHECK(st.kombiLanes(lanes)); // brief clear after a visible row
    feed(st, maneuver(1, IM_LEFT_TURN, "B Street", 1));
    feed(st, update(iap2::RS_ROUTE_SET, NULL, -1, 1, 200, 2));
    CHECK(!st.kombiLanes(lanes));
}

static void test_apple_merge_and_start() {
    struct Case { int type; const char *road, *text, *expected; };
    const Case cases[] = {
        {IM_STRAIGHT, "M62", "Merge onto M621", "Merge onto M621"},
        {IM_STRAIGHT, "A642", "Merge onto M62", "Merge onto M62"},
        {IM_STRAIGHT, "M1 N", "Merge onto M62", "Merge onto M62"},
        {IM_STRAIGHT, "M621", "Merge onto M62", "Merge onto M62"},
        {IM_ON_RAMP, NULL, "Merge onto M62", "Merge onto M62"},
        {IM_RIGHT_TURN, NULL, "Turn right into parking lot", "Turn right into parking lot"},
        {IM_LEFT_TURN, NULL, "Turn into parking lot", "Turn into parking lot"},
        {IM_START_ROUTE, "Main Rd", "Start on Main Rd", "Start on Main Rd"},
        {IM_START_ROUTE, NULL, "Start on A1", "Start on A1"},
        {IM_START_ROUTE, "Main Rd", "Start on   ", "Main Rd"},
        {IM_STRAIGHT, "M62", "Merge onto  ", "M62"},
        {IM_STRAIGHT, "A1", "Merge onto M62\n", "A1"},
        {IM_STRAIGHT, "M62", "Continue on M621", "M62"},
        {IM_ENTER_ROUNDABOUT, "A1", "Merge onto M62", "A1"}
    };
    for (unsigned i=0; i<sizeof(cases)/sizeof(cases[0]); ++i) {
        RgiState st;
        feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 370, 1));
        feed(st, maneuver(0, cases[i].type, cases[i].road, 1));
        std::vector<uint8_t> pm;
        t::u16(pm, iap2::RGM_INDEX, 0);
        t::str(pm, iap2::RGM_DESCRIPTION, cases[i].text);
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, pm));
        CpView v;
        CHECK(st.currentView(v));
        CHECK_STR(v.road, cases[i].expected);
        CHECK(!v.road_is_fallback);
        feed(st, update(iap2::RS_ROUTE_SET, "Google Maps", 1, 0, 370, 1));
        CHECK(st.currentView(v));
        CHECK_STR(v.road, cases[i].road ? cases[i].road : "Current Rd");
    }

    // Blank / whitespace-only description with empty after_road falls back to current_road_.
    {
        RgiState st;
        feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 120, 1));
        feed(st, maneuver(0, IM_RIGHT_TURN, NULL, 1));
        std::vector<uint8_t> pm;
        t::u16(pm, iap2::RGM_INDEX, 0);
        t::str(pm, iap2::RGM_DESCRIPTION, "   ");
        feed(st, t::framed(iap2::MSG_RG_MANEUVER, pm));
        CpView v;
        CHECK(st.currentView(v));
        CHECK_STR(v.road, "Current Rd");
        CHECK(v.road_is_fallback);
    }
}

static void test_instruction_labels() {
    RgiState st;
    feed(st, update(iap2::RS_ROUTE_SET, "Apple Maps", 1, 9, 241, 12));
    feed(st, maneuver(9, IM_STRAIGHT, "York Road", 1));
    const char* desc[] = {"Merge onto A64 York Road", "Turn right", "A64 York Road",
                          "NewYork Road", "Merge onto a very long motorway towards York Road", ""};
    for (unsigned i=0; i<sizeof(desc)/sizeof(desc[0]); ++i) {
        std::vector<uint8_t> pm;
        t::u16(pm, iap2::RGM_INDEX, 9);
        t::str(pm, iap2::RGM_DESCRIPTION, desc[i]);
        feed(st,t::framed(iap2::MSG_RG_MANEUVER,pm));
        CpView v;
        CHECK(st.currentView(v));
        CHECK_STR(v.road, (i==0 || i==2) ? desc[i] : "York Road");
        CHECK_EQ(v.kombi_dir, kombi::DIR_STRAIGHT);
        CHECK_EQ(v.dist_m, 241);
    }
    feed(st, maneuver(9, IM_ON_RAMP, "A64", 1));
    std::vector<uint8_t> pm;
    t::u16(pm,iap2::RGM_INDEX,9);
    t::str(pm,iap2::RGM_DESCRIPTION,"A64 to The North");
    feed(st,t::framed(iap2::MSG_RG_MANEUVER,pm));
    CpView v;
    CHECK(st.currentView(v));
    CHECK_STR(v.road, "A64 to The North");
    feed(st,update(iap2::RS_ROUTE_SET,"Google Maps",1,9,220,12));
    CHECK(st.currentView(v));
    CHECK_STR(v.road,"A64");
}

int main() {
    test_apple_lane_range();
    test_apple_merge_and_start();
    test_instruction_labels();
    test_supported_app_draws();
    test_old_waze_fail_clean();
    test_supports_unknown();
    test_loading_state_off();
    test_distance_km();
    test_roundabout_exit_view();
    test_arrival_view();
    test_stop_resets();
    test_nul_strings_and_maneuver_distance_fallback();
    test_lanes_decode_hold_and_distance_gate();
    test_follow_start_marker_and_fallbacks();
    test_auto_unit_detection();
    test_us_phone_distance_text();
    TEST_RETURN();
}
