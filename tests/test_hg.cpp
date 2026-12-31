// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for G30 High-Guidance (GS 3) protocol codec + 2D renderer (src/hg_kombi.hpp, src/hg_render.hpp).

#include "test_util.hpp"
#include "../src/hg_ipc.h"
#include "../src/hg_kombi.hpp"
#include "../src/hg_render.hpp"
#include "../src/bmw_route_watch.hpp"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#ifndef _WIN32
#include <unistd.h>
#endif

static void test_native_maneuver_glyph() {
    using namespace cp::kombi;
    for (int d = 1; d <= DIR_FORK_RIGHT; ++d) {
        int expected = d;
        if (d == DIR_HIGHWAY_OUT_L || d == DIR_FORK_LEFT) expected = DIR_HALF_LEFT;
        if (d == DIR_HIGHWAY_OUT_R || d == DIR_FORK_RIGHT) expected = DIR_HALF_RIGHT;
        CHECK_EQ(nativeManeuverGlyph(d), expected);
    }
}

static void test_metadata_encoding() {
    uint8_t row[128];
    memset(row, 0xCC, sizeof(row));

    CHECK(cp::hg::encodeG30MetadataBgra(row, 0x5678u, cp::hg::META_HUD_MAP));
    CHECK_EQ(row[0], 0x56);
    CHECK_EQ(row[1], 0x78);
    CHECK_EQ(row[4], 0);     // plane 0 = HUD
    CHECK_EQ(row[5], 1);     // HUD config
    CHECK_EQ(row[7], 1);
    CHECK_EQ(row[18], 0x0F);
    CHECK_EQ(row[19], 0xA1); // HUD map/PIP tag
    CHECK_EQ(row[83], 0);
    CHECK_EQ(row[84], 0xCC); // untouched past 84 bytes

    CHECK(cp::hg::encodeG30MetadataBgra(row, 0xABCDu, cp::hg::META_CLUSTER_MAP));
    CHECK_EQ(row[0], 0xAB);
    CHECK_EQ(row[1], 0xCD);
    CHECK_EQ(row[4], 1);     // plane 1 = 6WB cluster
    CHECK_EQ(row[5], 0);
    CHECK_EQ(row[7], 1);
    CHECK_EQ(row[18], 0x0F);
    CHECK_EQ(row[19], 0xA2);

    CHECK(!cp::hg::encodeG30MetadataBgra(row, 1u, 99u));
}

