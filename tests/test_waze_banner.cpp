// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// Host unit tests for src/waze_banner.hpp:
//   1. Synthetic icon geometry (straight, slight L/R, fork L/R, left, right, sharp L/R,
//      U-turn L/R, roundabouts 0/45/90/-90/180 deg, checkered arrival flag)
//   2. Distance parsing (metric/imperial, comma & dot decimals, OCR repair, garbage rejection)
//   3. Temporal filter (WazeTracker: Debounce(2), immediate distance updates, StreetHold, CardHold)
//   4. Non-Waze / blank frame rejection (zero false positives)
//   5. Real live BMW G30 captures (p0/waze_captures/shot1.ppm & shot2.ppm) when present on disk!

#include "test_util.hpp"
#include "../src/waze_banner.hpp"
#include "../src/waze_ipc.h"

#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>

using namespace cp::waze;
using namespace cp::kombi;

// ---- Tiny synthetic canvas for icon testing ----
struct Canvas {
    int w, h;
    std::vector<uint8_t> rgb;
    Canvas(int W, int H, uint8_t bg = 0) : w(W), h(H), rgb((size_t)(W * H * 3), bg) {}

    void setPx(int x, int y, uint8_t r, uint8_t g, uint8_t b) {
        if (x < 0 || x >= w || y < 0 || y >= h) return;
        size_t i = ((size_t)y * (size_t)w + (size_t)x) * 3;
        rgb[i] = r; rgb[i + 1] = g; rgb[i + 2] = b;
    }

    void fillDisk(float cx, float cy, float rad, uint8_t v) {
        int x0 = (int)floorf(cx - rad - 1), x1 = (int)ceilf(cx + rad + 1);
        int y0 = (int)floorf(cy - rad - 1), y1 = (int)ceilf(cy + rad + 1);
        for (int y = y0; y <= y1; ++y)
            for (int x = x0; x <= x1; ++x)
                if ((x - cx) * (x - cx) + (y - cy) * (y - cy) <= rad * rad)
                    setPx(x, y, v, v, v);
    }

    void drawThickLine(float x0, float y0, float x1, float y1, float rad, uint8_t v) {
        float dx = x1 - x0, dy = y1 - y0;
        int steps = (int)(sqrtf(dx * dx + dy * dy) * 2.0f) + 1;
        for (int i = 0; i <= steps; ++i) {
            float t = (float)i / (float)steps;
            fillDisk(x0 + dx * t, y0 + dy * t, rad, v);
        }
    }

    void drawArrowHead(float tip_x, float tip_y, float dir_deg, float size, uint8_t v) {
        // dir_deg: 0 = up, +90 = right, -90 = left, 180 = down
        float rad = dir_deg * 3.1415926f / 180.0f;
        float fx = sinf(rad), fy = -cosf(rad);
        float px = -fy, py = fx;
        for (float d = 0.0f; d <= size; d += 0.5f) {
            float half_w = d * 0.85f;
            float bx = tip_x - fx * d, by = tip_y - fy * d;
            for (float s = -half_w; s <= half_w; s += 0.5f) {
                setPx((int)(bx + px * s + 0.5f), (int)(by + py * s + 0.5f), v, v, v);
            }
        }
    }

    void drawRing(float cx, float cy, float r_in, float r_out, uint8_t v) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
                if (d >= r_in && d <= r_out) setPx(x, y, v, v, v);
            }
        }
    }

    FrameView view() const { return FrameView(&rgb[0], w, h, w * 3, FMT_RGB); }
};

static int classifySynthetic(const Canvas& c, int* rb_exit = 0, bool* arrival = 0) {
    int dir = -1, rbx = 0;
    bool arr = false;
    float ang = 0.0f;
    bool ok = detail::classifyIcon(c.view(), 0, 0, c.w, c.h, true, 0, dir, rbx, arr, ang);
    CHECK(ok);
    if (rb_exit) *rb_exit = rbx;
    if (arrival) *arrival = arr;
    return dir;
}

