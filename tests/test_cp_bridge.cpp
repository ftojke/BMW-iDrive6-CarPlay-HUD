// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Tests the C ABI bridge (hook/cp_bridge.*) the way the hook feeds it on the car: decoded control-session
// messages (msgid + params) arrive from the driver's receive seam, and the worker reads cp_bridge_current().
#include "../hook/cp_bridge.h"
#include "../src/iap2_rgi.hpp"
#include "../src/cp_maneuver_map.hpp"
#include "../tests/test_util.hpp"

#include <string.h>
#include <vector>

using namespace cp;

// Build a 0x5201 param block (not framed: the bridge takes params after the msgid, as the driver seam delivers).
static std::vector<uint8_t> upd(int state, const char* src, int supports, int curIndex, int distM) {
    std::vector<uint8_t> p;
    iap2::putTlvU8(p, iap2::RGU_ROUTE_STATE, (uint8_t)state);
    if (src) iap2::putTlv(p, iap2::RGU_SOURCE_NAME, (const uint8_t*)src, strlen(src));
    if (supports >= 0) iap2::putTlvU8(p, iap2::RGU_SOURCE_SUPPORTS, (uint8_t)supports);
    if (curIndex >= 0) { uint8_t b[2] = { (uint8_t)(curIndex >> 8), (uint8_t)curIndex };
                         iap2::putTlv(p, iap2::RGU_MANEUVER_LIST, b, 2); }
    if (distM >= 0) { uint8_t b[4] = { 0,0, (uint8_t)(distM>>8), (uint8_t)distM };
                      iap2::putTlv(p, iap2::RGU_DIST_MANEUVER, b, 4); }
    return p;
}
static std::vector<uint8_t> man(int index, int type, const char* road, int side) {
    std::vector<uint8_t> p;
    uint8_t ib[2] = { (uint8_t)(index >> 8), (uint8_t)index };
    iap2::putTlv(p, iap2::RGM_INDEX, ib, 2);
    iap2::putTlvU8(p, iap2::RGM_TYPE, (uint8_t)type);
    if (road) iap2::putTlv(p, iap2::RGM_AFTER_ROAD, (const uint8_t*)road, strlen(road));
    if (side >= 0) iap2::putTlvU8(p, iap2::RGM_DRIVING_SIDE, (uint8_t)side);
    return p;
}
static int feed(uint16_t id, const std::vector<uint8_t>& p) {
    return cp_bridge_on_message(id, p.empty() ? 0 : &p[0], p.size());
}

static int test_apple_maps_drive() {
    cp_bridge_reset();
    // supported app, guiding, left turn 250 m into Knez Mihailova
    CHECK_EQ(feed(0x5201, upd(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 250)), 1);
    CHECK_EQ(feed(0x5202, man(0, IM_LEFT_TURN, "Knez Mihailova", 0)), 1);
    CHECK(cp_bridge_guidance_on());
    cp_maneuver_t m;
    cp_bridge_current(&m);
    CHECK(m.valid);
    CHECK_EQ(m.direction, kombi::DIR_LEFT);
    CHECK_STR(std::string(m.road), "Knez Mihailova");
    CHECK(m.has_distance);
    CHECK_STR(std::string(m.dist_text), "250");
    CHECK_EQ(m.unit, kombi::U_M);
    return 0;
}

static int test_old_waze_nothing() {
    cp_bridge_reset();
    feed(0x5201, upd(iap2::RS_ROUTE_SET, "Waze", 0, 0, 250));   // supports = 0
    feed(0x5202, man(0, IM_RIGHT_TURN, "Terazije", 0));
    CHECK(!cp_bridge_guidance_on());
    cp_maneuver_t m;
    cp_bridge_current(&m);
    CHECK(!m.valid);
    CHECK(strstr(cp_bridge_describe(), "Waze") != 0);
    return 0;
}