static void test_pip_setup_and_graph_patching() {
    std::vector<nbt::kombinav::Frame> setup;
    cp::hg::buildPipSetupFrames(0xC8u, setup);
    CHECK_EQ(setup.size(), 3u);

    // 0x0002 checkResource (9 B)
    CHECK_EQ(setup[0].method, 0x0002);
    CHECK_EQ(setup[0].body.size(), 9u);
    CHECK_EQ(nbt::kombinav::getU32(setup[0].body, 0), 0xC8u);
    CHECK_EQ(nbt::kombinav::getU32(setup[0].body, 4), 0x02000000u);
    CHECK_EQ(setup[0].body[8], 2);

    // 0x0003 setResource (28 B, 800x480, depth 0, packaging 1)
    CHECK_EQ(setup[1].method, 0x0003);
    CHECK_EQ(setup[1].body.size(), 28u);
    CHECK_EQ(nbt::kombinav::getU32(setup[1].body, 17), 0x02000000u);
    CHECK_EQ(cp::hg::getBE16(&setup[1].body[22]), 800);
    CHECK_EQ(cp::hg::getBE16(&setup[1].body[24]), 480);
    CHECK_EQ(setup[1].body[26], 0);
    CHECK_EQ(setup[1].body[27], 1);

    // 0x0004 ric_initialize (4 B)
    CHECK_EQ(setup[2].method, 0x0004);
    CHECK_EQ(setup[2].body.size(), 4u);
    CHECK_EQ(nbt::kombinav::getU32(setup[2].body, 0), 0xC8u);

    // Route position clamping: highway distance 12 km stays clamped below thr[1]=3000m (at 3952+1500=5452)
    double pos_far = cp::hg::computeRoutePositionM(true, 12000, 220);
    CHECK(fabs(pos_far - (3952.0 + 1500.0)) < 1e-6);
    double pos_near = cp::hg::computeRoutePositionM(true, 95, 220);
    CHECK(fabs(pos_near - (3952.0 + 95.0)) < 1e-6);
    double pos_missing = cp::hg::computeRoutePositionM(false, 0, 220);
    CHECK(pos_missing > 3952.0 + 220.0);

    // Full start() graph patching
    nbt::kombinav::Graph g(0xC8u, 255);
    std::vector<nbt::kombinav::Frame> frames;
    CHECK(g.start(cp::kombi::DIR_RIGHT, "Omladinskih brigada", "90", cp::kombi::U_M, frames));
    cp::hg::patchGraphForHg(g, frames, true, 220.0, pos_near, false);

    int seen_07 = 0, seen_22 = 0, seen_11 = 0, seen_21_d47 = 0;
    for (size_t i = 0; i < frames.size(); ++i) {
        const nbt::kombinav::Frame& f = frames[i];
        if (f.method == 0x000B && f.body.size() == 71 && f.body[8] == 7 &&
            nbt::kombinav::modelIndex(f.body) == 0) {
            CHECK_EQ(nbt::kombinav::getU32(f.body, 35), 0x02000000u);
            ++seen_07;
        }
        if (f.method == 0x000A && f.body.size() == 59 && f.body[8] == 34 &&
            nbt::kombinav::modelIndex(f.body) == 0) {
            CHECK(fabs(nbt::kombinav::getF64(&f.body[38]) - 220.0) < 1e-6);
            ++seen_22;
        }
        if (f.method == 0x0009 && f.body.size() >= 30 && f.body[8] == 17 &&
            nbt::kombinav::getF64(&f.body[22]) > 0.0) {
            CHECK(fabs(nbt::kombinav::getF64(&f.body[22]) - pos_near) < 1e-6);
            ++seen_11;
        }
        if (f.method == 0x0009 && f.body.size() >= 55 && f.body[8] == 33 && f.body[30] == 2 &&
            nbt::kombinav::getF64(&f.body[47]) > 0.0) {
            CHECK(fabs(nbt::kombinav::getF64(&f.body[47]) - pos_near * 10.0) < 1e-4);
            ++seen_21_d47;
        }
    }
    CHECK_EQ(seen_07, 1);
    CHECK_EQ(seen_22, 2);
    CHECK_EQ(seen_11, 2);
    CHECK_EQ(seen_21_d47, 1);

    // Distance update sequence: 0x11 -> 0x21 -> 0x1D -> 0x0004
    std::vector<nbt::kombinav::Frame> df;
    CHECK(cp::hg::buildDistanceUpdateFrames(g, "80", cp::kombi::U_M, 3952.0 + 80.0, df));
    CHECK_EQ(df.size(), 4u);
    CHECK_EQ(df[0].method, 0x0009);
    CHECK_EQ(df[0].body[8], 17);
    CHECK_EQ(df[1].method, 0x0009);
    CHECK_EQ(df[1].body[8], 33);
    CHECK_EQ(df[2].method, 0x000A);
    CHECK_EQ(df[2].body[8], 29);
    CHECK_EQ(df[2].body[22], 255); // native bar hidden so no double-bar overlap
    CHECK_EQ(df[3].method, 0x0004);
    CHECK_EQ(df[3].body.size(), 4u);

    // Detach restores 0xFFFFFFFF + 0x0004
    std::vector<nbt::kombinav::Frame> det;
    cp::hg::buildPipDetachFrames(0xC8u, det);
    CHECK_EQ(det.size(), 2u);
    CHECK_EQ(det[0].method, 0x000B);
    CHECK_EQ(nbt::kombinav::getU32(det[0].body, 35), 0xFFFFFFFFu);
    CHECK_EQ(det[1].method, 0x0004);

    // Surgical GS 2 <-> GS 3 toggle frames in factory order (0x22 -> 0x07 -> 0x11 -> 0x21 -> 0x1D -> 0x0004)
    std::vector<nbt::kombinav::Frame> tog;
    CHECK(cp::hg::buildPipToggleUpdateFrames(g, true, 280.0, "210", cp::kombi::U_M, 3952.0 + 210.0, tog));
    CHECK_EQ(tog.size(), 6u);
    CHECK_EQ(tog[0].method, 0x000A);
    CHECK(fabs(nbt::kombinav::getF64(&tog[0].body[38]) - 280.0) < 1e-6);
    CHECK_EQ(tog[1].method, 0x000B);
    CHECK_EQ(nbt::kombinav::getU32(tog[1].body, 35), 0x02000000u);
    CHECK_EQ(tog.back().method, 0x0004);

    // In-place maneuver() with append_pos_tail=true inserts 0x11 BEFORE first 0x0004 and ends with 0x0004
    std::vector<nbt::kombinav::Frame> mf;
    CHECK(g.maneuver(cp::kombi::DIR_RIGHT, "Bulevar Zorana Djindjica", "350", cp::kombi::U_M, mf));
    cp::hg::patchGraphForHg(g, mf, false, 280.0, 3952.0 + 380.0, true);
    CHECK_EQ(mf.back().method, 0x0004);
    bool saw_pos_before_commit = false;
    for (size_t i = 0; i < mf.size(); ++i) {
        if (mf[i].method == 0x0009 && mf[i].body.size() >= 30 && mf[i].body[8] == 17) {
            CHECK(fabs(nbt::kombinav::getF64(&mf[i].body[22]) - (3952.0 + 380.0)) < 1e-6);
            saw_pos_before_commit = true;
        }
        if (mf[i].method == 0x0004) break;
    }
    CHECK(saw_pos_before_commit);

    // With 0x1B lanes attached: patchGraphForHg widens lane section to [3952.0, 5552.0] so
    // route_pos_m at 750 m (4702.0) and 150 m (4102.0) both lie strictly inside [d0 - d2, d0].
    nbt::kombinav::KombiLanes kl;
    kl.push_back(nbt::kombinav::KombiLane(cp::kombi::LANE_TAKE,  cp::kombi::DIR_LEFT));
    kl.push_back(nbt::kombinav::KombiLane(cp::kombi::LANE_OTHER, cp::kombi::DIR_STRAIGHT));
    std::vector<nbt::kombinav::Frame> lframes;
    double pos_750 = cp::hg::computeRoutePositionM(true, 750, 220);
    CHECK(g.start(cp::kombi::DIR_LEFT, "Jurija Gagarina", "750", cp::kombi::U_M, lframes, &kl));
    cp::hg::patchGraphForHg(g, lframes, true, 220.0, pos_750, false);
    int seen_1b = 0;
    for (size_t i = 0; i < lframes.size(); ++i) {
        const nbt::kombinav::Frame& f = lframes[i];
        if (f.method == 0x0010 && f.body.size() >= 42 && f.body[8] == 0x1B) {
            size_t tail = f.body.size() - 25;
            double d0 = nbt::kombinav::getF64(&f.body[tail + 0]);
            double d1 = nbt::kombinav::getF64(&f.body[tail + 8]);
            double d2 = nbt::kombinav::getF64(&f.body[tail + 16]);
            CHECK(fabs(d0 - d1) < 1e-6);
            CHECK(fabs((d0 - d2) - 3952.0) < 1e-6);
            CHECK(pos_750 >= (d0 - d2) && pos_750 <= d0);
            double pos_1200 = cp::hg::computeRoutePositionM(true, 1200, 220);
            CHECK(pos_1200 >= (d0 - d2) && pos_1200 <= d0);
            CHECK(pos_near >= (d0 - d2) && pos_near <= d0);
            ++seen_1b;
        }
    }
    CHECK_EQ(seen_1b, 2);
}