static void testSyntheticIcons() {
    // 1. Straight arrow (0 deg)
    {
        Canvas c(84, 88);
        c.drawThickLine(42, 74, 42, 22, 3.0f, 255);
        c.drawArrowHead(42, 12, 0.0f, 14.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_STRAIGHT);
    }
    // 2. Turn RIGHT (+90 deg)
    {
        Canvas c(84, 88);
        c.drawThickLine(26, 74, 26, 36, 3.0f, 255);
        c.drawThickLine(26, 36, 56, 36, 3.0f, 255);
        c.drawArrowHead(68, 36, 90.0f, 14.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_RIGHT);

        // Four disconnected bright flakes used to outvote the entire arrow
        // and produce a checkered destination flag (issue #9).
        c.fillDisk(10, 14, 3, 230);
        c.fillDisk(48, 12, 3, 230);
        c.fillDisk(10, 58, 3, 230);
        c.fillDisk(61, 68, 3, 230);
        bool arrival = true;
        CHECK_EQ(classifySynthetic(c, 0, &arrival), DIR_RIGHT);
        CHECK(!arrival);
    }
    // 3. Turn LEFT (-90 deg)
    {
        Canvas c(84, 88);
        c.drawThickLine(58, 74, 58, 36, 3.0f, 255);
        c.drawThickLine(58, 36, 28, 36, 3.0f, 255);
        c.drawArrowHead(16, 36, -90.0f, 14.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_LEFT);
    }
    // 4. Slight RIGHT (+45 deg) without dimmed branch -> DIR_HALF_RIGHT
    {
        Canvas c(84, 88);
        c.drawThickLine(32, 74, 32, 46, 3.0f, 255);
        c.drawThickLine(32, 46, 54, 24, 3.0f, 255);
        c.drawArrowHead(62, 16, 45.0f, 13.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_HALF_RIGHT);
    }
    // 5. Fork RIGHT (+45 deg) WITH dimmed left branch -> DIR_FORK_RIGHT
    {
        Canvas c(84, 88);
        c.drawThickLine(42, 48, 22, 22, 3.0f, 70); // dimmed inactive left branch
        c.drawThickLine(42, 74, 42, 46, 3.0f, 255);
        c.drawThickLine(42, 46, 62, 24, 3.0f, 255);
        c.drawArrowHead(70, 16, 45.0f, 13.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_FORK_RIGHT);
    }
    // 6. Sharp LEFT (-135 deg)
    {
        Canvas c(84, 88);
        c.drawThickLine(56, 74, 56, 24, 3.0f, 255);
        c.drawThickLine(56, 24, 30, 50, 3.0f, 255);
        c.drawArrowHead(22, 58, -135.0f, 13.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_TIGHT_LEFT);
    }
    // 7. U-turn LEFT (stem on right, downward arrowhead on left)
    {
        Canvas c(84, 88);
        c.drawThickLine(56, 74, 56, 28, 3.0f, 255);
        for (int a = 0; a <= 180; a += 5) {
            float rad = (float)a * 3.1415926f / 180.0f;
            c.fillDisk(41.0f + 15.0f * cosf(rad), 28.0f - 14.0f * sinf(rad), 3.0f, 255);
        }
        c.drawThickLine(26, 28, 26, 62, 3.0f, 255);
        c.drawArrowHead(26, 74, 180.0f, 13.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_UTURN_LEFT);
    }
    // 8. U-turn RIGHT (stem on left, downward arrowhead on right)
    {
        Canvas c(84, 88);
        c.drawThickLine(26, 74, 26, 28, 3.0f, 255);
        for (int a = 0; a <= 180; a += 5) {
            float rad = (float)a * 3.1415926f / 180.0f;
            c.fillDisk(41.0f - 15.0f * cosf(rad), 28.0f - 14.0f * sinf(rad), 3.0f, 255);
        }
        c.drawThickLine(56, 28, 56, 62, 3.0f, 255);
        c.drawArrowHead(56, 74, 180.0f, 13.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_UTURN_RIGHT);
    }
    // Compact downward exits on top of or beside the entry stem (#12).
    for (int offset = 0; offset <= 4; offset += 4) {
        for (int size = 0; size <= 6; size += 2) {
            Canvas c(84,88);
            c.drawRing(42,48,12,18,255);
            c.drawThickLine(42+offset/2,64,42+offset/2,80,2.5f,255);
            if (size) {
                c.drawThickLine(42-offset,61,42-offset,79,2.5f,255);
                c.drawArrowHead(42-offset,84,180,size,255);
            }
            CHECK_EQ(classifySynthetic(c), size >= 4 ? DIR_ROUNDABOUT_CCW_UTURN : DIR_ROUNDABOUT_CCW);
        }
    }
    // 9. Roundabout straight (0 deg)
    {
        Canvas c(84, 88);
        c.drawRing(42, 48, 12.0f, 18.0f, 255);
        c.drawThickLine(42, 66, 42, 80, 2.5f, 255); // bottom entry stem
        c.drawThickLine(42, 30, 42, 16, 2.5f, 255); // top exit stem
        c.drawArrowHead(42, 8, 0.0f, 11.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_ROUNDABOUT_CCW_STR);
    }
    // 10. Roundabout right (+90 deg)
    {
        Canvas c(84, 88);
        c.drawRing(38, 48, 12.0f, 18.0f, 255);
        c.drawThickLine(38, 66, 38, 80, 2.5f, 255);
        c.drawThickLine(56, 48, 68, 48, 2.5f, 255);
        c.drawArrowHead(78, 48, 90.0f, 11.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_ROUNDABOUT_CCW_R);
    }
    // 11. Roundabout left (-90 deg)
    {
        Canvas c(84, 88);
        c.drawRing(46, 48, 12.0f, 18.0f, 255);
        c.drawThickLine(46, 66, 46, 80, 2.5f, 255);
        c.drawThickLine(28, 48, 16, 48, 2.5f, 255);
        c.drawArrowHead(6, 48, -90.0f, 11.0f, 255);
        CHECK_EQ(classifySynthetic(c), DIR_ROUNDABOUT_CCW_L);
    }
    // 11b. Waze gradient roundabout ring with centered exit number (no protruding arrow)
    {
        Canvas c(84, 88);
        // Draw a 360-deg ring whose top-left & bottom-right arcs fade to dim grey (65),
        // while bright arcs are 245, plus a bright '4' centered inside the ring.
        for (int y = 0; y < 88; ++y) {
            for (int x = 0; x < 84; ++x) {
                float dx = (float)(x - 42), dy = (float)(y - 44);
                float r = sqrtf(dx * dx + dy * dy);
                if (r >= 16.0f && r <= 23.0f) {
                    float a = atan2f(dy, dx);
                    uint8_t v = (sinf(a * 2.0f) > 0.0f) ? 245 : 65;
                    c.setPx(x, y, v, v, v);
                }
            }
        }
        // Bright '4' inside the hole (x=37..47, y=36..52)
        c.drawThickLine(44, 37, 44, 51, 1.3f, 255);
        c.drawThickLine(44, 37, 37, 46, 1.3f, 255);
        c.drawThickLine(37, 46, 47, 46, 1.3f, 255);
        int rb = 0;
        CHECK_EQ(classifySynthetic(c, &rb), DIR_ROUNDABOUT_CCW_UTURN);
        CHECK_EQ(rb, 4);
    }
    // 11b2. Waze gradient roundabouts WITHOUT an interior exit digit (#12):
    //       - half-grey left arc + bright right arc + top arrow -> DIR_ROUNDABOUT_CCW_STR
    //       - half-grey bottom-right arc + bright top arc + left tangent vertical downward arrow -> DIR_ROUNDABOUT_CCW_UTURN
    {
        Canvas cs(84, 88);
        for (int y = 0; y < 88; ++y) {
            for (int x = 0; x < 84; ++x) {
                float dx = (float)(x - 42), dy = (float)(y - 48);
                float r = sqrtf(dx * dx + dy * dy);
                if (r >= 11.0f && r <= 16.5f) {
                    uint8_t v = (dx >= -2.0f) ? 248 : 58;
                    cs.setPx(x, y, v, v, v);
                }
            }
        }
        cs.drawThickLine(42, 64, 42, 78, 2.6f, 248);
        cs.drawThickLine(42, 32, 42, 19, 2.6f, 248);
        cs.drawArrowHead(42, 11, 0.0f, 10.0f, 248);
        int rb0 = -1;
        CHECK_EQ(classifySynthetic(cs, &rb0), DIR_ROUNDABOUT_CCW_STR);
        CHECK_EQ(rb0, 0);

        Canvas cu(84, 88);
        for (int y = 0; y < 88; ++y) {
            for (int x = 0; x < 84; ++x) {
                float dx = (float)(x - 46), dy = (float)(y - 34);
                float r = sqrtf(dx * dx + dy * dy);
                if (r >= 10.5f && r <= 16.0f) {
                    uint8_t v = (dy <= 3.0f || dx <= -6.0f) ? 248 : 58;
                    cu.setPx(x, y, v, v, v);
                }
            }
        }
        cu.drawThickLine(33, 34, 33, 56, 2.8f, 248);
        cu.drawArrowHead(33, 65, 180.0f, 10.0f, 248);
        int rbu = -1;
        CHECK_EQ(classifySynthetic(cu, &rbu), DIR_ROUNDABOUT_CCW_UTURN);
        CHECK_EQ(rbu, 0);
    }
    // 11c. Frosted dark-glass split-screen roundabout (local_bg=74 vs card bg=60)
    {
        Canvas c(84, 88);
        for (int y = 0; y < 88; ++y)
            for (int x = 0; x < 84; ++x)
                c.setPx(x, y, 74, 72, 78);
        for (int y = 0; y < 88; ++y) {
            for (int x = 0; x < 84; ++x) {
                float dx = (float)(x - 42), dy = (float)(y - 44);
                float r = sqrtf(dx * dx + dy * dy);
                if (r >= 16.0f && r <= 23.0f) {
                    float a = atan2f(dy, dx);
                    uint8_t v = (sinf(a * 2.0f) > 0.0f) ? 245 : 108;
                    c.setPx(x, y, v, v, v);
                }
            }
        }
        c.drawThickLine(44, 37, 44, 51, 1.3f, 255);
        c.drawThickLine(44, 37, 37, 46, 1.3f, 255);
        c.drawThickLine(37, 46, 47, 46, 1.3f, 255);
        int dir = 0, rb = 0; bool arr = false; float ang = 0.0f;
        CHECK(detail::classifyIcon(c.view(), 0, 0, 84, 88, true, 60, dir, rb, arr, ang));
        CHECK_EQ(dir, DIR_ROUNDABOUT_CCW_UTURN);
        CHECK_EQ(rb, 4);
    }
    // 11d. Frosted dark-glass split-screen highway/slip-lane exit right
    // (bold 45-deg right=250 + dim straight-ahead continuation=155 on bg=74 vs card bg=60 -> DIR_HIGHWAY_OUT_R)
    {
        Canvas c(84, 88);
        for (int y = 0; y < 88; ++y)
            for (int x = 0; x < 84; ++x)
                c.setPx(x, y, 74, 72, 78);
        c.drawThickLine(34, 50, 34, 22, 3.0f, 155);
        c.drawArrowHead(34, 14, 0.0f, 10.0f, 155);
        c.drawThickLine(34, 78, 34, 48, 3.5f, 250);
        c.drawThickLine(34, 48, 56, 26, 3.5f, 250);
        c.drawArrowHead(62, 20, 45.0f, 12.0f, 250);
        int dir = 0, rb = 0; bool arr = false; float ang = 0.0f;
        CHECK(detail::classifyIcon(c.view(), 0, 0, 84, 88, true, 60, dir, rb, arr, ang));
        CHECK_EQ(dir, DIR_HIGHWAY_OUT_R);
    }
    // 11e. Daytime broken-arc split-screen roundabout (3 dark arcs + centered digit on white glass)
    {
        Canvas c(84, 88);
        for (int y = 0; y < 88; ++y)
            for (int x = 0; x < 84; ++x)
                c.setPx(x, y, 249, 246, 247);
        // 3 disconnected dark arcs along circle radius 17..23 (complete gaps between them!)
        for (int y = 0; y < 88; ++y) {
            for (int x = 0; x < 84; ++x) {
                float dx = (float)(x - 40), dy = (float)(y - 40);
                float r = sqrtf(dx * dx + dy * dy);
                if (r >= 17.0f && r <= 23.0f) {
                    float a = atan2f(dy, dx) * 57.29578f;
                    if ((a >= -145.0f && a <= -80.0f) ||
                        (a >= 100.0f && a <= 160.0f) ||
                        (a >= -20.0f && a <= 25.0f)) {
                        c.setPx(x, y, 10, 10, 10);
                    }
                }
            }
        }
        // Dark '4' centered inside the broken ring
        c.drawThickLine(42, 33, 42, 47, 1.3f, 15);
        c.drawThickLine(42, 33, 35, 42, 1.3f, 15);
        c.drawThickLine(35, 42, 45, 42, 1.3f, 15);
        int dir = 0, rb = 0; bool arr = false; float ang = 0.0f;
        CHECK(detail::classifyIcon(c.view(), 0, 0, 84, 88, false, 248, dir, rb, arr, ang));
        CHECK_EQ(dir, DIR_ROUNDABOUT_CCW_UTURN);
        CHECK_EQ(rb, 4);
    }
    // 12. Checkered arrival flag
    {
        Canvas c(84, 88);
        c.drawThickLine(20, 18, 20, 74, 2.0f, 255);
        for (int gy = 0; gy < 3; ++gy) {
            for (int gx = 0; gx < 4; ++gx) {
                if ((gx + gy) % 2 == 0) {
                    for (int y = 0; y < 9; ++y)
                        for (int x = 0; x < 9; ++x)
                            c.setPx(26 + gx * 11 + x, 18 + gy * 11 + y, 255, 255, 255);
                }
            }
        }
        bool arr = false;
        CHECK_EQ(classifySynthetic(c, 0, &arr), DIR_DESTINATION);
        CHECK(arr);
    }
}