static int test_non_rg_ignored() {
    cp_bridge_reset();
    // a NowPlaying id must be reported as "not route guidance" (0) and must not affect state
    std::vector<uint8_t> p; p.push_back(0); p.push_back(0);
    CHECK_EQ(feed(0x5001, p), 0);
    CHECK(!cp_bridge_guidance_on());
    return 0;
}

static int test_reroute_then_arrive() {
    cp_bridge_reset();
    feed(0x5201, upd(iap2::RS_ROUTE_SET, "Google Maps", 1, 0, 1500));
    feed(0x5202, man(0, IM_RIGHT_TURN, "E-75", 0));
    cp_maneuver_t m; cp_bridge_current(&m);
    CHECK_STR(std::string(m.dist_text), "1.5");
    CHECK_EQ(m.unit, kombi::U_KM);
    // arrival
    feed(0x5201, upd(iap2::RS_ARRIVED, 0, -1, 0, 0));
    feed(0x5202, man(0, IM_ARRIVE_A, "", -1));
    cp_bridge_current(&m);
    CHECK(m.valid);
    CHECK(m.arrival);
    CHECK_EQ(m.direction, kombi::DIR_DESTINATION);
    // stop clears
    feed(0x5203, std::vector<uint8_t>());
    CHECK(!cp_bridge_guidance_on());
    return 0;
}

static int test_roundabout_bridge() {
    cp_bridge_reset();
    feed(0x5201, upd(iap2::RS_ROUTE_SET, "Google Maps", 1, 0, 150));
    std::vector<uint8_t> p = man(0, /*ROUNDABOUT_EXIT_2*/29, "Vojvode Stepe", 0);
    uint16_t a = (uint16_t)(int16_t)(-90);
    uint8_t ab[2] = { (uint8_t)(a >> 8), (uint8_t)(a & 0xFF) };
    iap2::putTlv(p, iap2::RGM_EXIT_ANGLE, ab, 2);
    feed(0x5202, p);
    cp_maneuver_t m;
    cp_bridge_current(&m);
    CHECK(m.valid);
    CHECK_EQ(m.direction, kombi::DIR_ROUNDABOUT_CCW_L);
    CHECK_EQ(m.roundabout_exit, 2);
    CHECK_EQ(m.has_exit_angle, 1);
    CHECK_EQ(m.exit_angle, -90);
    CHECK_STR(std::string(m.road), "Vojvode Stepe");
    CHECK_STR(kombi::formatRoundaboutRoad(std::string(m.road), m.roundabout_exit), "Exit 2 - Vojvode Stepe");
    return 0;
}