static void test_pip_lanes() {
    using namespace cp::kombi;
    cp::hg::RenderParams p;
    p.direction = DIR_RIGHT;
    p.lanes.push_back(Lane(LANE_OTHER, DIR_STRAIGHT));
    CHECK(!cp::hg::canDrawLanes(p.lanes));
    p.lanes.push_back(Lane(LANE_TAKE, DIR_RIGHT, 1u << DIR_STRAIGHT));
    CHECK(cp::hg::canDrawLanes(p.lanes));
    std::vector<uint8_t> buf(277*160*4);
    cp::hg::renderInsetBgra(&buf[0],277,160,277*4,p);
    // Second cell centered at x=120. Grey straight, white right and stem.
    CHECK_EQ(buf[(121*277+120)*4],140);
    CHECK_EQ(buf[(129*277+126)*4],255);
    CHECK_EQ(buf[(143*277+120)*4],255);
    CHECK_EQ(buf[(143*277+86)*4],140);
    CHECK_EQ(buf[(150*277+120)*4],0);
    p.lanes[1] = Lane(LANE_TAKE,DIR_STRAIGHT,1u << DIR_HALF_LEFT);
    cp::hg::renderInsetBgra(&buf[0],277,160,277*4,p);
    CHECK_EQ(buf[(124*277+120)*4],255);
    CHECK_EQ(buf[(126*277+114)*4],140);
    p.lanes.push_back(Lane(LANE_OTHER,DIR_UTURN_LEFT));
    CHECK(!cp::hg::canDrawLanes(p.lanes));
    // Native BMW arrows must leave the full-size maneuver untouched in GS3.
    p.lanes.clear();
    std::vector<uint8_t> plain(buf.size());
    cp::hg::renderInsetBgra(&plain[0],277,160,277*4,p);
    for (size_t n=4; n<=8; n+=2) {
        p.lanes.assign(n,Lane(LANE_OTHER,DIR_HALF_RIGHT));
        p.lanes[1] = Lane(LANE_TAKE, DIR_LEFT);
        CHECK(!cp::hg::canDrawLanes(p.lanes));
        cp::hg::renderInsetBgra(&buf[0],277,160,277*4,p);
        CHECK(buf == plain);
    }
    p.lanes[1] = Lane(LANE_TAKE,DIR_LEFT,1u << DIR_LEFT);
    CHECK(!cp::hg::canDrawLanes(p.lanes)); // duplicate direction
    p.lanes[1] = Lane(LANE_TAKE,DIR_LEFT,1u << DIR_HALF_LEFT);
    CHECK(!cp::hg::canDrawLanes(p.lanes)); // overlapping branches
    p.lanes[1] = Lane(LANE_TAKE,DIR_LEFT,1u << DIR_STRAIGHT);
    CHECK(cp::hg::canDrawLanes(p.lanes));
    p.lanes.push_back(Lane(LANE_OTHER,DIR_STRAIGHT));
    CHECK(!cp::hg::canDrawLanes(p.lanes));
}