static void testDistanceParser() {
    std::string dt; int u = -1, dm = -1;

    CHECK(detail::parseDistance("260 m", dt, u, dm));
    CHECK_STR(dt, "260"); CHECK_EQ(u, U_M); CHECK_EQ(dm, 260);

    CHECK(detail::parseDistance("2,2 km", dt, u, dm));
    CHECK_STR(dt, "2.2"); CHECK_EQ(u, U_KM); CHECK_EQ(dm, 2200);

    CHECK(detail::parseDistance("1.5 mi", dt, u, dm));
    CHECK_STR(dt, "1.5"); CHECK_EQ(u, U_MI); CHECK_EQ(dm, 2414);

    CHECK(detail::parseDistance("500 ft", dt, u, dm));
    CHECK_STR(dt, "500"); CHECK_EQ(u, U_FT); CHECK_EQ(dm, 152);

    CHECK(detail::parseDistance("200 yd", dt, u, dm));
    CHECK_STR(dt, "200"); CHECK_EQ(u, U_YD); CHECK_EQ(dm, 183);

    // OCR repair: rn -> m, O -> 0
    CHECK(detail::parseDistance("1O0 rn", dt, u, dm));
    CHECK_STR(dt, "100"); CHECK_EQ(u, U_M); CHECK_EQ(dm, 100);

    // Snow-overlay resilience: trailing dots after unit, fractional dot inside metres
    CHECK(detail::parseDistance("530 m . .", dt, u, dm));
    CHECK_STR(dt, "530"); CHECK_EQ(u, U_M); CHECK_EQ(dm, 530);

    CHECK(detail::parseDistance("40.0 m", dt, u, dm));
    CHECK_STR(dt, "400"); CHECK_EQ(u, U_M); CHECK_EQ(dm, 400);

    // Reject non-distances (music titles, calendar, garbage)
    CHECK(!detail::parseDistance("2 days into college", dt, u, dm));
    CHECK(!detail::parseDistance("Prvomajska", dt, u, dm));
    CHECK(!detail::parseDistance("13:34", dt, u, dm));
    CHECK(!detail::parseDistance("9999 m", dt, u, dm));
    CHECK(!detail::parseDistance("", dt, u, dm));
}

