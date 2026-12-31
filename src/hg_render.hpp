// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI (NBT Evo ID6, G30 6WB + HUD):
// Pure C++98 anti-aliased 2D renderer for the G30 High-Guidance (GS 3) PiP slot + row-0 metadata.
//
// Optical design for windshield HUD:
//   - Pure black RGB(0, 0, 0) emits zero light from the HUD projector (100% transparent on glass),
//     while Alpha = 255 inside the active inset cleanly masks any underlying GS 2 glyph.
//   - Draws a subtle, generic perspective lane ribbon (no fake side streets that could mislead the
//     driver on complex junctions), a high-contrast anti-aliased maneuver arrow or roundabout ring
//     with centered exit number, and a smooth BMW-amber vertical countdown progress bar on the right.
//   - Scales cleanly from native 277x160 (HUD selection 0) to 620x313 (6WB cluster selection 1)
//     or 460x237 (J29 cluster).
#ifndef CP_HG_RENDER_HPP
#define CP_HG_RENDER_HPP

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "kombi_defs.hpp"

namespace cp {
namespace hg {

enum MetadataProfile {
    META_CLUSTER_MAP  = 0, // plane 1 (6WB cluster), bytes 18..19 = 0x0F, 0xA2
    META_MANEUVER     = 1, // plane 1, byte 16 = 0x0F
    META_HUD_MAP      = 2  // plane 0 (G30 HUD), bytes 18..19 = 0x0F, 0xA1
};

const unsigned kMetadataBytes = 84;
const unsigned kContentY      = 1;

struct RenderParams {
    int   direction;       // cp::kombi::Direction
    int   roundabout_exit; // 1..19 or 0
    bool  has_exit_angle;
    int   exit_angle;      // signed degrees (-180..+180)
    bool  arrival;
    kombi::Lanes lanes;     // custom row, empty when KOMBI owns lane guidance
    float bar_ratio;       // remaining distance: full at the threshold, empty at the turn