static void test_lane_refresh() {
    cp::hg::LaneRefresh refresh;
    CHECK(!refresh.due(false, 2000));
    refresh.graphSent(true);
    CHECK(refresh.due(true, 120));   // first tick with unchanged distance
    CHECK(refresh.due(true, 240));   // retry if the previous send failed
    refresh.positionSent();
    CHECK(!refresh.due(true, 120));
    CHECK(!refresh.due(true, 249));
    CHECK(refresh.due(true, 250));
    refresh.graphSent(true);         // GS 2 -> GS 3 with lanes still visible
    CHECK(refresh.due(true, 120));
    refresh.graphSent(false);
    CHECK(!refresh.due(false, 120));
    CHECK(!refresh.due(false, 1200));
}

static void test_bmw_route_watch() {
    cp::BmwRouteWatch w;
    w.reset(1000, 2000); // stream opened at t=1000 ms, settle window 2000 ms

    // Backlog lines (< 3000 ms) must be ignored even if they mention an old factory route.
    w.onLine("NavNBTEvoController: RouteGuidanceStarted", 1200);
    w.onLine("MapViewer: NaviRouteVisibleInMap sourceHandle = 4", 1500);
    CHECK(!w.active());

    // Live factory route starts long after backlog (including when backlog was empty).
    w.onLine("NavNBTEvoController: RouteGuidanceStarted", 25000);
    CHECK(w.active());

    // Active route handle = 12; old preview route 4 disabled ~1 s later must NOT end the yield!
    w.onLine("MapViewer: NaviRouteVisibleInMap sourceHandle = 12", 25200);
    CHECK_STR(w.routeId(), "12");
    w.onLine("MapViewer: disable route: routeId 4", 26000);
    CHECK(w.active());
    // Prefix mismatch (routeId 120 vs 12) must NOT end the yield either.
    w.onLine("MapViewer: disable route: routeId 120", 26500);
    CHECK(w.active());

    // Matching routeId 12 ends factory route yield cleanly.
    w.onLine("MapViewer: disable route: routeId 12", 40000);
    CHECK(!w.active());

    // Explicit release when a new CarPlay route starts while BMW nav is guiding.
    w.onLine("NavNBTEvoController: RouteGuidanceStarted", 50000);
    CHECK(w.active());
    w.release();
    CHECK(!w.active());

#ifndef _WIN32
    // Stream reader (`BmwSlogReader`) chunked line assembly via NBT_SLOG_FILE.
    const char* tmp_slog = "/dev/shmem/cphud_test_slog.txt";
    FILE* f = fopen(tmp_slog, "wb");
    if (!f) {
        tmp_slog = "/tmp/cphud_test_slog.txt";
        f = fopen(tmp_slog, "wb");
    }
    CHECK(f != 0);
    if (f) {
        fputs("some unrelated log line\n"
              "NavNBTEvoController: RouteGuidanceStarted\r\n"
              "MapViewer: NaviRouteVisibleInMap sourceHandle = 99\n"
              "MapViewer: disable route: routeId 5\n", f);
        fclose(f);
    }
    setenv("NBT_SLOG_FILE", tmp_slog, 1);
    cp::BmwSlogReader sr;
    sr.init(0, 0); // 0 ms settle so immediate test lines are live
    sr.poll(1000);
    CHECK(sr.active());
    sr.stop();
    CHECK(!sr.active());
    unsetenv("NBT_SLOG_FILE");
    unlink(tmp_slog);
#endif
}