static void drawLaneGrid(Canvas& c, int n, int bottom) {
    for (int i = 1; i < n; ++i) {
        int x = 230 + (270 * i + n / 2) / n;
        for (int y = bottom - 10; y <= bottom; ++y) {
            c.setPx(x, y, 140, 140, 140);
            c.setPx(x - 1, y, 140, 140, 140);
        }
    }
}

static void drawLaneStraight(Canvas& c, int x, int bottom, int ink) {
    c.drawThickLine(x, bottom - 4, x, bottom - 29, 1.9f, ink);
    c.drawArrowHead(x, bottom - 37, 0, 9, ink);
}

static void drawLaneTurn(Canvas& c, int x, int bottom, int sign, int ink) {
    c.drawThickLine(x, bottom - 4, x, bottom - 20, 1.9f, ink);
    c.drawThickLine(x, bottom - 20, x + sign * 14, bottom - 20, 1.9f, ink);
    c.drawArrowHead(x + sign * 22, bottom - 20, sign * 90, 9, ink);
}

static void testLaneReading() {
    // Mirrored shared lanes. Only the highlighted branch should reach BMW.
    for (int sign = -1; sign <= 1; sign += 2) {
        Canvas c(1440, 540);
        int y = sign < 0 ? 210 : 221;
        int dir = sign < 0 ? DIR_LEFT : DIR_RIGHT;
        drawLaneGrid(c, 3, y);
        for (int i = -1; i <= 1; ++i) drawLaneStraight(c, 365 + i * 90, y, 140);
        CHECK(detail::readLaneRow(c.view(), dir).empty());
        drawLaneTurn(c, 365 + sign * 90, y, sign, 255);
        Lanes expected(3, Lane(LANE_OTHER, DIR_STRAIGHT));
        expected[1 + sign] = Lane(LANE_TAKE, dir);
        CHECK(detail::readLaneRow(c.view(), dir) == expected);
        CHECK(detail::readLaneRow(c.view(), sign < 0 ? DIR_RIGHT : DIR_LEFT).empty());
        CHECK(detail::readLaneRow(c.view(), DIR_DESTINATION).empty());
        for (int x = 355; x <= 375; ++x)
            for (int j = y - 40; j <= y; ++j) c.setPx(x, j, 0, 0, 0);
        CHECK(detail::readLaneRow(c.view(), dir).empty());
    }

    // Four straight lanes and two adjacent recommended lanes, including
    // the columns that could otherwise look like a two-lane row.
    Canvas c(1440, 540);
    drawLaneGrid(c, 6, 221);
    for (int i = 0; i < 6; ++i) drawLaneStraight(c, 253 + 45 * i, 221, i < 4 ? 140 : 255);
    Lanes six(6, Lane(LANE_OTHER, DIR_STRAIGHT));
    six[4] = six[5] = Lane(LANE_TAKE, DIR_STRAIGHT);
    CHECK(detail::readLaneRow(c.view(), DIR_STRAIGHT) == six);
    // Losing the divider to snow must not remove a lane.
    c.fillDisk(320, 216, 4, 210);
    CHECK(detail::readLaneRow(c.view(), DIR_STRAIGHT) == six);
}