static int test_lanes_and_holding_bridge() {
    cp_bridge_reset();
    // 0x5204 lane set 1: 2 lanes (left=take, straight=other)
    std::vector<uint8_t> lp;
    uint8_t idx1[2] = { 0, 1 };
    iap2::putTlv(lp, iap2::RGL_INDEX, idx1, 2);
    {
        std::vector<uint8_t> g0;
        uint8_t pos0[2] = { 0, 0 };
        uint16_t a0 = (uint16_t)(int16_t)(-90);
        uint8_t ab0[2] = { (uint8_t)(a0 >> 8), (uint8_t)(a0 & 0xFF) };
        iap2::putTlv(g0, iap2::RGLI_POSITION, pos0, 2);
        iap2::putTlvU8(g0, iap2::RGLI_STATUS, 2);
        uint8_t choices[] = {0, 0, ab0[0], ab0[1], 0x03, 0xe8};
        iap2::putTlv(g0, iap2::RGLI_ANGLES, choices, sizeof(choices));
        iap2::putTlv(g0, iap2::RGLI_HIGHLIGHT, ab0, 2);
        iap2::putTlv(lp, iap2::RGL_LANE_INFORMATIONS, &g0[0], g0.size());
    }
    {
        std::vector<uint8_t> g1;
        uint8_t pos1[2] = { 0, 1 };
        uint8_t ab1[2] = { 0, 0 };
        uint16_t hl_none = 1000;
        uint8_t hlb[2] = { (uint8_t)(hl_none >> 8), (uint8_t)(hl_none & 0xFF) };
        iap2::putTlv(g1, iap2::RGLI_POSITION, pos1, 2);
        iap2::putTlvU8(g1, iap2::RGLI_STATUS, 0);
        iap2::putTlv(g1, iap2::RGLI_ANGLES, ab1, 2);
        iap2::putTlv(g1, iap2::RGLI_HIGHLIGHT, hlb, 2);
        iap2::putTlv(lp, iap2::RGL_LANE_INFORMATIONS, &g1[0], g1.size());
    }
    CHECK_EQ(feed(0x5204, lp), 1);

    std::vector<uint8_t> u = upd(iap2::RS_ROUTE_SET, "Apple Maps", 1, 0, 400);
    iap2::putTlv(u, iap2::RGU_LANE_CUR_INDEX, idx1, 2);
    iap2::putTlvU8(u, iap2::RGU_LANE_SHOWING, 1);
    feed(0x5201, u);
    feed(0x5202, man(0, IM_LEFT_TURN, "Takovska", 0));

    cp_maneuver_t m;
    cp_bridge_current(&m);
    CHECK(m.valid);
    CHECK_EQ(m.maneuver_index, 0);
    CHECK_EQ(m.road_is_fallback, 0);
    CHECK_EQ(m.lane_count, 2);
    CHECK_EQ(m.lane_kind[0], kombi::LANE_TAKE);
    CHECK_EQ(m.lane_arrow[0], kombi::DIR_LEFT);
    CHECK_EQ(m.lane_extra[0], 1u << kombi::DIR_STRAIGHT);
    CHECK_EQ(m.lane_extra[1], 0);
    CHECK_EQ(m.lane_kind[1], kombi::LANE_OTHER);
    CHECK_EQ(m.lane_arrow[1], kombi::DIR_STRAIGHT);

    // RS_LOADING sets holding=1, route_state=3
    feed(0x5201, upd(iap2::RS_LOADING, 0, -1, -1, -1));
    CHECK(!cp_bridge_guidance_on());
    CHECK_EQ(cp_bridge_guidance_holding(), 1);
    CHECK_EQ(cp_bridge_route_state(), iap2::RS_LOADING);
    return 0;
}

static void test_recorder() {
    static char buf[CP_TRACE_CAP+1];
    const uint8_t data[] = {0,5,0,1,1};
    cp_trace_drain(0,0);
    cp_bridge_on_message(0x5201,data,sizeof(data));
    CHECK_EQ(cp_trace_drain(1,buf),0u);
    cp_bridge_on_message(0x1234,data,sizeof(data));
    cp_bridge_on_message(0x5201,data,sizeof(data));
    cp_maneuver_t m = {};
    cp_trace_output(&m,&m);
    cp_trace_output(&m,&m);
    buf[cp_trace_drain(1,buf)] = 0;
    CHECK(std::string(buf) == "RG 5201 0005000101\nOUT idx=0 dir=0 m=-1 display= unit=0 lanes=0->0\n");
    for (int i=0;i<3000;++i) cp_bridge_on_message(0x5201,data,sizeof(data));
    size_t n = cp_trace_drain(1,buf);
    CHECK(n <= CP_TRACE_CAP);
    CHECK(std::string(buf,n).find("DROP ") != std::string::npos);
    cp_trace_drain(0,0);
    cp_bridge_reset();
}

int main() {
    CHECK(!cp_rg_fresh(1,0,1));
    CHECK(cp_rg_fresh(310,100,1)); // 42 s stationary interval
    CHECK(cp_rg_fresh(400,100,1));
    CHECK(!cp_rg_fresh(401,100,1));
    CHECK(!cp_rg_fresh(251,100,0));
    test_recorder();
    test_apple_maps_drive();
    test_old_waze_nothing();
    test_non_rg_ignored();
    test_reroute_then_arrive();
    test_roundabout_bridge();
    test_lanes_and_holding_bridge();
    TEST_RETURN();
}
