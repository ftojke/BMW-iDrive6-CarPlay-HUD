// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for G30 High-Guidance (GS 3) protocol codec + 2D renderer (src/hg_kombi.hpp, src/hg_render.hpp).

#include "test_util.hpp"
#include "../src/hg_ipc.h"
#include "../src/hg_kombi.hpp"
#include "../src/hg_render.hpp"

#include <math.h>
#include <string.h>
#include <vector>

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

    // Countdown bar must strictly drain from 100% -> 60% -> 20% -> 0%
    std::vector<uint8_t> inset((size_t)277 * 160 * 4, 0);
    rp.bar_ratio = 1.0f;
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n100 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);

    rp.bar_ratio = 0.60f;
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n60 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);

    rp.bar_ratio = 0.20f;
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n20 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);

    rp.bar_ratio = 0.0f;
    cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
    int n0 = count_amber_bar_pixels(&inset[0], 277, 160, 277 * 4);

    CHECK(n100 > n60);
    CHECK(n60 > n20);
    CHECK(n20 > n0);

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
    test_metadata_encoding();
    test_pip_setup_and_graph_patching();
    test_displaysink_codec();
    test_renderer_backing_and_bar_monotonicity();
    TEST_RETURN();
}