static void testLaneTracking() {
    WazeTracker tr;
    ParsedBanner b;
    b.valid = true; b.direction = DIR_RIGHT; b.layout = 0;
    b.lanes.push_back(Lane(LANE_OTHER, DIR_STRAIGHT));
    b.lanes.push_back(Lane(LANE_TAKE, DIR_RIGHT));
    CHECK(tr.update(b, 1000).lanes.empty());
    CHECK(tr.update(b, 1333).lanes == b.lanes);
    b.lanes[0] = Lane(LANE_TAKE, DIR_RIGHT);
    CHECK(tr.update(b, 1666).lanes.empty());
    CHECK(tr.update(b, 2000).lanes == b.lanes);
    CHECK(tr.update(ParsedBanner(), 2333).lanes.empty());
    CHECK(tr.current().valid);
    CHECK(tr.update(b, 2666).lanes.empty());
    CHECK(tr.update(b, 3000).lanes == b.lanes);
    b.layout = 1;
    CHECK(tr.update(b, 3333).lanes.empty());
    b.layout = 0;
    CHECK(tr.update(b, 3666).lanes.empty());
    CHECK(tr.update(b, 4000).lanes == b.lanes);
    b.lanes.clear();
    CHECK(tr.update(b, 4333).lanes.empty());
    b.lanes.push_back(Lane(LANE_OTHER, DIR_STRAIGHT));
    b.lanes.push_back(Lane(LANE_TAKE, DIR_RIGHT));
    tr.update(b, 4666);
    CHECK(tr.update(b, 7000).lanes.empty());
    CHECK(tr.update(b, 7333).lanes == b.lanes);
    b.direction = DIR_LEFT;
    CHECK(tr.update(b, 7666).lanes.empty());
    tr.reset();
    CHECK(tr.update(b, 8000).lanes.empty());
}