    RenderParams()
        : direction(kombi::DIR_STRAIGHT), roundabout_exit(0),
          has_exit_angle(false), exit_angle(0), arrival(false), bar_ratio(0.0f) {}
};

inline float turnBarFill(long distance_m, long threshold_m) {
    if (threshold_m <= 0 || distance_m <= 0) return 0.0f;
    if (distance_m >= threshold_m) return 1.0f;
    return (float)distance_m / (float)threshold_m;
}

// Interpolate only between observed distances. Never extrapolate past the last
// reading while stopped or waiting for the next Waze frame.
class TurnBar {
    float from_, target_;
    int64_t start_;
    float value(int64_t now) const {
        if (now < start_ || now - start_ >= 300) return target_;
        return from_ + (target_ - from_) * ((now - start_) / 300.0f);
    }
public:
    TurnBar() : from_(0), target_(0), start_(0) {}
    float update(float target, int64_t now, bool continuing) {
        if (!continuing || target > target_ || target == 0.0f) {
            from_ = target_ = target;
            start_ = now;
        } else if (target < target_) {
            from_ = value(now);
            target_ = target;
            start_ = now;
        }
        return value(now);
    }
    bool moving(int64_t now) const { return value(now) != target_; }
};

// Encodes the car-verified 84-byte G30 first-row BGRA metadata header (advancing 16-bit picture counter
// + destination plane selector). Caller must pass a writable row of at least 84 bytes.
inline bool encodeG30MetadataBgra(uint8_t* dst, uint16_t picture_seq, unsigned profile) {
    if (!dst) return false;
    if (profile != META_CLUSTER_MAP && profile != META_MANEUVER && profile != META_HUD_MAP) {
        return false;
    }
    memset(dst, 0, kMetadataBytes);
    dst[0] = (uint8_t)(picture_seq >> 8);
    dst[1] = (uint8_t)picture_seq;
    const bool hud = (profile == META_HUD_MAP);
    dst[4] = hud ? 0 : 1; // 0 = HUD plane, 1 = 6WB cluster plane
    dst[5] = hud ? 1 : 0; // configuration byte from captured reference
    dst[7] = 1;
    if (profile != META_MANEUVER) {
        dst[18] = 0x0F;
        dst[19] = hud ? 0xA1 : 0xA2;
    } else {
        dst[16] = 0x0F;
    }
    return true;
}

namespace detail {

const float kPi = 3.14159265358979323846f;

inline float clampf(float v, float lo, float hi) {
    return v < lo ? lo : (v > hi ? hi : v);
}

inline float minf(float a, float b) { return a < b ? a : b; }
inline float maxf(float a, float b) { return a > b ? a : b; }

// Smooth coverage from signed distance d (negative = inside, positive = outside), 1.2 px AA band.
inline float aaCoverage(float sd) {
    float t = clampf((0.65f - sd) / 1.30f, 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

// Alpha-over blend onto an opaque BGRA pixel (p[3] stays 255).
inline void blendBgra(uint8_t* p, uint8_t r, uint8_t g, uint8_t b, float alpha) {
    if (alpha <= 0.002f) return;
    if (alpha >= 0.998f) {
        p[0] = b; p[1] = g; p[2] = r; p[3] = 255;
        return;
    }
    int ia = (int)(alpha * 256.0f + 0.5f);
    int inv = 256 - ia;
    p[0] = (uint8_t)((b * ia + p[0] * inv) >> 8);
    p[1] = (uint8_t)((g * ia + p[1] * inv) >> 8);
    p[2] = (uint8_t)((r * ia + p[2] * inv) >> 8);
    p[3] = 255;
}

// Distance from point (px, py) to line segment (ax, ay)-(bx, by).
inline float distSegment(float px, float py, float ax, float ay, float bx, float by) {
    float vx = bx - ax, vy = by - ay;
    float wx = px - ax, wy = py - ay;
    float len2 = vx * vx + vy * vy;
    float t = (len2 > 1e-5f) ? clampf((wx * vx + wy * vy) / len2, 0.0f, 1.0f) : 0.0f;
    float dx = wx - t * vx, dy = wy - t * vy;
    return sqrtf(dx * dx + dy * dy);
}

// Distance from point (px, py) to a flat-butt line segment (no round endcaps; clean joins with arrowheads).
inline float sdButtSegment(float px, float py, float ax, float ay, float bx, float by, float half_w) {
    float vx = bx - ax, vy = by - ay;
    float len = sqrtf(vx * vx + vy * vy);
    if (len < 1e-4f) return 1e6f;
    float ux = vx / len, uy = vy / len;
    float rx = px - ax, ry = py - ay;
    float along = rx * ux + ry * uy;
    float perp  = fabsf(-rx * uy + ry * ux);
    float d_along = maxf(-along, along - len);
    float d_perp  = perp - half_w;
    float ox = maxf(d_along, 0.0f), oy = maxf(d_perp, 0.0f);
    return minf(maxf(d_along, d_perp), 0.0f) + sqrtf(ox * ox + oy * oy);
}

// Signed distance to a filled 2D triangle (CCW or CW winding handled automatically).
inline float sdTriangle(float px, float py,
                        float x0, float y0, float x1, float y1, float x2, float y2) {
    float e0x = x1 - x0, e0y = y1 - y0;
    float e1x = x2 - x1, e1y = y2 - y1;
    float e2x = x0 - x2, e2y = y0 - y2;
    float v0x = px - x0, v0y = py - y0;
    float v1x = px - x1, v1y = py - y1;
    float v2x = px - x2, v2y = py - y2;

    float pq0_d = distSegment(px, py, x0, y0, x1, y1);
    float pq1_d = distSegment(px, py, x1, y1, x2, y2);
    float pq2_d = distSegment(px, py, x2, y2, x0, y0);
    float d = minf(pq0_d, minf(pq1_d, pq2_d));

    float s = e0x * e2y - e0y * e2x; // >0 or <0 depending on winding
    float sign_w = (s >= 0.0f) ? 1.0f : -1.0f;
    float c0 = sign_w * (v0x * e0y - v0y * e0x);
    float c1 = sign_w * (v1x * e1y - v1y * e1x);
    float c2 = sign_w * (v2x * e2y - v2y * e2x);
    bool inside = (c0 <= 0.0f && c1 <= 0.0f && c2 <= 0.0f) ||
                  (c0 >= 0.0f && c1 >= 0.0f && c2 >= 0.0f);
    return inside ? -d : d;
}

// Signed distance to an axis-aligned rounded rectangle centered at (cx, cy) with half-extents (hx, hy) and corner r.
inline float sdRoundBox(float px, float py, float cx, float cy, float hx, float hy, float r) {
    float qx = fabsf(px - cx) - (hx - r);
    float qy = fabsf(py - cy) - (hy - r);
    float ox = maxf(qx, 0.0f), oy = maxf(qy, 0.0f);
    return minf(maxf(qx, qy), 0.0f) + sqrtf(ox * ox + oy * oy) - r;
}

// Signed distance to a circular arc centered at (cx, cy) with radius R and thickness 2*half_w.
// Angles are in radians in screen space (0 = +X right, +pi/2 = +Y down).
// Sweep goes positively from a0 through a0 + sweep_rad (sweep_rad > 0).
inline float sdArc(float px, float py, float cx, float cy, float R, float half_w,
                   float a0, float sweep_rad, bool round_caps) {
    float dx = px - cx, dy = py - cy;
    float ang = atan2f(dy, dx);
    float rel = ang - a0;
    while (rel < 0.0f) rel += 2.0f * kPi;
    while (rel >= 2.0f * kPi) rel -= 2.0f * kPi;

    if (rel <= sweep_rad) {
        float r = sqrtf(dx * dx + dy * dy);
        return fabsf(r - R) - half_w;
    }
    float x0 = cx + R * cosf(a0), y0 = cy + R * sinf(a0);
    float a1 = a0 + sweep_rad;
    float x1 = cx + R * cosf(a1), y1 = cy + R * sinf(a1);
    float d0 = sqrtf((px - x0) * (px - x0) + (py - y0) * (py - y0));
    float d1 = sqrtf((px - x1) * (px - x1) + (py - y1) * (py - y1));
    float dm = minf(d0, d1);
    if (round_caps) return dm - half_w;
    return dm; // butt-ish falloff outside sweep
}

struct Canvas {
    uint8_t* buf;
    int w, h, stride;
    float sc, ox, oy;

    Canvas(uint8_t* b, int width, int height, int row_stride)
        : buf(b), w(width), h(height), stride(row_stride) {
        sc = minf((float)w / 277.0f, (float)h / 160.0f);
        ox = 0.5f * ((float)w - 277.0f * sc);
        oy = 0.5f * ((float)h - 160.0f * sc);
    }

    float X(float gx) const { return ox + gx * sc; }
    float Y(float gy) const { return oy + gy * sc; }
    float S(float gs) const { return gs * sc; }

    void clearOpaqueBlack() {
        for (int y = 0; y < h; ++y) {
            uint8_t* row = buf + y * stride;
            for (int x = 0; x < w; ++x) {
                row[x * 4 + 0] = 0;
                row[x * 4 + 1] = 0;
                row[x * 4 + 2] = 0;
                row[x * 4 + 3] = 255;
            }
        }
    }

    // Draws an SDF shape over pixel bounding box [x0..x1] x [y0..y1] (in grid coords) with optional cyan rim glow.
    template <typename SdfFn>
    void paintSdf(float gx0, float gy0, float gx1, float gy1,
                  const SdfFn& fn, uint8_t r, uint8_t g, uint8_t b, float alpha,
                  bool cyan_glow = false) {
        int ix0 = (int)floorf(X(gx0) - S(5.0f));
        int iy0 = (int)floorf(Y(gy0) - S(5.0f));
        int ix1 = (int)ceilf(X(gx1) + S(5.0f));
        int iy1 = (int)ceilf(Y(gy1) + S(5.0f));
        if (ix0 < 0) ix0 = 0;
        if (iy0 < 0) iy0 = 0;
        if (ix1 >= w) ix1 = w - 1;
        if (iy1 >= h) iy1 = h - 1;

        for (int py = iy0; py <= iy1; ++py) {
            uint8_t* row = buf + py * stride;
            float fy = (float)py + 0.5f;
            for (int px = ix0; px <= ix1; ++px) {
                float fx = (float)px + 0.5f;
                float sd = fn(fx, fy);
                if (cyan_glow && sd < S(3.2f) && sd > -S(1.0f)) {
                    float gcov = clampf(1.0f - maxf(sd, 0.0f) / S(3.2f), 0.0f, 1.0f);
                    blendBgra(row + px * 4, 56, 189, 248, gcov * gcov * 0.42f * alpha);
                }
                if (sd < 1.0f) {
                    float cov = aaCoverage(sd);
                    blendBgra(row + px * 4, r, g, b, cov * alpha);
                }
            }
        }
    }
};

struct SegSdf {
    float ax, ay, bx, by, hw;
    bool round_cap;
    float operator()(float px, float py) const {
        if (round_cap) return distSegment(px, py, ax, ay, bx, by) - hw;
        return sdButtSegment(px, py, ax, ay, bx, by, hw);
    }
};

struct TriSdf {
    float x0, y0, x1, y1, x2, y2;
    float operator()(float px, float py) const {
        return sdTriangle(px, py, x0, y0, x1, y1, x2, y2);
    }
};

struct RingSdf {
    float cx, cy, R, hw;
    float operator()(float px, float py) const {
        float dx = px - cx, dy = py - cy;
        return fabsf(sqrtf(dx * dx + dy * dy) - R) - hw;
    }
};

struct DiscSdf {
    float cx, cy, R;
    float operator()(float px, float py) const {
        float dx = px - cx, dy = py - cy;
        return sqrtf(dx * dx + dy * dy) - R;
    }
};

struct Union2Sdf {
    SegSdf s0, s1;
    float operator()(float px, float py) const { return minf(s0(px, py), s1(px, py)); }
};

// Composite bent turn arrow: stem + circular elbow arc + straight arm + triangular arrowhead
// evaluated as a single unified SDF so joints have zero double-alpha seams!
struct BentArrowSdf {
    bool has_stem;
    SegSdf stem;
    bool has_arc;
    float cx, cy, R, hw, a0, sweep;
    bool arc_round_caps;
    bool has_arm;
    SegSdf arm;
    bool has_head;
    TriSdf head;

    BentArrowSdf()
        : has_stem(false), has_arc(false), cx(0), cy(0), R(0), hw(0), a0(0), sweep(0),
          arc_round_caps(false), has_arm(false), has_head(false) {}

    float operator()(float px, float py) const {
        float d = 1e6f;
        if (has_stem) d = minf(d, stem(px, py));
        if (has_arc)  d = minf(d, sdArc(px, py, cx, cy, R, hw, a0, sweep, arc_round_caps));
        if (has_arm)  d = minf(d, arm(px, py));
        if (has_head) d = minf(d, head(px, py));
        return d;
    }
};

// Builds an arrowhead triangle at base center (bx, by) pointing along unit vector (ux, uy).
inline TriSdf makeArrowHead(float bx, float by, float ux, float uy, float length, float half_wing) {
    float nx = -uy, ny = ux;
    // Slight overlap backward (-2 px) so the head fuses seamlessly with the shaft
    float ox = bx - ux * 2.0f, oy = by - uy * 2.0f;
    TriSdf t;
    t.x0 = bx + ux * length; t.y0 = by + uy * length;
    t.x1 = ox + nx * half_wing; t.y1 = oy + ny * half_wing;
    t.x2 = ox - nx * half_wing; t.y2 = oy - ny * half_wing;
    return t;
}

// Layer 1: Subtle generic perspective lane ribbon (converging upward, zero fake side streets).
inline void drawPerspectiveLane(Canvas& c) {
    const float yBot = c.Y(153.0f), yTop = c.Y(20.0f);
    const float xBotL = c.X(46.0f), xBotR = c.X(176.0f);
    const float xTopL = c.X(81.0f), xTopR = c.X(141.0f);

    int iy0 = (int)floorf(yTop);
    int iy1 = (int)ceilf(yBot);
    if (iy0 < 0) iy0 = 0;
    if (iy1 >= c.h) iy1 = c.h - 1;

    for (int py = iy0; py <= iy1; ++py) {
        float fy = (float)py + 0.5f;
        float v = clampf((fy - yTop) / maxf(1.0f, yBot - yTop), 0.0f, 1.0f); // 0 top .. 1 bottom
        float xl = xTopL + (xBotL - xTopL) * v;
        float xr = xTopR + (xBotR - xTopR) * v;
        float fill_a = 0.16f * v * v;
        int ix0 = maxf(0.0f, floorf(xl));
        int ix1 = minf((float)(c.w - 1), ceilf(xr));
        uint8_t* row = c.buf + py * c.stride;
        for (int px = ix0; px <= ix1; ++px) {
            float fx = (float)px + 0.5f;
            float edge = minf(fx - xl, xr - fx);
            float cov = clampf(edge + 0.5f, 0.0f, 1.0f);
            blendBgra(row + px * 4, 48, 175, 238, fill_a * cov);
        }
    }

    // Continuous anti-aliased left & right perspective curb lines with vertical fade
    int lx0 = (int)maxf(0.0f, floorf(minf(xTopL, xBotL) - c.S(3.0f)));
    int rx1 = (int)minf((float)(c.w - 1), ceilf(maxf(xTopR, xBotR) + c.S(3.0f)));
    float curb_hw = c.S(1.05f);
    for (int py = iy0; py <= iy1; ++py) {
        float fy = (float)py + 0.5f;
        float v = clampf((fy - yTop) / maxf(1.0f, yBot - yTop), 0.0f, 1.0f);
        float a = 0.54f * v;
        if (a < 0.02f) continue;
        uint8_t* row = c.buf + py * c.stride;
        for (int px = lx0; px <= rx1; ++px) {
            float fx = (float)px + 0.5f;
            float dl = distSegment(fx, fy, xTopL, yTop, xBotL, yBot) - curb_hw;
            float dr = distSegment(fx, fy, xTopR, yTop, xBotR, yBot) - curb_hw;
            float d = minf(dl, dr);
            if (d < 0.8f) {
                blendBgra(row + px * 4, 125, 211, 252, aaCoverage(d) * a);
            }
        }
    }

    // Two subtle center lane ticks near bottom
    SegSdf t1 = { c.X(111.0f), c.Y(148.0f), c.X(111.0f), c.Y(130.0f), c.S(0.9f), true };
    SegSdf t2 = { c.X(111.0f), c.Y(115.0f), c.X(111.0f), c.Y(100.0f), c.S(0.85f), true };
    c.paintSdf(108, 128, 114, 150, t1, 125, 211, 252, 0.25f, false);
    c.paintSdf(108, 98,  114, 117, t2, 125, 211, 252, 0.16f, false);
}

// Clean vector stroke renderer for single digit '0'..'9' centered at (gcx, gcy) in 277x160 grid units.
inline void drawVectorDigit(Canvas& c, int digit, float gcx, float gcy, float gh,
                            uint8_t r, uint8_t g, uint8_t b) {
    float gw = gh * 0.56f;
    float xL = c.X(gcx - gw * 0.5f), xR = c.X(gcx + gw * 0.5f), xM = c.X(gcx);
    float yT = c.Y(gcy - gh * 0.5f), yB = c.Y(gcy + gh * 0.5f), yM = c.Y(gcy);
    float hw = c.S(maxf(1.8f, gh * 0.095f));

    // Normalized segment helper
    float segs[7][4];
    int n = 0;
    #define ADD_SEG(ax, ay, bx, by) do { segs[n][0]=(ax); segs[n][1]=(ay); segs[n][2]=(bx); segs[n][3]=(by); ++n; } while(0)

    switch (digit) {
        case 0:
            ADD_SEG(xL, yT, xR, yT); ADD_SEG(xR, yT, xR, yB);
            ADD_SEG(xR, yB, xL, yB); ADD_SEG(xL, yB, xL, yT);
            break;
        case 1:
            ADD_SEG(xM - (xR - xL) * 0.28f, yT + (yB - yT) * 0.20f, xM + (xR - xL) * 0.08f, yT);
            ADD_SEG(xM + (xR - xL) * 0.08f, yT, xM + (xR - xL) * 0.08f, yB);
            ADD_SEG(xL + (xR - xL) * 0.18f, yB, xR - (xR - xL) * 0.10f, yB);
            break;
        case 2:
            ADD_SEG(xL, yT + (yB - yT) * 0.15f, xM, yT);
            ADD_SEG(xM, yT, xR, yT + (yB - yT) * 0.15f);
            ADD_SEG(xR, yT + (yB - yT) * 0.15f, xR, yT + (yB - yT) * 0.42f);
            ADD_SEG(xR, yT + (yB - yT) * 0.42f, xL, yB);
            ADD_SEG(xL, yB, xR, yB);
            break;
        case 3:
            ADD_SEG(xL, yT, xR, yT);
            ADD_SEG(xR, yT, xR, yB);
            ADD_SEG(xL + (xR - xL) * 0.18f, yM, xR, yM);
            ADD_SEG(xL, yB, xR, yB);
            break;
        case 4:
            ADD_SEG(xR - (xR - xL) * 0.18f, yT, xL, yM + (yB - yT) * 0.12f);
            ADD_SEG(xL, yM + (yB - yT) * 0.12f, xR, yM + (yB - yT) * 0.12f);
            ADD_SEG(xR - (xR - xL) * 0.18f, yT, xR - (xR - xL) * 0.18f, yB);
            break;
        case 5:
            ADD_SEG(xR, yT, xL, yT);
            ADD_SEG(xL, yT, xL, yM);
            ADD_SEG(xL, yM, xR, yM);
            ADD_SEG(xR, yM, xR, yB);
            ADD_SEG(xL, yB, xR, yB);
            break;
        case 6:
            ADD_SEG(xR, yT, xL, yT);
            ADD_SEG(xL, yT, xL, yB);
            ADD_SEG(xL, yB, xR, yB);
            ADD_SEG(xR, yB, xR, yM);
            ADD_SEG(xL, yM, xR, yM);
            break;
        case 7:
            ADD_SEG(xL, yT, xR, yT);
            ADD_SEG(xR, yT, xL + (xR - xL) * 0.25f, yB);
            break;
        case 8:
            ADD_SEG(xL, yT, xR, yT); ADD_SEG(xR, yT, xR, yB);
            ADD_SEG(xR, yB, xL, yB); ADD_SEG(xL, yB, xL, yT);
            ADD_SEG(xL, yM, xR, yM);
            break;
        default: // 9
            ADD_SEG(xL, yT, xR, yT); ADD_SEG(xR, yT, xR, yB);
            ADD_SEG(xL, yT, xL, yM); ADD_SEG(xL, yM, xR, yM);
            ADD_SEG(xL, yB, xR, yB);
            break;
    }
    #undef ADD_SEG

    for (int i = 0; i < n; ++i) {
        SegSdf s = { segs[i][0], segs[i][1], segs[i][2], segs[i][3], hw, true };
        c.paintSdf(gcx - gw, gcy - gh, gcx + gw, gcy + gh, s, r, g, b, 1.0f, false);
    }
}

inline bool isRoundaboutDir(int d) {
    return d >= kombi::DIR_ROUNDABOUT_CW && d <= kombi::DIR_ROUNDABOUT_CCW_HL;
}

inline float roundaboutExitAngleDeg(const RenderParams& p, bool cw) {
    if (p.has_exit_angle && p.exit_angle >= -360 && p.exit_angle <= 360) {
        return (float)p.exit_angle;
    }
    switch (p.direction) {
        case kombi::DIR_ROUNDABOUT_CCW_STR:   return 0.0f;
        case kombi::DIR_ROUNDABOUT_CCW_HR:    return 45.0f;
        case kombi::DIR_ROUNDABOUT_CCW_R:     return 90.0f;
        case kombi::DIR_ROUNDABOUT_CCW_TR:    return 135.0f;
        case kombi::DIR_ROUNDABOUT_CCW_UTURN: return cw ? 158.0f : -158.0f;
        case kombi::DIR_ROUNDABOUT_CCW_TL:    return -135.0f;
        case kombi::DIR_ROUNDABOUT_CCW_L:     return -90.0f;
        case kombi::DIR_ROUNDABOUT_CCW_HL:    return -45.0f;
        default: break;
    }
    float s = cw ? -1.0f : 1.0f;
    if (p.roundabout_exit == 1) return 85.0f * s;
    if (p.roundabout_exit == 2) return 0.0f;
    if (p.roundabout_exit == 3) return -90.0f * s;
    if (p.roundabout_exit >= 4) return cw ? 158.0f : -158.0f;
    return 0.0f;
}

inline void drawRoundabout(Canvas& c, const RenderParams& p) {
    const float gcx = 111.0f, gcy = 82.0f, gR = 32.0f;
    const float cx = c.X(gcx), cy = c.Y(gcy), R = c.S(gR);
    const float hw = c.S(5.4f);

    // Subtle dark disc inside ring so center exit number has high contrast over lane lines
    DiscSdf innerDisc = { cx, cy, R - hw * 0.6f };
    c.paintSdf(gcx - gR, gcy - gR, gcx + gR, gcy + gR, innerDisc, 4, 8, 14, 0.85f, false);

    // Full inactive ring
    RingSdf ring = { cx, cy, R, hw * 0.88f };
    c.paintSdf(gcx - gR - 10, gcy - gR - 10, gcx + gR + 10, gcy + gR + 10,
               ring, 115, 195, 240, 0.34f, false);

    bool cw = (p.direction == kombi::DIR_ROUNDABOUT_CW);
    // A generic ring without a known exit must not look like a straight instruction.
    if ((cw || p.direction == kombi::DIR_ROUNDABOUT_CCW) && p.roundabout_exit <= 0 &&
        (!p.has_exit_angle || p.exit_angle < -360 || p.exit_angle > 360)) {
        SegSdf entry = { cx, cy + R, cx, c.Y(149.0f), hw, true };
        c.paintSdf(70, 40, 152, 125, ring, 255, 255, 255, 1.0f, true);
        c.paintSdf(100, 105, 122, 155, entry, 255, 255, 255, 1.0f, true);
        return;
    }
    float exit_deg = roundaboutExitAngleDeg(p, cw);
    while (exit_deg > 180.0f)  exit_deg -= 360.0f;
    while (exit_deg < -180.0f) exit_deg += 360.0f;
    // Separate entry & exit stems cleanly on full roundabout U-turns (> 150 deg),
    // dropping the exit shaft straight vertically down parallel to the entry stem.
    bool is_uturn_rb = (fabsf(exit_deg) > 150.0f);
    if (is_uturn_rb) {
        exit_deg = cw ? 154.0f : -154.0f;
    }
    float entry_deg_scr = is_uturn_rb ? (cw ? 116.0f : 64.0f) : 90.0f;

    // Screen angle: 12 o'clock (up) is -90 deg; +exit_deg rotates clockwise (right = 0 deg, down = +90 deg)
    float exit_scr  = (-90.0f + exit_deg) * (kPi / 180.0f);
    float entry_scr = entry_deg_scr * (kPi / 180.0f);

    // Sweep from entry_scr (bottom) around the traffic direction to exit_scr
    float a0 = 0.0f, sweep = 0.0f;
    if (!cw) {
        float diff = entry_scr - exit_scr;
        while (diff <= 0.05f) diff += 2.0f * kPi;
        while (diff > 2.0f * kPi + 0.05f) diff -= 2.0f * kPi;
        a0 = exit_scr;
        sweep = minf(diff, 1.90f * kPi);
    } else {
        float diff = exit_scr - entry_scr;
        while (diff <= 0.05f) diff += 2.0f * kPi;
        while (diff > 2.0f * kPi + 0.05f) diff -= 2.0f * kPi;
        a0 = entry_scr;
        sweep = minf(diff, 1.90f * kPi);
    }

    float entry_x = cx + R * cosf(entry_scr);
    float entry_y = cy + R * sinf(entry_scr);
    BentArrowSdf ba;
    ba.has_stem = true;
    ba.stem.ax = entry_x; ba.stem.ay = c.Y(149.0f);
    ba.stem.bx = entry_x; ba.stem.by = entry_y;
    ba.stem.hw = hw; ba.stem.round_cap = true;

    ba.has_arc = true;
    ba.cx = cx; ba.cy = cy; ba.R = R; ba.hw = hw;
    ba.a0 = a0; ba.sweep = sweep; ba.arc_round_caps = true;

    float ux = cosf(exit_scr), uy = sinf(exit_scr);
    float sx0 = cx + R * ux, sy0 = cy + R * uy;
    float sx1 = sx0 + c.S(17.0f) * ux, sy1 = sy0 + c.S(17.0f) * uy;
    float head_ux = ux, head_uy = uy;
    float head_len = c.S(19.0f), head_wing = c.S(14.5f);
    if (is_uturn_rb) {
        sx1 = sx0;
        sy1 = c.Y(129.0f);
        head_ux = 0.0f;
        head_uy = 1.0f;
        head_len = c.S(20.0f);
        head_wing = c.S(13.5f);
    }
    ba.has_arm = true;
    ba.arm.ax = sx0; ba.arm.ay = sy0;
    ba.arm.bx = sx1; ba.arm.by = sy1;
    ba.arm.hw = hw * 0.92f; ba.arm.round_cap = is_uturn_rb;

    ba.has_head = true;
    ba.head = makeArrowHead(sx1, sy1, head_ux, head_uy, head_len, head_wing);

    c.paintSdf(18, 4, 212, 155, ba, 255, 255, 255, 1.0f, true);

    // Centered exit number (1..19) in bright BMW HUD amber
    if (p.roundabout_exit > 0 && p.roundabout_exit <= 19) {
        if (p.roundabout_exit < 10) {
            drawVectorDigit(c, p.roundabout_exit, gcx, gcy, 22.0f, 255, 179, 71);
        } else {
            drawVectorDigit(c, p.roundabout_exit / 10, gcx - 7.5f, gcy, 18.0f, 255, 179, 71);
            drawVectorDigit(c, p.roundabout_exit % 10, gcx + 7.5f, gcy, 18.0f, 255, 179, 71);
        }
    }
}

struct BoxSdf {
    float cx, cy, hx, hy, r;
    float operator()(float px, float py) const {
        return sdRoundBox(px, py, cx, cy, hx, hy, r);
    }
};

struct BoxOutlineSdf {
    float cx, cy, hx, hy, r, hw;
    float operator()(float px, float py) const {
        return fabsf(sdRoundBox(px, py, cx, cy, hx, hy, r)) - hw;
    }
};

inline void drawDestination(Canvas& c) {
    // Checkered finish flag on a left vertical flagpole (distinct from roundabouts on HUD & cluster).
    const float pole_gx = 78.0f;
    SegSdf pole = { c.X(pole_gx), c.Y(146.0f), c.X(pole_gx), c.Y(32.0f), c.S(3.8f), true };
    DiscSdf finial = { c.X(pole_gx), c.Y(27.0f), c.S(4.8f) };

    const float fx0 = 83.0f, fy0 = 34.0f;
    const float cell = 18.0f;
    const int cols = 4, rows = 3;
    const float fw = cell * cols, fh = cell * rows;
    const float fcx = c.X(fx0 + fw * 0.5f), fcy = c.Y(fy0 + fh * 0.5f);
    const float fhx = c.S(fw * 0.5f), fhy = c.S(fh * 0.5f);

    // Opaque dark backing so perspective curb lines behind the flag do not bleed through dark cells
    BoxSdf bgBox = { fcx, fcy, fhx, fhy, c.S(2.0f) };
    c.paintSdf(fx0 - 3, fy0 - 3, fx0 + fw + 3, fy0 + fh + 3, bgBox, 6, 12, 20, 0.92f, false);

    // 3x4 alternating bright white & muted slate checker cells
    for (int r = 0; r < rows; ++r) {
        for (int col = 0; col < cols; ++col) {
            float gx = fx0 + ((float)col + 0.5f) * cell;
            float gy = fy0 + ((float)r + 0.5f) * cell;
            BoxSdf cellBox = { c.X(gx), c.Y(gy), c.S(cell * 0.5f - 0.3f), c.S(cell * 0.5f - 0.3f), c.S(0.6f) };
            if (((r + col) & 1) == 0) {
                c.paintSdf(gx - 11, gy - 11, gx + 11, gy + 11, cellBox, 255, 255, 255, 1.0f, false);
            } else {
                c.paintSdf(gx - 11, gy - 11, gx + 11, gy + 11, cellBox, 38, 56, 74, 0.55f, false);
            }
        }
    }

    // Crisp outer border around the flag so outer dark cells stay sharp on transparent HUD glass
    BoxOutlineSdf border = { fcx, fcy, fhx, fhy, c.S(2.0f), c.S(1.25f) };
    c.paintSdf(fx0 - 5, fy0 - 5, fx0 + fw + 5, fy0 + fh + 5, border, 255, 255, 255, 0.95f, true);

    c.paintSdf(pole_gx - 10, 26, pole_gx + 10, 152, pole, 255, 255, 255, 1.0f, true);
    c.paintSdf(pole_gx - 10, 18, pole_gx + 10, 36, finial, 255, 176, 64, 1.0f, false);
}

inline void drawManeuver(Canvas& c, const RenderParams& p) {
    if (p.arrival || p.direction == kombi::DIR_DESTINATION) {
        drawDestination(c);
        return;
    }
    if (isRoundaboutDir(p.direction)) {
        drawRoundabout(c, p);
        return;
    }

    const int d = p.direction;
    const float hw = c.S(7.0f);

    // Straight ahead
    if (d == kombi::DIR_STRAIGHT || d <= 0) {
        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = c.X(111.0f); ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = c.X(111.0f); ba.stem.by = c.Y(44.0f);
        ba.stem.hw = hw; ba.stem.round_cap = false;
        ba.has_head = true;
        ba.head = makeArrowHead(c.X(111.0f), c.Y(44.0f), 0.0f, -1.0f, c.S(26.0f), c.S(19.5f));
        c.paintSdf(80, 10, 142, 154, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // Highway / Slip-lane Exit (dim straight continuation + bright 45-deg exit branch)
    if (d == kombi::DIR_HIGHWAY_OUT_R || d == kombi::DIR_HIGHWAY_OUT_L) {
        bool right = (d == kombi::DIR_HIGHWAY_OUT_R);
        float sgn = right ? 1.0f : -1.0f;
        float xMain = 111.0f - sgn * 10.0f;

        // Dim straight-ahead continuation above the split point
        SegSdf dim = { c.X(xMain), c.Y(96.0f), c.X(xMain), c.Y(24.0f), hw * 0.80f, true };
        c.paintSdf(70, 18, 152, 102, dim, 118, 151, 168, 0.24f, false);

        // Bright entry stem + 45-deg exit ramp arrow
        float ax = c.X(xMain), ay = c.Y(94.0f);
        float bx = c.X(xMain + sgn * 48.0f), by = c.Y(46.0f);
        float vx = bx - ax, vy = by - ay;
        float vlen = sqrtf(vx * vx + vy * vy);
        float ux = vx / vlen, uy = vy / vlen;

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = ax; ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = ax; ba.stem.by = ay;
        ba.stem.hw = hw; ba.stem.round_cap = true;
        ba.has_arm = true;
        ba.arm.ax = ax; ba.arm.ay = ay;
        ba.arm.bx = bx; ba.arm.by = by;
        ba.arm.hw = hw; ba.arm.round_cap = false;
        ba.has_head = true;
        ba.head = makeArrowHead(bx, by, ux, uy, c.S(24.0f), c.S(18.0f));
        c.paintSdf(24, 8, 198, 154, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // Symmetric Y-Forks (dim opposite diagonal branch + bright active diagonal branch)
    if (d == kombi::DIR_FORK_RIGHT || d == kombi::DIR_FORK_LEFT) {
        bool right = (d == kombi::DIR_FORK_RIGHT);
        float sgn = right ? 1.0f : -1.0f;

        // Dim unselected branch
        SegSdf dim1 = { c.X(111.0f), c.Y(148.0f), c.X(111.0f - sgn * 4.0f), c.Y(94.0f), hw * 0.82f, true };
        SegSdf dim2 = { c.X(111.0f - sgn * 4.0f), c.Y(94.0f), c.X(111.0f - sgn * 30.0f), c.Y(32.0f), hw * 0.82f, true };
        Union2Sdf dimU = { dim1, dim2 };
        c.paintSdf(55, 24, 167, 154, dimU, 118, 151, 168, 0.24f, false);

        // Active highlighted fork branch
        float ax = c.X(111.0f + sgn * 3.0f), ay = c.Y(94.0f);
        float bx = c.X(111.0f + sgn * 44.0f), by = c.Y(42.0f);
        float vx = bx - ax, vy = by - ay;
        float vlen = sqrtf(vx * vx + vy * vy);
        float ux = vx / vlen, uy = vy / vlen;

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = c.X(111.0f); ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = ax; ba.stem.by = ay;
        ba.stem.hw = hw; ba.stem.round_cap = true;
        ba.has_arm = true;
        ba.arm.ax = ax; ba.arm.ay = ay;
        ba.arm.bx = bx; ba.arm.by = by;
        ba.arm.hw = hw; ba.arm.round_cap = false;
        ba.has_head = true;
        ba.head = makeArrowHead(bx, by, ux, uy, c.S(24.0f), c.S(18.0f));
        c.paintSdf(28, 8, 196, 154, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // Highway merge / lane change (dim parallel lane + S-curve into up arrow)
    if (d == kombi::DIR_HIGHWAY_IN_R || d == kombi::DIR_HIGHWAY_IN_L ||
        d == kombi::DIR_LANE_CHANGE_R || d == kombi::DIR_LANE_CHANGE_L) {
        bool right = (d == kombi::DIR_HIGHWAY_IN_R || d == kombi::DIR_LANE_CHANGE_R);
        float sgn = right ? 1.0f : -1.0f;
        float xDst = 111.0f + sgn * 18.0f;
        float xSrc = 111.0f - sgn * 18.0f;

        SegSdf dim = { c.X(xDst), c.Y(148.0f), c.X(xDst), c.Y(36.0f), hw * 0.75f, true };
        c.paintSdf(70, 28, 152, 154, dim, 115, 195, 240, 0.28f, false);

        SegSdf s0 = { c.X(xSrc), c.Y(148.0f), c.X(xSrc), c.Y(112.0f), hw, true };
        SegSdf s1 = { c.X(xSrc), c.Y(112.0f), c.X(xDst), c.Y(76.0f), hw, true };
        Union2Sdf u01 = { s0, s1 };
        c.paintSdf(70, 68, 152, 154, u01, 255, 255, 255, 1.0f, true);

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = c.X(xDst); ba.stem.ay = c.Y(78.0f);
        ba.stem.bx = c.X(xDst); ba.stem.by = c.Y(42.0f);
        ba.stem.hw = hw; ba.stem.round_cap = false;
        ba.has_head = true;
        ba.head = makeArrowHead(c.X(xDst), c.Y(42.0f), 0.0f, -1.0f, c.S(24.0f), c.S(18.0f));
        c.paintSdf(70, 10, 156, 86, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // U-turn left / right
    if (d == kombi::DIR_UTURN_LEFT || d == kombi::DIR_UTURN_RIGHT) {
        bool left = (d == kombi::DIR_UTURN_LEFT);
        float gcx = 111.0f;
        float gR  = 25.0f;
        float xIn  = left ? (gcx + gR) : (gcx - gR);
        float xOut = left ? (gcx - gR) : (gcx + gR);

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = c.X(xIn); ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = c.X(xIn); ba.stem.by = c.Y(60.0f);
        ba.stem.hw = hw; ba.stem.round_cap = false;

        ba.has_arc = true;
        ba.cx = c.X(gcx); ba.cy = c.Y(60.0f); ba.R = c.S(gR); ba.hw = hw;
        ba.a0 = kPi; ba.sweep = kPi; // top semicircle (-pi -> 0 = pi -> 2*pi)
        ba.arc_round_caps = true;

        ba.has_arm = true;
        ba.arm.ax = c.X(xOut); ba.arm.ay = c.Y(60.0f);
        ba.arm.bx = c.X(xOut); ba.arm.by = c.Y(112.0f);
        ba.arm.hw = hw; ba.arm.round_cap = false;

        ba.has_head = true;
        ba.head = makeArrowHead(c.X(xOut), c.Y(112.0f), 0.0f, 1.0f, c.S(24.0f), c.S(18.0f));

        c.paintSdf(52, 22, 170, 154, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // Half left / right (45 deg)
    if (d == kombi::DIR_HALF_RIGHT || d == kombi::DIR_HALF_LEFT) {
        bool right = (d == kombi::DIR_HALF_RIGHT);
        float sgn = right ? 1.0f : -1.0f;
        float ax = c.X(111.0f - sgn * 4.0f), ay = c.Y(92.0f);
        float bx = c.X(111.0f + sgn * 45.0f), by = c.Y(43.0f);
        float vx = bx - ax, vy = by - ay;
        float vlen = sqrtf(vx * vx + vy * vy);
        float ux = vx / vlen, uy = vy / vlen;

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = ax; ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = ax; ba.stem.by = ay;
        ba.stem.hw = hw; ba.stem.round_cap = true;
        ba.has_arm = true;
        ba.arm.ax = ax; ba.arm.ay = ay;
        ba.arm.bx = bx; ba.arm.by = by;
        ba.arm.hw = hw; ba.arm.round_cap = false;
        ba.has_head = true;
        ba.head = makeArrowHead(bx, by, ux, uy, c.S(25.0f), c.S(18.5f));
        c.paintSdf(25, 10, 198, 154, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // Tight / sharp left / right (135 deg)
    if (d == kombi::DIR_TIGHT_RIGHT || d == kombi::DIR_TIGHT_LEFT) {
        bool right = (d == kombi::DIR_TIGHT_RIGHT);
        float sgn = right ? 1.0f : -1.0f;
        float gR = 19.0f;
        float xStem = 111.0f - sgn * 10.0f;
        float gcx = xStem + sgn * gR;
        float gcy = 56.0f;

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = c.X(xStem); ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = c.X(xStem); ba.stem.by = c.Y(gcy);
        ba.stem.hw = hw; ba.stem.round_cap = false;

        ba.has_arc = true;
        ba.cx = c.X(gcx); ba.cy = c.Y(gcy); ba.R = c.S(gR); ba.hw = hw;
        if (right) { ba.a0 = kPi; ba.sweep = 0.75f * kPi; }
        else       { ba.a0 = 1.25f * kPi; ba.sweep = 0.75f * kPi; }
        ba.arc_round_caps = true;

        float end_a = right ? (-0.25f * kPi) : (1.25f * kPi);
        float sx0 = ba.cx + ba.R * cosf(end_a), sy0 = ba.cy + ba.R * sinf(end_a);
        float ux = sgn * 0.70710678f, uy = 0.70710678f;
        float sx1 = sx0 + c.S(28.0f) * ux, sy1 = sy0 + c.S(28.0f) * uy;

        ba.has_arm = true;
        ba.arm.ax = sx0; ba.arm.ay = sy0;
        ba.arm.bx = sx1; ba.arm.by = sy1;
        ba.arm.hw = hw; ba.arm.round_cap = false;
        ba.has_head = true;
        ba.head = makeArrowHead(sx1, sy1, ux, uy, c.S(23.0f), c.S(17.5f));
        c.paintSdf(22, 24, 204, 154, ba, 255, 255, 255, 1.0f, true);
        return;
    }

    // Standard 90-deg turn RIGHT (7) or LEFT (6) with smooth rounded elbow
    {
        bool right = (d != kombi::DIR_LEFT);
        float sgn = right ? 1.0f : -1.0f;
        float xStem = 111.0f - sgn * 6.0f;
        float gR = 23.0f;
        float gcx = xStem + sgn * gR;
        float gcy = 76.0f;

        BentArrowSdf ba;
        ba.has_stem = true;
        ba.stem.ax = c.X(xStem); ba.stem.ay = c.Y(148.0f);
        ba.stem.bx = c.X(xStem); ba.stem.by = c.Y(gcy);
        ba.stem.hw = hw; ba.stem.round_cap = false;

        ba.has_arc = true;
        ba.cx = c.X(gcx); ba.cy = c.Y(gcy); ba.R = c.S(gR); ba.hw = hw;
        ba.a0 = right ? kPi : (1.5f * kPi);
        ba.sweep = 0.5f * kPi;
        ba.arc_round_caps = false;

        float arm_y = ba.cy - ba.R;
        float arm_x0 = ba.cx;
        float arm_x1 = c.X(111.0f + sgn * 57.0f);
        ba.has_arm = true;
        ba.arm.ax = arm_x0; ba.arm.ay = arm_y;
        ba.arm.bx = arm_x1; ba.arm.by = arm_y;
        ba.arm.hw = hw; ba.arm.round_cap = false;

        ba.has_head = true;
        ba.head = makeArrowHead(arm_x1, arm_y, sgn, 0.0f, c.S(27.0f), c.S(20.0f));
        c.paintSdf(14, 18, 208, 154, ba, 255, 255, 255, 1.0f, true);
    }
}

// The native lane model has one highlight per lane. In GS3 compose the
// permitted branches first, then place the recommendation above them.
inline void drawLaneBranch(Canvas& c, float x, int dir, bool take) {
    const bool straight = dir == kombi::DIR_STRAIGHT;
    const bool slight = dir == kombi::DIR_HALF_LEFT || dir == kombi::DIR_HALF_RIGHT;
    const float side = dir == kombi::DIR_LEFT || dir == kombi::DIR_HALF_LEFT ? -1.0f : 1.0f;
    const float dx = straight ? 0 : side * (slight ? 0.707107f : 1);
    const float dy = straight ? -1 : (slight ? -0.707107f : 0);
    const float y = straight ? 117 : (slight ? 132 : 129);
    const float length = straight ? 0 : (slight ? 9 : 6);
    const float hw = c.S(take ? 2.35f : 1.85f);
    BentArrowSdf a;
    a.has_stem = true;
    a.stem.ax = a.stem.bx = c.X(x);
    a.stem.ay = c.Y(145); a.stem.by = c.Y(y);
    a.stem.hw = hw; a.stem.round_cap = true;
    a.has_arm = !straight;
    a.arm.ax = c.X(x); a.arm.ay = c.Y(y);
    a.arm.bx = c.X(x + dx*length); a.arm.by = c.Y(y + dy*length);
    a.arm.hw = hw; a.arm.round_cap = true;
    a.has_head = true;
    a.head = makeArrowHead(a.arm.bx, a.arm.by, dx, dy, c.S(straight ? 7 : 5), c.S(5.75f));
    const uint8_t light = take ? 255 : 140;
    c.paintSdf(x-12, 109, x+12, 149, a, light, light, light, 1, false);
}

inline void drawLaneRow(Canvas& c, const kombi::Lanes& lanes) {
    if (lanes.empty() || lanes.size() > kombi::LANE_MAX) return;
    const float pitch = minf(34, 192.0f / lanes.size());
    for (size_t i=0; i<lanes.size(); ++i) {
        const float x = 103 + (i - (lanes.size()-1)*0.5f) * pitch;
        for (int d=1; d<=7; ++d)
            if (lanes[i].extra & (1u << d)) drawLaneBranch(c, x, d, false);
        drawLaneBranch(c, x, lanes[i].arrow, lanes[i].kind == kombi::LANE_TAKE);
    }
}

// Layer 3: BMW Junction-View vertical countdown progress bar on the right side (x=231..246, y=26..98).
inline void drawCountdownBar(Canvas& c, float bar_ratio) {
    float ratio = clampf(bar_ratio, 0.0f, 1.0f);
    const float gx = 231.0f, gy = 26.0f, gw = 15.0f, gh = 72.0f;
    const float cx = c.X(gx + gw * 0.5f), cy = c.Y(gy + gh * 0.5f);
    const float hx = c.S(gw * 0.5f), hy = c.S(gh * 0.5f);
    const float rad = c.S(3.8f);

    // Subtle track frame + faint interior
    int ix0 = maxf(0.0f, floorf(cx - hx - 3.0f));
    int iy0 = maxf(0.0f, floorf(cy - hy - 3.0f));
    int ix1 = minf((float)(c.w - 1), ceilf(cx + hx + 3.0f));
    int iy1 = minf((float)(c.h - 1), ceilf(cy + hy + 3.0f));

    for (int py = iy0; py <= iy1; ++py) {
        uint8_t* row = c.buf + py * c.stride;
        float fy = (float)py + 0.5f;
        for (int px = ix0; px <= ix1; ++px) {
            float fx = (float)px + 0.5f;
            float sd = sdRoundBox(fx, fy, cx, cy, hx, hy, rad);
            if (sd < 0.8f) {
                float in_cov = aaCoverage(sd);
                blendBgra(row + px * 4, 255, 195, 130, 0.07f * in_cov);
            }
            float border_sd = fabsf(sd) - c.S(0.75f);
            if (border_sd < 0.8f) {
                float b_cov = aaCoverage(border_sd);
                blendBgra(row + px * 4, 255, 176, 98, 0.62f * b_cov);
            }
        }
    }

    // 25%, 50%, 75% tick marks on the left edge of the track
    for (int k = 1; k <= 3; ++k) {
        float ty = c.Y(gy + gh * (0.25f * (float)k));
        SegSdf tk = { cx - hx - c.S(4.0f), ty, cx - hx - c.S(0.8f), ty, c.S(0.65f), true };
        c.paintSdf(gx - 6.0f, gy + gh * 0.25f * k - 3.0f, gx + 1.0f, gy + gh * 0.25f * k + 3.0f,
                   tk, 255, 179, 102, 0.45f, false);
    }

    if (ratio <= 0.0f) return;

    // Keep the top fixed while the lower edge rises towards the turn.
    const float pad = c.S(2.6f);
    const float inner_top = (cy - hy) + pad;
    const float inner_bot = (cy + hy) - pad;
    const float max_fill_h = maxf(2.0f, inner_bot - inner_top);
    // Keep a visible amber segment even for the last positive reading.
    const float fill_h = minf(max_fill_h, maxf(c.S(7.0f), max_fill_h * ratio));
    const float fill_bot = inner_top + fill_h;
    const float fcy = 0.5f * (inner_top + fill_bot);
    const float fhx = maxf(1.5f, hx - pad);
    const float fhy = 0.5f * fill_h;
    const float frad = minf(c.S(2.2f), minf(fhx, fhy));

    int fy0 = maxf(0.0f, floorf(inner_top - 2.0f));
    int fy1 = minf((float)(c.h - 1), ceilf(fill_bot + 2.0f));
    for (int py = fy0; py <= fy1; ++py) {
        uint8_t* row = c.buf + py * c.stride;
        float fy = (float)py + 0.5f;
        // Gradient: bottom #FF6818 (255,104,24) -> top #FFB84D (255,184,77)
        float vt = clampf((inner_bot - fy) / max_fill_h, 0.0f, 1.0f);
        uint8_t gr = 255;
        uint8_t gg = (uint8_t)(104.0f + 80.0f * vt + 0.5f);
        uint8_t gb = (uint8_t)(24.0f + 53.0f * vt + 0.5f);
        bool near_cap = fabsf(fy - fill_bot) <= c.S(1.3f);

        for (int px = ix0; px <= ix1; ++px) {
            float fx = (float)px + 0.5f;
            float sd = sdRoundBox(fx, fy, cx, fcy, fhx, fhy, frad);
            if (sd < 0.8f) {
                float cov = aaCoverage(sd);
                if (near_cap) {
                    blendBgra(row + px * 4, 255, 240, 215, cov * 0.95f);
                } else {
                    blendBgra(row + px * 4, gr, gg, gb, cov);
                }
            }
        }
    }
}

} // namespace detail

// Prefer the native BMW row even in GS3. Only replace it when a distinct
// branch is present and the entire row can be drawn without ambiguity.
inline bool canDrawLanes(const kombi::Lanes& lanes) {
    if (lanes.empty() || lanes.size() > kombi::LANE_MAX) return false;
    const unsigned allowed = (1u << kombi::DIR_STRAIGHT) | (1u << kombi::DIR_LEFT) |
        (1u << kombi::DIR_RIGHT) | (1u << kombi::DIR_HALF_LEFT) | (1u << kombi::DIR_HALF_RIGHT);
    bool take = false, combined = false;
    for (size_t i=0; i<lanes.size(); ++i) {
        const kombi::Lane& l = lanes[i];
        if (l.arrow > 7 || !(allowed & (1u << l.arrow)) || (l.extra & ~allowed)) return false;
        if (l.kind != kombi::LANE_TAKE && l.kind != kombi::LANE_OTHER) return false;
        unsigned mask = l.extra | (1u << l.arrow);
        if (mask & (mask - 1)) combined = true;
        if (((mask & (1u << kombi::DIR_LEFT)) && (mask & (1u << kombi::DIR_HALF_LEFT))) ||
            ((mask & (1u << kombi::DIR_RIGHT)) && (mask & (1u << kombi::DIR_HALF_RIGHT)))) return false;
        if (l.kind == kombi::LANE_TAKE) take = true;
    }
    return take && combined;
}

// BGRA8888 inset, row_stride >= inset_w*4.
inline void renderInsetBgra(uint8_t* dst, int inset_w, int inset_h, int row_stride,
                            const RenderParams& params) {
    if (!dst || inset_w <= 0 || inset_h <= 0 || row_stride < inset_w * 4) return;
    detail::Canvas c(dst, inset_w, inset_h, row_stride);
    c.clearOpaqueBlack();
    const bool row = !params.arrival && canDrawLanes(params.lanes);
    detail::Canvas arrow = c;
    arrow.sc *= row ? 0.68f : 0.80f;
    arrow.ox = c.X(111) - arrow.S(111);
    arrow.oy = c.Y(row ? 55 : 80) - arrow.S(80);
    detail::drawPerspectiveLane(arrow);
    detail::drawManeuver(arrow, params);
    if (row) detail::drawLaneRow(c, params.lanes);
    detail::drawCountdownBar(c, params.bar_ratio);
}

// Writes a complete 800x480 QNX Screen Display 1 backing buffer:
//   - Row 0: 84-byte G30 BGRA metadata (picture_seq + plane) followed by transparent zeros,
//   - Rows [1 .. inset_h]: rendered inset in [0 .. inset_w-1] and zeros outside,
//   - Remaining rows: zeros.
// When blank_only=true, clears the inset to opaque black (zero HUD light) while keeping valid metadata.
inline bool renderBackingFrameBgra(uint8_t* backing, int backing_w, int backing_h, int stride,
                                   uint16_t picture_seq, unsigned meta_profile,
                                   int inset_w, int inset_h,
                                   const RenderParams& params, bool blank_only = false) {
    if (!backing || backing_w < 277 || backing_h < 162 || stride < backing_w * 4) return false;
    if (inset_w <= 0 || inset_w > backing_w || inset_h <= 0 || (int)kContentY + inset_h > backing_h) {
        return false;
    }

    // Clear row 0 and write the 84-byte G30 metadata header
    memset(backing, 0, (size_t)backing_w * 4);
    if (!encodeG30MetadataBgra(backing, picture_seq, meta_profile)) return false;

    for (int y = 1; y < backing_h; ++y) {
        memset(backing + (size_t)y * (size_t)stride, 0, (size_t)backing_w * 4);
    }

    uint8_t* inset_base = backing + (size_t)kContentY * (size_t)stride;
    if (blank_only) {
        for (int y = 0; y < inset_h; ++y) {
            uint8_t* row = inset_base + (size_t)y * (size_t)stride;
            for (int x = 0; x < inset_w; ++x) {
                row[x * 4 + 3] = 255;
            }
        }
        return true;
    }

    renderInsetBgra(inset_base, inset_w, inset_h, stride, params);
    return true;
}

} // namespace hg
} // namespace cp

#endif