static void test_displaysink_codec() {
    uint8_t sd[56];
    uint16_t sess = 1;
    bool reboot = true;
    const uint8_t ip[4] = {160, 48, 199, 120};
    cp::hg::encodeDisplaySinkSdSubscribe(sd, sess, reboot, ip, 51234, 30);
    CHECK_EQ(sess, 2);
    CHECK(reboot);
    CHECK_EQ(sd[0], 0xFF);
    CHECK_EQ(sd[1], 0xFF);
    CHECK_EQ(sd[2], 0x81);
    CHECK_EQ(sd[3], 0x00);
    CHECK_EQ(sd[16], 0xC0); // reboot + unicast
    CHECK_EQ(sd[24], 0x06); // SubscribeEventgroup
    CHECK_EQ(sd[28], 0xB0);
    CHECK_EQ(sd[29], 0x09);
    CHECK_EQ(sd[35], 30);
    CHECK_EQ(sd[48], 160);
    CHECK_EQ(sd[49], 48);
    CHECK_EQ(sd[50], 199);
    CHECK_EQ(sd[51], 120);
    CHECK_EQ(sd[53], 6);    // TCP
    CHECK_EQ(cp::hg::getBE16(sd + 54), 51234);

    uint8_t notif[29];
    memset(notif, 0, sizeof(notif));
    cp::hg::putBE32(notif, 0xB0098001u);
    cp::hg::putBE32(notif + 4, 21u);
    notif[12] = 1; notif[13] = 1; notif[14] = 2; notif[15] = 0;
    cp::hg::putBE16(notif + 24, 277);
    cp::hg::putBE16(notif + 26, 160);
    notif[28] = 0;

    cp::hg::SinkInfo si;
    CHECK(cp::hg::parseDisplaySinkNotification(notif, sizeof(notif), si));
    CHECK_EQ(si.kind, cp::hg::SINK_HUD);
    CHECK_EQ(si.width, 277);
    CHECK_EQ(si.height, 160);
    CHECK_EQ(si.selection, 0);

    cp::hg::putBE16(notif + 24, 620);
    cp::hg::putBE16(notif + 26, 313);
    notif[28] = 1;
    CHECK(cp::hg::parseDisplaySinkNotification(notif, sizeof(notif), si));
    CHECK_EQ(si.kind, cp::hg::SINK_CLUSTER);

    notif[28] = 9; // invalid selection
    CHECK(!cp::hg::parseDisplaySinkNotification(notif, sizeof(notif), si));

    uint8_t comp[18];
    cp::hg::encodeDisplaySinkCompletion(comp, 0);
    CHECK_EQ(cp::hg::getBE32(comp), 0xB0090001u);
    CHECK_EQ(comp[14], 1);
    CHECK_EQ(comp[16], 0);
}

static int count_amber_bar_pixels(const uint8_t* inset, int w, int h, int stride) {
    int count = 0;
    for (int y = 14; y < h - 12; ++y) {
        const uint8_t* row = inset + (size_t)y * (size_t)stride;
        for (int x = 232; x < 247 && x < w; ++x) {
            uint8_t b = row[x * 4 + 0];
            uint8_t g = row[x * 4 + 1];
            uint8_t r = row[x * 4 + 2];
            if (r > 200 && g > 80 && b < 140) ++count;
        }
    }
    return count;
}