static void testLaneSnapshot() {
    cp_waze_state_t st;
    memset(&st, 0, sizeof(st));
    st.valid = 1;
    st.lane_count = 2;
    st.lane_kind[0] = LANE_OTHER; st.lane_arrow[0] = DIR_STRAIGHT;
    st.lane_kind[1] = LANE_TAKE; st.lane_arrow[1] = DIR_RIGHT;
    CHECK_EQ(CP_WAZE_BASE_SIZE, 184);
    CHECK_EQ(cp_waze_lane_count(&st, sizeof(st)), 0);
    st.flags = CP_WAZE_HAS_LANES;
    CHECK_EQ(cp_waze_lane_count(&st, CP_WAZE_BASE_SIZE), 0);
    CHECK_EQ(cp_waze_lane_count(&st, sizeof(st)), 2);
    st.lane_count = 9;
    CHECK_EQ(cp_waze_lane_count(&st, sizeof(st)), 0);
    st.lane_count = 2;
    st.lane_arrow[1] = DIR_DESTINATION;
    CHECK_EQ(cp_waze_lane_count(&st, sizeof(st)), 0);
    st.lane_arrow[1] = DIR_RIGHT; st.lane_kind[1] = LANE_OTHER;
    CHECK_EQ(cp_waze_lane_count(&st, sizeof(st)), 0);
}

static void testTrackerStability() {
    WazeTracker tr(2, 4000);
    ParsedBanner a;
    a.valid = true; a.direction = DIR_LEFT; a.unit = U_M;
    a.dist_text = "300"; a.distance_m = 300; a.road = "Bulevar"; a.street_score = 0.85f;

    // Frame 1: debounce not yet reached
    CHECK(!tr.update(a, 1000).valid);
    // Frame 2: commits
    const ParsedBanner& s2 = tr.update(a, 1300);
    CHECK(s2.valid);
    CHECK_EQ(s2.direction, DIR_LEFT);
    CHECK_STR(s2.dist_text, "300");
    CHECK_STR(s2.road, "Bulevar");

    // Distance updates immediately without waiting for debounce
    ParsedBanner a2 = a;
    a2.dist_text = "250"; a2.distance_m = 250; a2.road = ""; a2.street_score = 0.0f;
    const ParsedBanner& s3 = tr.update(a2, 1600);
    CHECK_STR(s3.dist_text, "250");
    CHECK_STR(s3.road, "Bulevar"); // StreetHold keeps street when read is momentarily empty!

    ParsedBanner jump = a;
    jump.dist_text = "150"; jump.distance_m = 150;
    CHECK_EQ(tr.update(jump, 1660).distance_m, 250);
    CHECK_EQ(tr.update(a2, 1700).distance_m, 250);
    CHECK_EQ(tr.update(jump, 1760).distance_m, 250);
    jump.distance_m = 140; jump.dist_text = "140";
    CHECK_EQ(tr.update(jump, 1820).distance_m, 140);

    // Single-frame glitch to DIR_RIGHT must NOT flip direction
    ParsedBanner glitch = a;
    glitch.direction = DIR_RIGHT;
    CHECK_EQ(tr.update(glitch, 1900).direction, DIR_LEFT);

    // Second consecutive DIR_RIGHT DOES switch direction
    CHECK_EQ(tr.update(glitch, 2200).direction, DIR_RIGHT);

    // CardHold: brief disappearance (< 4000ms) holds maneuver, >= 4000ms clears
    ParsedBanner none;
    CHECK(tr.update(none, 4000).valid);
    CHECK(tr.update(none, 6100).valid);
    CHECK(!tr.update(none, 6200).valid);

    // Bogus >150 m -> 0 m drop (e.g. 2.5 km -> 0 m -> 2.4 km) and low-score street overwrite guard
    tr.reset();
    ParsedBanner far_man;
    far_man.valid = true; far_man.direction = DIR_LEFT; far_man.unit = U_KM;
    far_man.dist_text = "2.5"; far_man.distance_m = 2500;
    far_man.road = "Jurija Gagarina"; far_man.street_score = 0.83f;
    tr.update(far_man, 10000);
    CHECK_EQ(tr.update(far_man, 10200).distance_m, 2500);

    ParsedBanner zero_glitch = far_man;
    zero_glitch.unit = U_M; zero_glitch.dist_text = "0"; zero_glitch.distance_m = 0;
    zero_glitch.road = "urija Gagarina j"; zero_glitch.street_score = 0.69f;
    const ParsedBanner& kept = tr.update(zero_glitch, 12200);
    CHECK_EQ(kept.distance_m, 2500);
    CHECK_STR(kept.dist_text, "2.5");
    CHECK_EQ(kept.unit, U_KM);
    CHECK_STR(kept.road, "Jurija Gagarina");
}

static void testBlankFramesRejected() {
    std::vector<uint8_t> black(1440 * 540 * 3, 0);
    CHECK(!parseFrame(FrameView(&black[0], 1440, 540, 1440 * 3, FMT_RGB)).valid);

    std::vector<uint8_t> white(1440 * 540 * 3, 250);
    CHECK(!parseFrame(FrameView(&white[0], 1440, 540, 1440 * 3, FMT_RGB)).valid);
}

static bool loadPpm(const char* path, int& w, int& h, std::vector<uint8_t>& rgb) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char magic[16];
    int maxv = 0;
    if (fscanf(f, "%15s %d %d %d", magic, &w, &h, &maxv) != 4 || strcmp(magic, "P6") != 0) {
        fclose(f); return false;
    }
    fgetc(f);
    rgb.resize((size_t)w * (size_t)h * 3);
    bool ok = (fread(&rgb[0], 1, rgb.size(), f) == rgb.size());
    fclose(f);
    return ok;
}

static void testRealCarCapturesIfPresent() {
    int w = 0, h = 0;
    std::vector<uint8_t> rgb;

    if (loadPpm("p0/waze_captures/shot1.ppm", w, h, rgb)) {
        ParsedBanner b = parseFrame(FrameView(&rgb[0], w, h, w * 3, FMT_RGB));
        CHECK(b.valid);
        CHECK_EQ(b.layout, 0);
        CHECK_EQ(b.direction, DIR_UTURN_LEFT);
        CHECK_EQ(b.unit, U_M);
        CHECK_STR(b.dist_text, "260");
        CHECK_STR(b.road, "Prvomajska");
        std::printf("  [live shot1 fullscreen] dir=%s dist='%s %s' road='%s' (d=%.2f s=%.2f ang=%.1f)\n",
                    directionName(b.direction), b.dist_text.c_str(), unitName(b.unit),
                    b.road.c_str(), b.dist_score, b.street_score, b.icon_angle);
    }

    if (loadPpm("p0/waze_captures/shot2.ppm", w, h, rgb)) {
        ParsedBanner b = parseFrame(FrameView(&rgb[0], w, h, w * 3, FMT_RGB));
        CHECK(b.valid);
        CHECK_EQ(b.layout, 1);
        CHECK_EQ(b.direction, DIR_UTURN_LEFT);
        CHECK_EQ(b.unit, U_M);
        CHECK_STR(b.dist_text, "260");
        CHECK_STR(b.road, "Prvomajska");
        std::printf("  [live shot2 dashboard ] dir=%s dist='%s %s' road='%s' (d=%.2f s=%.2f ang=%.1f)\n",
                    directionName(b.direction), b.dist_text.c_str(), unitName(b.unit),
                    b.road.c_str(), b.dist_score, b.street_score, b.icon_angle);
    }
}