static int count_bright_maneuver_pixels(const uint8_t* inset, int w, int h, int stride) {
    int count = 0;
    int x_max = (w * 215) / 277;
    for (int y = 6; y < h - 6; ++y) {
        const uint8_t* row = inset + (size_t)y * (size_t)stride;
        for (int x = 10; x < x_max && x < w; ++x) {
            uint8_t b = row[x * 4 + 0];
            uint8_t g = row[x * 4 + 1];
            uint8_t r = row[x * 4 + 2];
            if (r > 210 && g > 160 && (b > 200 || r > 235)) ++count;
        }
    }
    return count;
}

static void test_renderer_backing_and_bar_monotonicity() {
    const int bw = 800, bh = 480, stride = bw * 4;
    std::vector<uint8_t> backing((size_t)bw * bh * 4, 0x77);

    cp::hg::RenderParams rp;
    rp.direction = cp::kombi::DIR_RIGHT;
    rp.bar_ratio = 1.0f;
    CHECK(cp::hg::renderBackingFrameBgra(&backing[0], bw, bh, stride, 0x5680u,
                                         cp::hg::META_HUD_MAP, 277, 160, rp, false));
    // Row 0 metadata + zero tail
    CHECK_EQ(backing[0], 0x56);
    CHECK_EQ(backing[1], 0x80);
    CHECK_EQ(backing[19], 0xA1);
    for (int i = 84; i < bw * 4; ++i) {
        if (backing[i] != 0) { CHECK_EQ(backing[i], 0); break; }
    }
    // Active inset [0..276] x [1..160] has opaque alpha=255; outside has 0
    const uint8_t* row1 = &backing[(size_t)1 * stride];
    CHECK_EQ(row1[0 * 4 + 3], 255);
    CHECK_EQ(row1[276 * 4 + 3], 255);
    CHECK_EQ(row1[277 * 4 + 3], 0);
    CHECK_EQ(backing[(size_t)161 * stride + 3], 0);

    // The amber segment stays at the top and drains upwards as the distance falls.
    std::vector<uint8_t> inset((size_t)277 * 160 * 4, 0);
    CHECK(cp::hg::turnBarFill(260, 220) == 1.0f);
    CHECK(cp::hg::turnBarFill(150, 300) == 0.5f);
    CHECK(cp::hg::turnBarFill(-1, 220) == 0.0f);
    CHECK(cp::hg::turnBarFill(0, 0) == 0.0f);
    cp::hg::TurnBar bar;
    CHECK(bar.update(1.0f, 0, false) == 1.0f);
    CHECK(bar.update(0.5f, 100, true) == 1.0f);
    CHECK(bar.moving(160));
    CHECK(bar.update(0.5f, 250, true) == 0.75f);
    CHECK(bar.update(0.5f, 400, true) == 0.5f);
    CHECK(!bar.moving(400));
    CHECK(bar.update(0.5f, 5000, true) == 0.5f);
    CHECK(bar.update(0.8f, 5100, true) == 0.8f);
    CHECK(bar.update(0.2f, 5200, false) == 0.2f);
    rp.bar_ratio = cp::hg::turnBarFill(220, 220);
    CHECK(rp.bar_ratio == 1.0f);
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n100 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);
    CHECK(inset[(133 * 277 + 239) * 4 + 2] < 100);
    CHECK(inset[(90 * 277 + 239) * 4 + 2] > 200);

    rp.bar_ratio = cp::hg::turnBarFill(176, 220);
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n80 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);
    CHECK(inset[(90 * 277 + 239) * 4 + 2] < 100);
    CHECK(inset[(73 * 277 + 239) * 4 + 2] > 200);

    rp.bar_ratio = cp::hg::turnBarFill(88, 220);
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n40 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);
    CHECK(inset[(73 * 277 + 239) * 4 + 2] < 100);
    CHECK(inset[(33 * 277 + 239) * 4 + 2] > 200);

    rp.bar_ratio = bar.update(cp::hg::turnBarFill(0, 220), 5300, true);
    CHECK(rp.bar_ratio == 0.0f);
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n0 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);
    CHECK(inset[(33 * 277 + 239) * 4 + 2] < 100);

    CHECK(n100 > n80);
    CHECK(n80 > n40);
    CHECK(n40 > n0);
    for (int d = 30; d >= 1; --d) {
        rp.bar_ratio = cp::hg::turnBarFill(d, 220);
        cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
        CHECK(count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4) > n0);
    }
    rp.direction = cp::kombi::DIR_ROUNDABOUT_CCW;
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    CHECK(inset[(40 * 277 + 111) * 4 + 2] < 100);
    CHECK(inset[(82 * 277 + 137) * 4 + 2] > 200);
    rp.has_exit_angle = true;
    rp.exit_angle = 0;
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    CHECK(inset[(40 * 277 + 111) * 4 + 2] > 200);
    rp.has_exit_angle = false;

    // 180-deg roundabout U-turn drops exit shaft straight vertically down beside the entry stem.
    {
        cp::hg::RenderParams up;
        up.direction = cp::kombi::DIR_ROUNDABOUT_CCW_UTURN;
        up.roundabout_exit = 4;
        up.bar_ratio = 0.5f;
        cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, up);
        // Right entry stem (~x=122) and left vertical exit shaft (~x=100) both bright at y=118, dark gap at x=111
        CHECK(inset[(118 * 277 + 122) * 4 + 2] > 200);
        CHECK(inset[(118 * 277 + 100) * 4 + 2] > 200);
        CHECK(inset[(118 * 277 + 111) * 4 + 2] < 80);
    }

    // Arrival renders a checkered finish flag (alternating bright white and dark cells).
    {
        cp::hg::RenderParams dp;
        dp.direction = cp::kombi::DIR_DESTINATION;
        dp.arrival = true;
        dp.bar_ratio = 0.2f;
        cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, dp);
        // Cell (0,0) around (96, 50) is bright white; adjacent cell (0,1) around (110, 50) is dark
        CHECK(inset[(50 * 277 + 96) * 4 + 2] > 220);
        CHECK(inset[(50 * 277 + 110) * 4 + 2] < 90);
        CHECK(inset[(50 * 277 + 125) * 4 + 2] > 220);
    }

    // All maneuver families draw crisp non-empty shapes
    const int dirs[] = {
        cp::kombi::DIR_STRAIGHT, cp::kombi::DIR_LEFT, cp::kombi::DIR_RIGHT,
        cp::kombi::DIR_HALF_LEFT, cp::kombi::DIR_HALF_RIGHT,
        cp::kombi::DIR_TIGHT_LEFT, cp::kombi::DIR_TIGHT_RIGHT,
        cp::kombi::DIR_UTURN_LEFT, cp::kombi::DIR_UTURN_RIGHT,
        cp::kombi::DIR_FORK_LEFT, cp::kombi::DIR_FORK_RIGHT,
        cp::kombi::DIR_HIGHWAY_OUT_L, cp::kombi::DIR_HIGHWAY_OUT_R,
        cp::kombi::DIR_HIGHWAY_IN_R, cp::kombi::DIR_ROUNDABOUT_CCW_STR,
        cp::kombi::DIR_ROUNDABOUT_CW, cp::kombi::DIR_DESTINATION
    };
    for (size_t i = 0; i < sizeof(dirs) / sizeof(dirs[0]); ++i) {
        cp::hg::RenderParams p;
        p.direction = dirs[i];
        p.roundabout_exit = (dirs[i] >= cp::kombi::DIR_ROUNDABOUT_CW &&
                             dirs[i] <= cp::kombi::DIR_ROUNDABOUT_CCW_HL) ? 2 : 0;
        p.bar_ratio = 0.5f;
        cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, p);
        int mp = count_bright_maneuver_pixels(&inset[0], 277, 160, 277 * 4);
        CHECK(mp > 250);
    }

    // Cluster 620x313 scaling check
    std::vector<uint8_t> cl_inset((size_t)620 * 313 * 4, 0);
    rp.direction = cp::kombi::DIR_ROUNDABOUT_CCW_R;
    rp.roundabout_exit = 1;
    rp.bar_ratio = 0.75f;
    cp::hg::renderInsetBgra(&cl_inset[0], 620, 313, 620 * 4, rp);
    CHECK(count_bright_maneuver_pixels(&cl_inset[0], 620, 313, 620 * 4) > 800);
}

int main() {
    test_native_maneuver_glyph();
    test_metadata_encoding();
    test_pip_setup_and_graph_patching();
    test_pip_lanes();
    test_lane_refresh();
    test_bmw_route_watch();
    test_displaysink_codec();
    test_renderer_backing_and_bar_monotonicity();
    TEST_RETURN();
}