static void testOcrRegressions() {
    {
        std::string s = "4o1 EAsT Kingston 1O2 East Easton O'Neil MacKenzie";
        detail::repairStreetText(s);
        CHECK_STR(s, "401 EAST Kingston 102 East Easton O'Neil MacKenzie");
    }

    // A wide exit plaque below the icon and distance must not join the
    // two runs. The first digit starts left of the nominal fallback ROI.
    {
        Canvas c(1440, 540);
        c.drawThickLine(164, 80, 164, 60, 3, 255);
        c.drawThickLine(164, 60, 189, 34, 3, 255);
        c.drawRing(233, 55, 6, 11, 255);
        c.drawThickLine(151, 113, 249, 113, 3, 255);
        c.drawThickLine(151, 148, 249, 148, 3, 255);
        c.drawThickLine(151, 113, 151, 148, 3, 255);
        c.drawThickLine(249, 113, 249, 148, 3, 255);
        c.drawRing(183, 131, 5, 9, 255);
        int ix, iw, dx, dw, left;
        CHECK(detail::findIconAndDistSpans(c.view(), 122, 12, 487, true, 0, false,
                                           ix, iw, dx, dw, left));
        CHECK(dx > 192 && dx < 222);
        float score;
        CHECK(detail::ocrLine(c.view(), 142, 108, 450, 52, true, 0,
                              kStreetTemplates, kStreetCount, true, score).empty());
        CHECK(!detail::hasSnow(c.view(), 136, 22, 595, 169));
        for (int y = 40; y < 46; ++y)
            for (int x = 300; x < 450; x += 21)
                for (int i = 0; i < 6; ++i) c.setPx(x+i, y, 212, 217, 221);
        CHECK(detail::hasSnow(c.view(), 136, 22, 595, 169));
    }

    // 1. Mid-word 'I' -> 'l' street repair (preserving word-initial 'I' & uppercase numerals/codes)
    {
        std::string s = "BuIevar mar\xc5\xa1""aIa ToIbuhina";
        detail::repairStreetText(s);
        CHECK_STR(s, "Bulevar mar\xc5\xa1""ala Tolbuhina");

        std::string s2 = "Ibarska III A1 II";
        detail::repairStreetText(s2);
        CHECK_STR(s2, "Ibarska III A1 II");

        // Lowercase Serbian diacritic followed by 'I': "čI" -> "čl"
        std::string s3 = "Otona \xc5\xbd""upan\xc4\x8d""i\xc4\x8d""a uI";
        detail::repairStreetText(s3);
        CHECK_STR(s3, "Otona \xc5\xbd""upan\xc4\x8d""i\xc4\x8d""a ul");

        // Uppercase + 'I' + lowercase ("CIements" -> "Clements") + trailing/leading snow dots
        std::string s4 = ". CIements Rd W . . -";
        detail::repairStreetText(s4);
        CHECK_STR(s4, "Clements Rd W");
    }

    {
        std::string s = "Noordelijke VerDlnOlngSWeg";
        detail::repairStreetText(s);
        CHECK_STR(s, "Noordelijke Verbindingsweg");
        s = "A64 Donau DOW Verbindingsweg";
        detail::repairStreetText(s);
        CHECK_STR(s, "A64 Donau DOW Verbindingsweg");
    }

    // 2. Footless sans-serif '1', '3', '8' recognition + no trailing spaces from noise blobs
    {
        // Build a synthetic 240x64 dark banner line containing a footless '1', '3', '8'
        // plus a stray low-score horizontal noise bar to the right (must NOT emit trailing spaces)
        Canvas c(240, 64);
        // Clear to dark banner grey (32, 33, 36)
        for (int y = 0; y < 64; ++y)
            for (int x = 0; x < 240; ++x)
                c.setPx(x, y, 32, 33, 36);

        // Footless '1' (x=12..25, y=10..52): vertical stem + top-left diagonal nose, NO bottom serif
        c.drawThickLine(22, 12, 22, 50, 3.0f, 255);
        c.drawThickLine(14, 18, 22, 12, 2.8f, 255);

        // '3' (x=33..57, y=10..52): top/bottom arcs, OPEN on left at y=22..26 & 36..40
        c.drawThickLine(37, 13, 53, 13, 3.0f, 255);
        c.drawThickLine(53, 13, 53, 29, 3.0f, 255);
        c.drawThickLine(42, 30, 53, 30, 2.8f, 255);
        c.drawThickLine(54, 31, 54, 49, 3.0f, 255);
        c.drawThickLine(37, 50, 53, 50, 3.0f, 255);

        // '8' (x=65..91, y=10..52): two stacked circular loops (pinched waist + closed left walls)
        c.drawRing(78, 21, 5.5f, 10.5f, 255);
        c.drawRing(78, 41, 6.0f, 11.5f, 255);

        // '9' (x=99..124, y=10..52): closed upper loop (closed left wall at y=16..26) + open lower left
        c.drawRing(111, 22, 5.5f, 10.5f, 255);
        c.drawThickLine(120, 22, 120, 48, 3.0f, 255);
        c.drawThickLine(103, 50, 120, 48, 2.8f, 255);

        // Stray noise blobs far to the right (wide flat bars -> low OCR score, must NOT add trailing ' ')
        c.drawThickLine(160, 25, 190, 25, 1.5f, 255);
        c.drawThickLine(210, 40, 232, 40, 1.5f, 255);

        float avg = 0.0f;
        std::string txt = detail::ocrLine(c.view(), 0, 0, 240, 64, true, 33,
                                          kDistTemplates, kDistCount, false, avg);
        CHECK_STR(txt, "1389");
        CHECK(txt.empty() || txt[txt.size() - 1] != ' ');
    }

    // 3. Daytime high-gradient junction stub (up to 72% contrast near stem) + shifted L1 card
    {
        // High-gradient straight stub fading from 180 (near join) to 50 (top) on white bg=250
        // must separate cleanly from black (5) 45-deg exit arrow -> DIR_HIGHWAY_OUT_R
        Canvas c(84, 88, 250);
        for (int y = 18; y <= 46; ++y) {
            uint8_t L = (uint8_t)(220 - (y - 18) * 5); // down to L=80 (v=0.68) right above join!
            for (int x = 31; x <= 37; ++x) c.setPx(x, y, L, L, L);
        }
        c.drawThickLine(34, 78, 34, 46, 3.2f, 5);
        c.drawThickLine(34, 46, 56, 24, 3.2f, 5);
        c.drawArrowHead(62, 18, 45.0f, 12.0f, 5);
        int dir = 0, rb = 0; bool arr = false; float ang = 0.0f;
        CHECK(detail::classifyIcon(c.view(), 0, 0, 84, 88, false, 250, dir, rb, arr, ang));
        CHECK_EQ(dir, DIR_HIGHWAY_OUT_R);
    }
}

int main() {
    testSyntheticIcons();
    testDistanceParser();
    testLaneReading();
    testLaneTracking();
    testLaneSnapshot();
    testTrackerStability();
    testBlankFramesRejected();
    testOcrRegressions();
    testRealCarCapturesIfPresent();
    TEST_RETURN();
}
