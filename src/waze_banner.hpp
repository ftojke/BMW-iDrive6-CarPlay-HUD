// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI: clean-room C++98 Waze CarPlay banner recognizer & temporal tracker.
//
// Reads Waze's on-screen turn banner from a framebuffer capture (1440x540 native NBT Evo, or
// proportionally scaled to any display resolution) in BOTH:
//   - Layout 0: Full-screen Waze (top-left solid black banner, light ink)
//   - Layout 1: CarPlay Dashboard split-screen (top-right frosted widget, auto light/dark ink)
//
// Outputs BMW KOMBI vocabulary (cp::kombi::Direction / Unit). Pure header-only C++98 with zero
// QNX/OS dependencies so it compiles and unit-tests identically on host PC and QNX 6.5 ARMv7.
#ifndef CP_WAZE_BANNER_HPP
#define CP_WAZE_BANNER_HPP

#include "kombi_defs.hpp"
#include "waze_font_data.hpp"

#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <algorithm>
#include <string>
#include <vector>

namespace cp {
namespace waze {

enum PixelFmt {
    FMT_BGRX = 0, // QNX 6.5 SCREEN_FORMAT_RGBA8888 (B, G, R, X in memory)
    FMT_RGB  = 1  // P6 PPM (R, G, B in memory)
};

struct FrameView {
    const uint8_t* data;
    int width;
    int height;
    int stride;
    PixelFmt fmt;

    FrameView() : data(0), width(0), height(0), stride(0), fmt(FMT_BGRX) {}
    FrameView(const uint8_t* d, int w, int h, int s, PixelFmt f)
        : data(d), width(w), height(h), stride(s), fmt(f) {}
};

struct ParsedBanner {
    bool valid;
    int  layout;          // 0 = full-screen top-left, 1 = dashboard top-right
    int  direction;       // cp::kombi::Direction
    int  roundabout_exit; // 1..9 if parsed inside roundabout ring, else 0
    bool arrival;
    int  unit;            // cp::kombi::Unit
    int  distance_m;      // approximate metres (diagnostics)
    std::string dist_text;// formatted number without unit ("260", "1.2")
    std::string road;     // UTF-8 street name ("Prvomajska")
    kombi::Lanes lanes;    // left to right, one selected branch per lane
    float dist_score;     // average glyph NCC score [0..1]
    float street_score;   // average glyph NCC score [0..1]
    float icon_angle;     // diagnostic exit angle in degrees

    ParsedBanner()
        : valid(false), layout(-1), direction(kombi::DIR_STRAIGHT), roundabout_exit(0),
          arrival(false), unit(kombi::U_M), distance_m(0),
          dist_score(0.0f), street_score(0.0f), icon_angle(0.0f) {}
};

namespace detail {

inline void pixelRGB(const FrameView& f, int x, int y, int& r, int& g, int& b) {
    if (x < 0) x = 0; else if (x >= f.width) x = f.width - 1;
    if (y < 0) y = 0; else if (y >= f.height) y = f.height - 1;
    if (f.fmt == FMT_BGRX) {
        const uint8_t* p = f.data + (size_t)y * (size_t)f.stride + (size_t)x * 4;
        b = p[0]; g = p[1]; r = p[2];
    } else {
        const uint8_t* p = f.data + (size_t)y * (size_t)f.stride + (size_t)x * 3;
        r = p[0]; g = p[1]; b = p[2];
    }
}

inline int pixelLumaSat(const FrameView& f, int x, int y, int& sat) {
    int r, g, b;
    pixelRGB(f, x, y, r, g, b);
    int mx = r > g ? (r > b ? r : b) : (g > b ? g : b);
    int mn = r < g ? (r < b ? r : b) : (g < b ? g : b);
    sat = mx - mn;
    return (r * 299 + g * 587 + b * 114) / 1000;
}

struct Box {
    int x0, y0, x1, y1;
    int px_count;
    Box() : x0(0), y0(0), x1(0), y1(0), px_count(0) {}
    Box(int a, int b, int c, int d, int n) : x0(a), y0(b), x1(c), y1(d), px_count(n) {}
};

struct BoxSortX {
    bool operator()(const Box& a, const Box& b) const { return a.x0 < b.x0; }
};

// Sample for blue-grey snow on a black card. Rain streaks and tinted
// transitions can cross letters too, so don't filter on saturation alone.
inline bool hasSnow(const FrameView& f, int x0, int y0, int x1, int y1) {
    int hits = 0;
    for (int y = y0; y <= y1; y += 3) {
        for (int x = x0; x <= x1; x += 3) {
            int r, g, b;
            pixelRGB(f, x, y, r, g, b);
            if (r > 145 && r < 242 && r < g && g < b && b - r >= 5 && b - r <= 13) {
                if (++hits >= 10) return true;
            }
        }
    }
    return false;
}

inline bool snowPixel(int luma, int sat) {
    return luma < 245 && sat >= 5 && sat <= 14;
}

// Match a single cropped soft-intensity glyph against a template table.
inline float matchGlyph(const std::vector<float>& soft, int rw,
                        int x0, int y0, int x1, int y1,
                        float cap_top, float baseline, float cap_h,
                        const GlyphTemplate* tmpls, int count,
                        const char** best_utf8,
                        bool digits_only) {
    int gw = x1 - x0 + 1;
    int gh = y1 - y0 + 1;
    if (gw <= 0 || gh <= 0) { *best_utf8 = "?"; return -9.0f; }

    float raw[kGlyphPixels];
    float grid[kGlyphPixels];
    float sum = 0.0f;
    for (int gy = 0; gy < kGlyphGrid; ++gy) {
        float fy = (gh > 1) ? ((float)gy * (float)(gh - 1) / (float)(kGlyphGrid - 1)) : 0.0f;
        int iy0 = (int)fy;
        int iy1 = (iy0 + 1 < gh) ? (iy0 + 1) : iy0;
        float wy = fy - (float)iy0;
        for (int gx = 0; gx < kGlyphGrid; ++gx) {
            float fx = (gw > 1) ? ((float)gx * (float)(gw - 1) / (float)(kGlyphGrid - 1)) : 0.0f;
            int ix0 = (int)fx;
            int ix1 = (ix0 + 1 < gw) ? (ix0 + 1) : ix0;
            float wx = fx - (float)ix0;

            float v00 = soft[(y0 + iy0) * rw + (x0 + ix0)];
            float v10 = soft[(y0 + iy0) * rw + (x0 + ix1)];
            float v01 = soft[(y0 + iy1) * rw + (x0 + ix0)];
            float v11 = soft[(y0 + iy1) * rw + (x0 + ix1)];
            float v = (v00 * (1.0f - wx) + v10 * wx) * (1.0f - wy) +
                      (v01 * (1.0f - wx) + v11 * wx) * wy;
            raw[gy * kGlyphGrid + gx] = v;
            grid[gy * kGlyphGrid + gx] = v;
            sum += v;
        }
    }

    float mean = sum / (float)kGlyphPixels;
    float norm2 = 0.0f;
    for (int i = 0; i < kGlyphPixels; ++i) {
        grid[i] -= mean;
        norm2 += grid[i] * grid[i];
    }

    float aspect = (float)gw / (float)(gh > 0 ? gh : 1);
    float h_rel   = (float)gh / cap_h;
    float top_rel = ((float)y0 - cap_top) / cap_h;
    float bot_rel = ((float)y1 - baseline) / cap_h;

    // Solid-rectangle glyphs ('I'/'l', '-', '.') have almost no internal contrast
    // once cropped to ink bounds, so zero-mean NCC can fail or depend on 1px AA edges.
    if (!digits_only) {
        if (aspect < 0.36f && h_rel > 0.70f && fabsf(top_rel) < 0.25f && fabsf(bot_rel) < 0.20f) {
            float min_row = 1.0f;
            for (int gy = 1; gy <= 14; ++gy) {
                float rsum = 0.0f;
                for (int gx = 4; gx <= 11; ++gx) rsum += raw[gy * kGlyphGrid + gx];
                float rmean = rsum / 8.0f;
                if (rmean < min_row) min_row = rmean;
            }
            if (min_row >= 0.50f) {
                for (int t = 0; t < count; ++t) {
                    if (tmpls[t].utf8[0] == 'I' && tmpls[t].utf8[1] == '\0') {
                        *best_utf8 = tmpls[t].utf8;
                        return 0.85f;
                    }
                }
            }
        }
        if (norm2 < 1e-4f) {
            const char* solid_ch = 0;
            if (aspect > 1.5f && h_rel < 0.35f) solid_ch = "-";
            else if (aspect > 0.65f && aspect < 1.5f && h_rel < 0.35f && top_rel > 0.55f) solid_ch = ".";
            if (solid_ch) {
                for (int t = 0; t < count; ++t) {
                    if (tmpls[t].utf8[0] == solid_ch[0] && tmpls[t].utf8[1] == '\0') {
                        *best_utf8 = tmpls[t].utf8;
                        return 0.80f;
                    }
                }
            }
        }
    }

    if (norm2 < 1e-6f) { *best_utf8 = "?"; return -9.0f; }
    float inv_norm = 1.0f / sqrtf(norm2);
    float log_a   = logf(aspect > 0.1f ? aspect : 0.1f);

    const char* best_ch = "?";
    float best_score = -9.0f;
    float score_3 = -9.0f, score_8 = -9.0f, score_9 = -9.0f;
    const char* ptr_3 = 0;
    const char* ptr_8 = 0;
    const char* ptr_9 = 0;

    for (int t = 0; t < count; ++t) {
        const GlyphTemplate& gt = tmpls[t];
        if (digits_only) {
            char c0 = gt.utf8[0];
            if (c0 < '1' || c0 > '9' || gt.utf8[1] != '\0') continue;
        }
        float dot = 0.0f;
        for (int i = 0; i < kGlyphPixels; ++i) {
            dot += grid[i] * (float)gt.vec[i];
        }
        float ncc = (dot * inv_norm) / (gt.norm > 1e-4f ? gt.norm : 1.0f);
        float ta = gt.aspect > 0.1f ? gt.aspect : 0.1f;
        float pen = fabsf(log_a - logf(ta)) * 0.25f;
        if (!digits_only) {
            pen += fabsf(h_rel - gt.h_rel) * 0.35f +
                   fabsf(top_rel - gt.top_rel) * 0.25f +
                   fabsf(bot_rel - gt.bot_rel) * 0.30f;
        }
        float s = ncc - pen;
        if (gt.utf8[0] == '3' && gt.utf8[1] == '\0') { score_3 = s; ptr_3 = gt.utf8; }
        if (gt.utf8[0] == '8' && gt.utf8[1] == '\0') { score_8 = s; ptr_8 = gt.utf8; }
        if (gt.utf8[0] == '9' && gt.utf8[1] == '\0') { score_9 = s; ptr_9 = gt.utf8; }
        if (s > best_score) {
            best_score = s;
            best_ch = gt.utf8;
        }
    }

    // Structural '3' vs '8' vs '9' disambiguation using left-wall ink density:
    //   - '8': closed left wall in both upper (rows 4..5) and lower (rows 10..11) bands
    //   - '9': closed left wall in upper band (rows 3..6), open in lower band (rows 10..12)
    //   - '3': open on the left in both bands
    if (best_ch[1] == '\0' && (best_ch[0] == '3' || best_ch[0] == '8' || best_ch[0] == '9')) {
        float ul = 0.0f, ll = 0.0f;
        for (int gx = 0; gx < 3; ++gx) {
            ul += raw[4 * kGlyphGrid + gx] + raw[5 * kGlyphGrid + gx];
            ll += raw[10 * kGlyphGrid + gx] + raw[11 * kGlyphGrid + gx];
        }
        ul /= 6.0f;
        ll /= 6.0f;
        if (ptr_9 && ptr_3 && (best_ch[0] == '3' || best_ch[0] == '9') && fabsf(score_9 - score_3) < 0.25f) {
            if (ul > 0.52f && ll < 0.45f) {
                best_ch = ptr_9;
                if (score_9 > best_score) best_score = score_9;
            } else if (ul < 0.38f) {
                best_ch = ptr_3;
                if (score_3 > best_score) best_score = score_3;
            }
        } else if (ptr_3 && ptr_8 && (best_ch[0] == '3' || best_ch[0] == '8') && fabsf(score_3 - score_8) < 0.25f) {
            if (ul < 0.38f && ll < 0.55f) {
                best_ch = ptr_3;
                if (score_3 > best_score) best_score = score_3;
            } else if (ul > 0.45f && ll > 0.65f) {
                best_ch = ptr_8;
                if (score_8 > best_score) best_score = score_8;
            }
        }
    }

    *best_utf8 = best_ch;
    return best_score;
}

// Repair mid-word sans-serif 'I' -> 'l' misreads in street names (e.g. "BuIevar" -> "Bulevar"),
// while preserving word-initial 'I' ("Ibarska") and uppercase acronyms/numerals ("II", "III", "A1").
// Also strip stray snow-overlay punctuation tokens at the edges (e.g. "Bayly St W . .").
inline void repairStreetText(std::string& s) {
    bool prev_lower = false;
    for (size_t i = 0; i < s.size(); ) {
        unsigned char c = (unsigned char)s[i];
        if (c < 0x80) {
            bool next_lower = (i + 1 < s.size()) &&
                              ((unsigned char)s[i + 1] >= 'a' && (unsigned char)s[i + 1] <= 'z');
            bool prev_upper = (i > 0) &&
                              ((unsigned char)s[i - 1] >= 'A' && (unsigned char)s[i - 1] <= 'Z');
            if (c == 'I' && (prev_lower || (prev_upper && next_lower))) {
                s[i] = 'l';
                prev_lower = true;
            } else {
                prev_lower = (c >= 'a' && c <= 'z');
            }
            ++i;
        } else if ((c == 0xC4 || c == 0xC5) && i + 1 < s.size()) {
            // UTF-8 Latin Extended-A lowercase Serbian diacritics: č(C4 8D) ć(C4 87) đ(C4 91) š(C5 A1) ž(C5 BE)
            unsigned char c1 = (unsigned char)s[i + 1];
            prev_lower = (c == 0xC4 && (c1 == 0x8D || c1 == 0x87 || c1 == 0x91)) ||
                         (c == 0xC5 && (c1 == 0xA1 || c1 == 0xBE));
            i += 2;
        } else {
            prev_lower = false;
            ++i;
            while (i < s.size() && (((unsigned char)s[i] & 0xC0) == 0x80)) ++i;
        }
    }

    // Strip leading stray dots/spaces/dashes caused by overlay particles
    while (!s.empty() && (s[0] == ' ' || s[0] == '.' || s[0] == ',' || s[0] == '-')) {
        s.erase(0, 1);
    }
    // Strip trailing stray dots/dashes/spaces (e.g. "Bayly St W . .", "Kingston -")
    while (!s.empty()) {
        char last = s[s.size() - 1];
        if (last == ' ' || last == '.' || last == ',' || last == '-') {
            s.erase(s.size() - 1, 1);
        } else {
            break;
        }
    }

    // Waze renders compass labels in small caps. Only repair mixed case
    // within these labels, preserving "East" and names such as "Easton".
    for (size_t start = 0; start < s.size(); ) {
        size_t end = s.find(' ', start);
        if (end == std::string::npos) end = s.size();
        std::string word = s.substr(start, end - start);
        int capitals = 0;
        for (size_t j = 0; j < word.size(); ++j) {
            char c = word[j];
            if (c >= 'A' && c <= 'Z') ++capitals;
            if (c >= 'a' && c <= 'z') word[j] = c - 'a' + 'A';
            // Only substitute a zero between two digits (e.g. 4o1).
            if ((c == 'o' || c == 'O') && j > 0 && j + 1 < word.size() &&
                word[j - 1] >= '0' && word[j - 1] <= '9' && word[j + 1] >= '0' && word[j + 1] <= '9')
                s[start + j] = '0';
        }
        if (capitals >= 2 && (word == "EAST" || word == "WEST" || word == "NORTH" || word == "SOUTH"))
            s.replace(start, word.size(), word);
        // A Dutch street suffix in a small mixed-case banner. Require the
        // entire suffix and several anomalous capitals before resolving
        // b/D, d/O and i/l. Never apply these substitutions to arbitrary names.
        if (word.size() >= 11 && capitals >= 3) {
            size_t k = end - 11;
            const char* suffix = "bindingsweg";
            bool match = true;
            for (size_t j = 0; j < 11; ++j) {
                char c = s[k+j];
                if (c == suffix[j] || (c == 'D' && j == 0) || (c == 'O' && j == 3) ||
                    (c == 'l' && (j == 1 || j == 4)) || c == suffix[j]-32) continue;
                match = false;
                break;
            }
            if (match && k > start) s.replace(k, 11, suffix);
        }
        start = end + 1;
    }
}

// OCR a single horizontal line ROI. Returns recognized UTF-8 string and average glyph score.
inline std::string ocrLine(const FrameView& f, int rx0, int ry0, int rw, int rh,
                           bool dark_bg, int bg,
                           const GlyphTemplate* tmpls, int tmpl_count,
                           bool is_street, float& avg_score, bool snow = false) {
    avg_score = 0.0f;
    if (rw <= 4 || rh <= 4) return std::string();
    if (rx0 < 0) { rw += rx0; rx0 = 0; }
    if (ry0 < 0) { rh += ry0; ry0 = 0; }
    if (rx0 + rw > f.width) rw = f.width - rx0;
    if (ry0 + rh > f.height) rh = f.height - ry0;
    if (rw <= 4 || rh <= 4) return std::string();

    std::vector<float> soft((size_t)(rw * rh), 0.0f);
    std::vector<uint8_t> ink((size_t)(rw * rh), 0);

    float denom = dark_bg ? (float)(255 - bg > 1 ? 255 - bg : 1) : (float)(bg > 1 ? bg : 1);
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            int sat = 0;
            int L = pixelLumaSat(f, rx0 + x, ry0 + y, sat);
            if (snow && snowPixel(L, sat)) continue;
            float v = dark_bg ? ((float)(L - bg) / denom) : ((float)(bg - L) / denom);
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            soft[y * rw + x] = v;
            if (v > 0.42f && sat < 85) ink[y * rw + x] = 1;
        }
    }

    // 8-connected components
    std::vector<uint8_t> vis((size_t)(rw * rh), 0);
    std::vector<int> qx, qy;
    qx.reserve(256); qy.reserve(256);
    std::vector<Box> ccs;

    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            if (!ink[y * rw + x] || vis[y * rw + x]) continue;
            qx.clear(); qy.clear();
            qx.push_back(x); qy.push_back(y);
            vis[y * rw + x] = 1;
            int bx0 = x, bx1 = x, by0 = y, by1 = y;
            size_t head = 0;
            while (head < qx.size()) {
                int cx = qx[head], cy = qy[head];
                ++head;
                if (cx < bx0) bx0 = cx;
                if (cx > bx1) bx1 = cx;
                if (cy < by0) by0 = cy;
                if (cy > by1) by1 = cy;
                for (int dy = -1; dy <= 1; ++dy) {
                    int ny = cy + dy;
                    if (ny < 0 || ny >= rh) continue;
                    for (int dx = -1; dx <= 1; ++dx) {
                        int nx = cx + dx;
                        if (nx < 0 || nx >= rw) continue;
                        if (ink[ny * rw + nx] && !vis[ny * rw + nx]) {
                            vis[ny * rw + nx] = 1;
                            qx.push_back(nx);
                            qy.push_back(ny);
                        }
                    }
                }
            }
            if (head >= 3) {
                int bw = bx1 - bx0 + 1;
                int bh = by1 - by0 + 1;
                if (bw > rw - 6 && bh < 4) continue;
                ccs.push_back(Box(bx0, by0, bx1, by1, (int)head));
            }
        }
    }
    if (ccs.empty()) return std::string();

    std::sort(ccs.begin(), ccs.end(), BoxSortX());

    // Exclude the entire shield or exit plaque, including disconnected
    // lettering and arrows inside it, before estimating the text baseline.
    if (is_street) {
        int shield_right = -1;
        size_t keep = 0;
        for (size_t i = 0; i < ccs.size(); ++i) {
            const Box& b = ccs[i];
            int bw = b.x1 - b.x0 + 1, bh = b.y1 - b.y0 + 1;
            if (b.x1 <= shield_right) continue;
            bool solid = bw > 34 && bh > 24 && b.px_count > 0.65f * bw * bh;
            bool badge = bw >= 29 && bh >= 29 && (b.px_count > bw * bh / 2 || bw > 2 * bh);
            if (solid || badge) {
                shield_right = b.x1;
                continue;
            }
            ccs[keep++] = b;
        }
        ccs.resize(keep);
        if (ccs.empty()) return std::string();
    }

    // Pre-estimate baseline and cap_top from tall glyph bodies so floating snow/overlay
    // particles (typically 4..10 px round dots) can be rejected before vertical merging.
    std::vector<int> tall_y1, tall_y0;
    int min_tall_h = is_street ? 12 : 16;
    for (size_t i = 0; i < ccs.size(); ++i) {
        int gh = ccs[i].y1 - ccs[i].y0 + 1;
        if (gh >= min_tall_h) {
            tall_y1.push_back(ccs[i].y1);
            tall_y0.push_back(ccs[i].y0);
        }
    }
    if (tall_y1.empty()) {
        for (size_t i = 0; i < ccs.size(); ++i) {
            int gh = ccs[i].y1 - ccs[i].y0 + 1;
            if (gh >= 10) {
                tall_y1.push_back(ccs[i].y1);
                tall_y0.push_back(ccs[i].y0);
            }
        }
    }
    float est_baseline = 0.0f, est_cap_top = 0.0f, est_cap_h = 16.0f;
    bool has_est_line = !tall_y1.empty();
    if (has_est_line) {
        std::sort(tall_y1.begin(), tall_y1.end());
        std::sort(tall_y0.begin(), tall_y0.end());
        est_baseline = (float)tall_y1[tall_y1.size() / 2];
        est_cap_top  = (float)tall_y0[0];
        est_cap_h    = est_baseline - est_cap_top;
        if (est_cap_h < 12.0f) est_cap_h = 12.0f;
    }

    // Separate main glyph bodies from small accent/punctuation/particle components.
    // Only merge small marks strictly ABOVE a letter stem (dots on i/j, Serbian čćšž);
    // never merge particles below a glyph or above wide distance digits.
    std::vector<Box> merged;
    std::vector<Box> smalls;
    for (size_t i = 0; i < ccs.size(); ++i) {
        const Box& b = ccs[i];
        int bw = b.x1 - b.x0 + 1;
        int bh = b.y1 - b.y0 + 1;
        if (bw <= 12 && bh <= 11) {
            smalls.push_back(b);
        } else {
            merged.push_back(b);
        }
    }

    for (size_t i = 0; i < smalls.size(); ++i) {
        const Box& b = smalls[i];
        int bw = b.x1 - b.x0 + 1;
        int bh = b.y1 - b.y0 + 1;
        bool did = false;

        // Try merging strictly ABOVE an existing glyph stem (dot on i/j, diacritic on čćšž)
        for (size_t j = 0; j < merged.size(); ++j) {
            Box& m = merged[j];
            int mw = m.x1 - m.x0 + 1;
            // In distance line, only narrow 'i' in "mi" has an upper dot; never merge onto digits/wide letters
            if (!is_street && mw > 12) continue;
            if (b.y1 > m.y0) continue; // strictly above only (never merge snow below a glyph!)
            int vgap = m.y0 - b.y1;
            int max_vgap = is_street ? 6 : 8;
            if (vgap > max_vgap) continue;
            int ov = (b.x1 < m.x1 ? b.x1 : m.x1) - (b.x0 > m.x0 ? b.x0 : m.x0) + 1;
            int minw = mw < bw ? mw : bw;
            if (ov >= (int)(0.50f * (float)minw)) {
                if (b.x0 < m.x0) m.x0 = b.x0;
                if (b.y0 < m.y0) m.y0 = b.y0;
                if (b.x1 > m.x1) m.x1 = b.x1;
                if (b.y1 > m.y1) m.y1 = b.y1;
                m.px_count += b.px_count;
                did = true;
                break;
            }
        }
        if (did) continue;

        // Keep standalone small CC only if it matches real punctuation geometry (not a floating snowflake)
        if (has_est_line) {
            bool on_baseline = (fabsf((float)b.y1 - est_baseline) <= 5.0f) &&
                               ((float)b.y0 >= est_baseline - 0.38f * est_cap_h);
            bool is_hyphen = is_street && (bw >= 6 && bh <= 5 && (float)bw >= 1.6f * (float)bh) &&
                             ((float)b.y0 >= est_cap_top + 0.25f * est_cap_h) &&
                             ((float)b.y1 <= est_baseline - 0.15f * est_cap_h);
            if (!on_baseline && !is_hyphen) continue;
        }
        merged.push_back(b);
    }
    if (merged.empty()) return std::string();
    std::sort(merged.begin(), merged.end(), BoxSortX());

    // Estimate line baseline (median y1 of non-punctuation glyphs) and cap top
    std::vector<int> y1s, y0s;
    for (size_t i = 0; i < merged.size(); ++i) {
        int gh = merged[i].y1 - merged[i].y0 + 1;
        if (gh >= 10) {
            y1s.push_back(merged[i].y1);
            y0s.push_back(merged[i].y0);
        }
    }
    if (y1s.empty()) {
        for (size_t i = 0; i < merged.size(); ++i) {
            y1s.push_back(merged[i].y1);
            y0s.push_back(merged[i].y0);
        }
    }
    std::sort(y1s.begin(), y1s.end());
    std::sort(y0s.begin(), y0s.end());
    float baseline = (float)y1s[y1s.size() / 2];
    float cap_top  = (float)y0s[0];
    float cap_h    = baseline - cap_top;
    if (cap_h < 12.0f) cap_h = 12.0f;

    std::string out;
    float score_sum = 0.0f;
    int score_cnt = 0;
    int prev_x1 = -1000;
    int space_gap = (int)(cap_h * 0.30f);
    if (space_gap < 6) space_gap = 6;

    for (size_t i = 0; i < merged.size(); ++i) {
        const Box& b = merged[i];
        int gw = b.x1 - b.x0 + 1;
        int gh = b.y1 - b.y0 + 1;
        // Drop tiny stray dust far from baseline
        if (gw <= 2 && gh <= 2) continue;

        const char* ch = "?";
        float sc = matchGlyph(soft, rw, b.x0, b.y0, b.x1, b.y1,
                              cap_top, baseline, cap_h,
                              tmpls, tmpl_count, &ch, false);
        if (sc > 0.20f) {
            if (prev_x1 > -500 && (b.x0 - prev_x1) > space_gap) {
                out += ' ';
            }
            out += ch;
            prev_x1 = b.x1;
            score_sum += sc;
            ++score_cnt;
        }
    }

    if (is_street && !out.empty()) {
        repairStreetText(out);
    }

    avg_score = score_cnt > 0 ? (score_sum / (float)score_cnt) : 0.0f;
    return out;
}

// Parse OCR'd distance string ("260 m", "1,2 km", "500 ft", etc.) into KOMBI fields.
inline bool parseDistance(const std::string& raw, std::string& dist_text, int& unit, int& dist_m) {
    // Strip leading/trailing whitespace and stray overlay punctuation (e.g. ". 530 m .")
    size_t s = 0, e = raw.size();
    while (s < e && (raw[s] == ' ' || raw[s] == '.' || raw[s] == ',' || raw[s] == '-')) ++s;
    while (e > s && (raw[e - 1] == ' ' || raw[e - 1] == '.' || raw[e - 1] == ',' || raw[e - 1] == '-')) --e;
    if (e - s < 2) return false;
    std::string t = raw.substr(s, e - s);

    // Split numeric prefix from alphabetic unit suffix
    size_t num_end = 0;
    bool has_digit = false;
    while (num_end < t.size()) {
        char c = t[num_end];
        if ((c >= '0' && c <= '9') || c == '.' || c == ',') {
            if (c >= '0' && c <= '9') has_digit = true;
            ++num_end;
        } else if (c == ' ' && has_digit) {
            break;
        } else if (c == 'O' || c == 'o' || c == 'I' || c == 'l') {
            has_digit = true;
            ++num_end;
        } else {
            break;
        }
    }
    if (!has_digit || num_end == 0) return false;

    std::string num_s;
    bool seen_sep = false;
    for (size_t i = 0; i < num_end; ++i) {
        char c = t[i];
        if (c >= '0' && c <= '9') {
            num_s += c;
        } else if (c == 'O' || c == 'o') {
            num_s += '0';
        } else if (c == 'I' || c == 'l') {
            num_s += '1';
        } else if ((c == '.' || c == ',') && !seen_sep && !num_s.empty()) {
            num_s += '.';
            seen_sep = true;
        }
    }
    if (num_s.empty() || num_s[num_s.size() - 1] == '.') return false;

    // Extract unit letters (ignoring stray snow dots/punctuation after the unit)
    std::string unit_s;
    for (size_t i = num_end; i < t.size(); ++i) {
        char c = t[i];
        if (c == ' ' || c == '.' || c == ',' || c == '-') continue;
        if (c >= 'A' && c <= 'Z') c = (char)(c - 'A' + 'a');
        unit_s += c;
    }
    if (unit_s.empty()) return false;

    // Match metric & imperial units (with minor OCR repair: rn -> m)
    if (unit_s == "m" || unit_s == "rn") {
        unit = kombi::U_M;
    } else if (unit_s == "km" || unit_s == "krn") {
        unit = kombi::U_KM;
    } else if (unit_s == "ft") {
        unit = kombi::U_FT;
    } else if (unit_s == "yd" || unit_s == "yds") {
        unit = kombi::U_YD;
    } else if (unit_s == "mi") {
        unit = kombi::U_MI;
    } else {
        return false;
    }

    // Waze never displays fractional metres/feet/yards; a '.' there is a snow particle on the baseline
    if (seen_sep && (unit == kombi::U_M || unit == kombi::U_FT || unit == kombi::U_YD)) {
        std::string clean_num;
        for (size_t i = 0; i < num_s.size(); ++i) {
            if (num_s[i] != '.') clean_num += num_s[i];
        }
        num_s = clean_num;
    }

    double val = atof(num_s.c_str());
    if (val < 0.0 || val > 9999.0) return false;
    if (unit == kombi::U_M && val > 1500.0) return false;
    if (unit == kombi::U_KM && val > 2000.0) return false;

    if (unit == kombi::U_KM)      dist_m = (int)(val * 1000.0 + 0.5);
    else if (unit == kombi::U_MI) dist_m = (int)(val * 1609.34 + 0.5);
    else if (unit == kombi::U_YD) dist_m = (int)(val * 0.9144 + 0.5);
    else if (unit == kombi::U_FT) dist_m = (int)(val * 0.3048 + 0.5);
    else                          dist_m = (int)(val + 0.5);

    dist_text = num_s;
    return true;
}

inline int angleToRoundaboutDir(float deg) {
    if (deg > -22.5f && deg < 22.5f)   return kombi::DIR_ROUNDABOUT_CCW_STR;
    if (deg >= 22.5f && deg < 67.5f)   return kombi::DIR_ROUNDABOUT_CCW_HR;
    if (deg >= 67.5f && deg < 112.5f)  return kombi::DIR_ROUNDABOUT_CCW_R;
    if (deg >= 112.5f && deg < 157.5f) return kombi::DIR_ROUNDABOUT_CCW_TR;
    if (deg <= -22.5f && deg > -67.5f) return kombi::DIR_ROUNDABOUT_CCW_HL;
    if (deg <= -67.5f && deg > -112.5f)return kombi::DIR_ROUNDABOUT_CCW_L;
    if (deg <= -112.5f && deg > -157.5f)return kombi::DIR_ROUNDABOUT_CCW_TL;
    return kombi::DIR_ROUNDABOUT_CCW_UTURN;
}

inline int exitNumToRoundaboutDir(int exit_num) {
    if (exit_num == 1) return kombi::DIR_ROUNDABOUT_CCW_R;
    if (exit_num == 2) return kombi::DIR_ROUNDABOUT_CCW_STR;
    if (exit_num == 3) return kombi::DIR_ROUNDABOUT_CCW_L;
    if (exit_num >= 4) return kombi::DIR_ROUNDABOUT_CCW_UTURN;
    return kombi::DIR_ROUNDABOUT_CCW;
}

// Resolve a roundabout's exit direction from the bright active stroke (`in_main`) around a ring
// hole centered at (hcx, hcy) with radius `hole_r`. Handles both centered and tangent downward
// U-turn arrowheads as well as outward-pointing exit tips when Waze omits an interior exit digit.
inline bool resolveRoundaboutStrokeExit(const std::vector<uint8_t>& in_main,
                                        const std::vector<int>& main_cc,
                                        int rw, int x0, int y0, int x1, int y1,
                                        float hcx, float hcy, float hole_r,
                                        int rb_exit, int& out_dir, float& out_angle) {
    float outer_thresh = hole_r + 7.5f;

    // 1. Find the exit arrow tip sticking furthest out from ring center (excluding narrow bottom entry stem).
    std::vector<int> far_pts;
    float max_r = 0.0f;
    float max_r_dy = 0.0f;
    for (size_t i = 0; i < main_cc.size(); ++i) {
        int px = main_cc[i] % rw, py = main_cc[i] / rw;
        float dx = (float)px - hcx;
        float dy = (float)py - hcy;
        float r = sqrtf(dx * dx + dy * dy);
        if (r > outer_thresh) {
            float deg = atan2f(dx, -dy) * 57.29578f;
            bool is_bot_stem = (fabsf(deg) > 162.0f);
            if (is_bot_stem) {
                int row_min = rw, row_max = 0;
                int check_y = py - 4;
                if (check_y < y0) check_y = y0;
                for (int xx = px - 14; xx <= px + 14; ++xx) {
                    if (xx >= 0 && xx < rw && in_main[check_y * rw + xx]) {
                        if (xx < row_min) row_min = xx;
                        if (xx > row_max) row_max = xx;
                    }
                }
                if (row_max - row_min + 1 < 13) continue; // narrow entry stem -> ignore
            }
            far_pts.push_back(main_cc[i]);
            if (r > max_r) { max_r = r; max_r_dy = dy; }
        }
    }

    // 2. When no exit tip protrudes in the upper/side half, check for a vertical downward-pointing
    //    U-turn arrowhead below the ring (either overlapping the entry stem or dropping tangent to
    //    the left/right side of the ring, e.g. Waze U-turn without exit digit).
    if ((rb_exit == 0 || rb_exit >= 4) && (far_pts.empty() || max_r <= outer_thresh + 3.0f || max_r_dy > 4.0f)) {
        float max_uturn_dx = hole_r + 12.5f;
        if (0.32f * ((float)y1 - hcy) > max_uturn_dx) max_uturn_dx = 0.32f * ((float)y1 - hcy);
        for (int y = y1; y >= y0 + 7 && (float)y > hcy + outer_thresh + 7.0f; --y) {
            for (int x = x0; x <= x1; ++x) {
                bool centered = fabsf((float)x - hcx) <= 0.32f * ((float)y - hcy);
                if ((!centered && fabsf((float)x - hcx) > max_uturn_dx) ||
                    !in_main[y * rw + x] || (y < y1 && in_main[(y + 1) * rw + x])) continue;
                int width[15] = {0}, l_arr[15] = {0}, r_arr[15] = {0};
                int max_k = -1;
                for (int k = 0; k <= 14 && y - k >= y0; ++k) {
                    const uint8_t* row = &in_main[(y - k) * rw];
                    if (!row[x]) break;
                    int l = x, r = x;
                    while (l > x0 && row[l - 1]) --l;
                    while (r < x1 && row[r + 1]) ++r;
                    width[k] = r - l + 1;
                    l_arr[k] = l;
                    r_arr[k] = r;
                    max_k = k;
                }
                if (max_k < 7 || width[0] > (centered ? 3 : 4) || width[2] < 3) continue;
                // Original compact centered check (pk=4, sk=7)
                if (centered && (x - l_arr[4] >= 3 && r_arr[4] - x >= 3) &&
                    width[4] >= width[2] + 2 && width[7] >= 2 && width[4] >= width[7] + 2) {
                    out_angle = 180.0f;
                    out_dir = kombi::DIR_ROUNDABOUT_CCW_UTURN;
                    return true;
                }
                // Full-scale tangent vertical downward arrowhead (pk in 5..10, vertical shaft above)
                for (int pk = 5; pk <= 10 && pk + 2 <= max_k; ++pk) {
                    if (x - l_arr[pk] < 5 || r_arr[pk] - x < 5 || width[pk] < width[2] + 4) continue;
                    for (int sk = pk + 2; sk <= pk + 5 && sk <= max_k; ++sk) {
                        float mid_sk = 0.5f * (float)(l_arr[sk] + r_arr[sk]);
                        if (width[sk] >= 3 && width[pk] >= width[sk] + 5 &&
                            fabsf(mid_sk - (float)x) <= 2.5f) {
                            out_angle = 180.0f;
                            out_dir = kombi::DIR_ROUNDABOUT_CCW_UTURN;
                            return true;
                        }
                    }
                }
            }
        }
    }

    if (!far_pts.empty() && max_r > outer_thresh + 3.0f) {
        double tx = 0.0, ty = 0.0;
        int tcnt = 0;
        for (size_t i = 0; i < far_pts.size(); ++i) {
            int px = far_pts[i] % rw, py = far_pts[i] / rw;
            float dx = (float)px - hcx;
            float dy = (float)py - hcy;
            float r = sqrtf(dx * dx + dy * dy);
            if (r >= max_r - 4.0f) {
                tx += px; ty += py; ++tcnt;
            }
        }
        if (tcnt > 0) {
            float deg = atan2f((float)(tx / tcnt) - hcx,
                               -((float)(ty / tcnt) - hcy)) * 57.29578f;
            out_angle = deg;
            out_dir = angleToRoundaboutDir(deg);
            return true;
        }
    }
    return false;
}

// Classify the Waze turn icon using pure geometry + topology (geodesic BFS + hole topology).
inline bool classifyIcon(const FrameView& f, int rx0, int ry0, int rw, int rh,
                         bool dark_bg, int bg,
                         int& out_dir, int& out_rb_exit, bool& out_arrival, float& out_angle) {
    out_dir = kombi::DIR_STRAIGHT;
    out_rb_exit = 0;
    out_arrival = false;
    out_angle = 0.0f;

    if (rw <= 16 || rh <= 16) return false;
    if (rx0 < 0) { rw += rx0; rx0 = 0; }
    if (ry0 < 0) { rh += ry0; ry0 = 0; }
    if (rx0 + rw > f.width) rw = f.width - rx0;
    if (ry0 + rh > f.height) rh = f.height - ry0;
    if (rw <= 16 || rh <= 16) return false;

    // Estimate local icon background from the ROI perimeter median so frosted-glass
    // gradients across CarPlay Dashboard cards do not skew foreground/dim thresholds.
    std::vector<int> b_lumas;
    b_lumas.reserve((size_t)(2 * (rw + rh)));
    for (int x = 0; x < rw; ++x) {
        int s = 0;
        b_lumas.push_back(pixelLumaSat(f, rx0 + x, ry0, s));
        b_lumas.push_back(pixelLumaSat(f, rx0 + x, ry0 + rh - 1, s));
    }
    for (int y = 1; y < rh - 1; ++y) {
        int s = 0;
        b_lumas.push_back(pixelLumaSat(f, rx0, ry0 + y, s));
        b_lumas.push_back(pixelLumaSat(f, rx0 + rw - 1, ry0 + y, s));
    }
    std::sort(b_lumas.begin(), b_lumas.end());
    int local_bg = b_lumas[b_lumas.size() / 2];
    if (local_bg - bg > 35 || bg - local_bg > 35) local_bg = bg;

    std::vector<uint8_t> mask((size_t)(rw * rh), 0);
    std::vector<uint8_t> dim_mask((size_t)(rw * rh), 0);
    std::vector<uint8_t> ring_mask((size_t)(rw * rh), 0);
    std::vector<float> soft((size_t)(rw * rh), 0.0f);

    float denom = dark_bg ? (float)(255 - local_bg) : (float)local_bg;
    if (denom < 64.0f) denom = 64.0f;
    float peak_v = 0.0f;
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            int sat = 0;
            int L = pixelLumaSat(f, rx0 + x, ry0 + y, sat);
            int delta = dark_bg ? (L - local_bg) : (local_bg - L);
            float v = (float)delta / denom;
            if (v < 0.0f) v = 0.0f;
            if (v > 1.0f) v = 1.0f;
            soft[y * rw + x] = v;
            if (sat < 75 && v > peak_v) peak_v = v;
        }
    }
    if (peak_v < 0.56f) return false;
    // Active arrow strokes sit at ~0.95..1.00 while Waze's inactive grey junction/exit
    // stubs fade up to ~0.70 near the fork join; 0.78 * peak_v cleanly separates them.
    float main_thr = peak_v * 0.78f;
    if (main_thr < 0.56f) main_thr = 0.56f;
    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            int sat = 0;
            pixelLumaSat(f, rx0 + x, ry0 + y, sat);
            if (sat >= 75) continue;
            float v = soft[y * rw + x];
            if (v > main_thr) mask[y * rw + x] = 1;
            else if (v > 0.16f) dim_mask[y * rw + x] = 1;
            if (v > 0.11f) ring_mask[y * rw + x] = 1;
        }
    }

    // Extract connected components of bright icon mask
    std::vector<int> comp_id((size_t)(rw * rh), -1);
    std::vector<std::vector<int> > comps;
    std::vector<int> q;
    q.reserve(1024);

    for (int y = 0; y < rh; ++y) {
        for (int x = 0; x < rw; ++x) {
            int idx = y * rw + x;
            if (!mask[idx] || comp_id[idx] >= 0) continue;
            int cid = (int)comps.size();
            comps.push_back(std::vector<int>());
            std::vector<int>& cc = comps.back();
            q.clear();
            q.push_back(idx);
            comp_id[idx] = cid;
            size_t head = 0;
            while (head < q.size()) {
                int cur = q[head++];
                cc.push_back(cur);
                int cx = cur % rw, cy = cur / rw;
                const int dx[4] = {-1, 1, 0, 0};
                const int dy[4] = {0, 0, -1, 1};
                for (int k = 0; k < 4; ++k) {
                    int nx = cx + dx[k], ny = cy + dy[k];
                    if (nx >= 0 && nx < rw && ny >= 0 && ny < rh) {
                        int ni = ny * rw + nx;
                        if (mask[ni] && comp_id[ni] < 0) {
                            comp_id[ni] = cid;
                            q.push_back(ni);
                        }
                    }
                }
            }
        }
    }

    if (comps.empty()) return false;

    // Broken-arc gradient roundabout (e.g. daytime CarPlay split-screen, where Waze's
    // gradient circle fades completely into the white glass between 2-4 dark arcs, leaving
    // a centered exit digit '1'..'9' strictly inside an annular ring of arcs).
    {
        int ux0 = rw, ux1 = 0, uy0 = rh, uy1 = 0;
        int sig_cnt = 0;
        for (size_t i = 0; i < comps.size(); ++i) {
            if (comps[i].size() < 12) continue;
            ++sig_cnt;
            for (size_t k = 0; k < comps[i].size(); ++k) {
                int px = comps[i][k] % rw, py = comps[i][k] / rw;
                if (px < ux0) ux0 = px;
                if (px > ux1) ux1 = px;
                if (py < uy0) uy0 = py;
                if (py > uy1) uy1 = py;
            }
        }
        int uw = ux1 - ux0 + 1, uh = uy1 - uy0 + 1;
        float uasp = (float)uw / (float)(uh > 0 ? uh : 1);
        if (sig_cnt >= 3 && uw >= 28 && uh >= 28 && uasp >= 0.70f && uasp <= 1.40f) {
            float ucx = 0.5f * (float)(ux0 + ux1);
            float ucy = 0.5f * (float)(uy0 + uy1);
            float R = 0.25f * (float)(uw + uh);
            int margin = (int)(R * 0.22f);
            if (margin < 4) margin = 4;

            // Find an isolated centered CC strictly inside the outer union box that reads as '1'..'9'
            int best_digit = 0;
            float best_dscore = 0.45f;
            int center_cid = -1;
            for (size_t i = 0; i < comps.size(); ++i) {
                if (comps[i].size() < 12 || comps[i].size() > 200) continue;
                int dx0 = rw, dx1 = 0, dy0 = rh, dy1 = 0;
                double sx = 0.0, sy = 0.0;
                for (size_t k = 0; k < comps[i].size(); ++k) {
                    int px = comps[i][k] % rw, py = comps[i][k] / rw;
                    sx += px; sy += py;
                    if (px < dx0) dx0 = px;
                    if (px > dx1) dx1 = px;
                    if (py < dy0) dy0 = py;
                    if (py > dy1) dy1 = py;
                }
                int dh = dy1 - dy0 + 1;
                if (dh < 7) continue;
                if (dx0 < ux0 + margin || dx1 > ux1 - margin ||
                    dy0 < uy0 + margin || dy1 > uy1 - margin) continue;
                float cx = (float)(sx / (double)comps[i].size());
                float cy = (float)(sy / (double)comps[i].size());
                float dist_c = sqrtf((cx - ucx) * (cx - ucx) + (cy - ucy) * (cy - ucy));
                if (dist_c > 0.35f * R) continue;

                const char* dch = "?";
                float dsc = matchGlyph(soft, rw, dx0, dy0, dx1, dy1,
                                       (float)dy0, (float)dy1, (float)dh,
                                       kDistTemplates, kDistCount, &dch, true);
                if (dsc > best_dscore && dch[0] >= '1' && dch[0] <= '9') {
                    best_dscore = dsc;
                    best_digit = dch[0] - '0';
                    center_cid = (int)i;
                }
            }

            if (center_cid >= 0) {
                int outer_px = 0, ring_px = 0;
                int ox0 = rw, ox1 = 0, oy0 = rh, oy1 = 0;
                for (size_t i = 0; i < comps.size(); ++i) {
                    if ((int)i == center_cid || comps[i].size() < 12) continue;
                    for (size_t k = 0; k < comps[i].size(); ++k) {
                        int px = comps[i][k] % rw, py = comps[i][k] / rw;
                        float dx = (float)px - ucx, dy = (float)py - ucy;
                        float r = sqrtf(dx * dx + dy * dy);
                        ++outer_px;
                        if (r >= 0.48f * R && r <= 1.35f * R) ++ring_px;
                        if (px < ox0) ox0 = px;
                        if (px > ox1) ox1 = px;
                        if (py < oy0) oy0 = py;
                        if (py > oy1) oy1 = py;
                    }
                }
                if (outer_px >= 120 &&
                    (float)ring_px >= 0.75f * (float)outer_px &&
                    (float)ox0 < ucx - 0.45f * R && (float)ox1 > ucx + 0.45f * R &&
                    (float)oy0 < ucy - 0.45f * R && (float)oy1 > ucy + 0.45f * R) {
                    out_rb_exit = best_digit;
                    out_dir = exitNumToRoundaboutDir(best_digit);
                    return true;
                }
            }
        }
    }

    // Check for checkered arrival flag: >= 4 similarly sized disconnected bright squares
    int checker_cells = 0;
    size_t checker_ink = 0;
    size_t best_cid = 0;
    for (size_t i = 0; i < comps.size(); ++i) {
        if (comps[i].size() > comps[best_cid].size()) best_cid = i;
        if (comps[i].size() >= 16 && comps[i].size() <= 260) {
            int mx0 = rw, mx1 = 0, my0 = rh, my1 = 0;
            for (size_t k = 0; k < comps[i].size(); ++k) {
                int px = comps[i][k] % rw, py = comps[i][k] / rw;
                if (px < mx0) mx0 = px;
                if (px > mx1) mx1 = px;
                if (py < my0) my0 = py;
                if (py > my1) my1 = py;
            }
            int cw = mx1 - mx0 + 1, ch = my1 - my0 + 1;
            float aspect = (float)cw / (float)(ch > 0 ? ch : 1);
            float fill = (float)comps[i].size() / (float)(cw * ch);
            if (aspect >= 0.55f && aspect <= 1.85f && fill >= 0.60f) {
                ++checker_cells;
                checker_ink += comps[i].size();
            }
        }
    }
    // Scattered snow dots around a much larger turn arrow are not a flag.
    if (checker_cells >= 4 && checker_ink >= comps[best_cid].size()) {
        out_dir = kombi::DIR_DESTINATION;
        out_arrival = true;
        return true;
    }

    const std::vector<int>& main_cc = comps[best_cid];
    if (main_cc.size() < 45) return false;

    int x0 = rw, x1 = 0, y0 = rh, y1 = 0;
    std::vector<uint8_t> in_main((size_t)(rw * rh), 0);
    for (size_t i = 0; i < main_cc.size(); ++i) {
        int idx = main_cc[i];
        in_main[idx] = 1;
        int px = idx % rw, py = idx / rw;
        if (px < x0) x0 = px;
        if (px > x1) x1 = px;
        if (py < y0) y0 = py;
        if (py > y1) y1 = py;
    }
    int bw = x1 - x0 + 1;
    int bh = y1 - y0 + 1;
    if (bw < 10 || bh < 14) return false;

    // Flood-fill background from padded border around main_cc bbox to detect enclosed holes
    int pw = bw + 2, ph = bh + 2;
    std::vector<uint8_t> bvis((size_t)(pw * ph), 0);
    q.clear();
    q.push_back(0);
    bvis[0] = 1;
    size_t head = 0;
    while (head < q.size()) {
        int cur = q[head++];
        int cx = cur % pw, cy = cur / pw;
        const int dx[4] = {-1, 1, 0, 0};
        const int dy[4] = {0, 0, -1, 1};
        for (int k = 0; k < 4; ++k) {
            int nx = cx + dx[k], ny = cy + dy[k];
            if (nx < 0 || nx >= pw || ny < 0 || ny >= ph) continue;
            int ni = ny * pw + nx;
            if (bvis[ni]) continue;
            int gx = nx - 1 + x0, gy = ny - 1 + y0;
            bool blocked = (gx >= x0 && gx <= x1 && gy >= y0 && gy <= y1 && in_main[gy * rw + gx]);
            if (!blocked) {
                bvis[ni] = 1;
                q.push_back(ni);
            }
        }
    }

    // Group enclosed background pixels into distinct hole components
    std::vector<uint8_t> hvis((size_t)(pw * ph), 0);
    int hole_cnt = 0;
    int max_hole_px = 0;
    float max_hole_cx = 0.0f, max_hole_cy = 0.0f;
    int max_hx0 = 0, max_hy0 = 0, max_hx1 = 0, max_hy1 = 0;

    for (int py = 1; py <= bh; ++py) {
        for (int px = 1; px <= bw; ++px) {
            int pi = py * pw + px;
            int gx = px - 1 + x0, gy = py - 1 + y0;
            if (bvis[pi] || hvis[pi] || in_main[gy * rw + gx]) continue;
            q.clear();
            q.push_back(pi);
            hvis[pi] = 1;
            int cnt = 0;
            double sx = 0.0, sy = 0.0;
            int hx0 = gx, hx1 = gx, hy0 = gy, hy1 = gy;
            head = 0;
            while (head < q.size()) {
                int cur = q[head++];
                int cx = cur % pw, cy = cur / pw;
                int cgx = cx - 1 + x0, cgy = cy - 1 + y0;
                ++cnt; sx += cgx; sy += cgy;
                if (cgx < hx0) hx0 = cgx;
                if (cgx > hx1) hx1 = cgx;
                if (cgy < hy0) hy0 = cgy;
                if (cgy > hy1) hy1 = cgy;
                const int dx[4] = {-1, 1, 0, 0};
                const int dy[4] = {0, 0, -1, 1};
                for (int k = 0; k < 4; ++k) {
                    int nx = cx + dx[k], ny = cy + dy[k];
                    if (nx < 1 || nx > bw || ny < 1 || ny > bh) continue;
                    int ni = ny * pw + nx;
                    int ngx = nx - 1 + x0, ngy = ny - 1 + y0;
                    if (!bvis[ni] && !hvis[ni] && !in_main[ngy * rw + ngx]) {
                        hvis[ni] = 1;
                        q.push_back(ni);
                    }
                }
            }
            if (cnt >= 10) {
                ++hole_cnt;
                if (cnt > max_hole_px) {
                    max_hole_px = cnt;
                    max_hole_cx = (float)(sx / (double)cnt);
                    max_hole_cy = (float)(sy / (double)cnt);
                    max_hx0 = hx0; max_hx1 = hx1;
                    max_hy0 = hy0; max_hy1 = hy1;
                }
            }
        }
    }

    // Multiple enclosed holes inside one connected checkered flag
    if (hole_cnt >= 3 && max_hole_px < 180) {
        out_dir = kombi::DIR_DESTINATION;
        out_arrival = true;
        return true;
    }

    // Roundabout: large enclosed ring hole (>= 85 px)
    if (max_hole_px >= 85) {
        // Optional exit digit inside the roundabout hole (isolated CC inside hole bbox)
        for (size_t i = 0; i < comps.size(); ++i) {
            if (i == best_cid || comps[i].size() < 15) continue;
            int dx0 = rw, dx1 = 0, dy0 = rh, dy1 = 0;
            for (size_t k = 0; k < comps[i].size(); ++k) {
                int px = comps[i][k] % rw, py = comps[i][k] / rw;
                if (px < dx0) dx0 = px;
                if (px > dx1) dx1 = px;
                if (py < dy0) dy0 = py;
                if (py > dy1) dy1 = py;
            }
            if (dx0 >= max_hx0 && dx1 <= max_hx1 && dy0 >= max_hy0 && dy1 <= max_hy1 && (dy1 - dy0 + 1) >= 7) {
                const char* dch = "?";
                float dsc = matchGlyph(soft, rw, dx0, dy0, dx1, dy1,
                                       (float)dy0, (float)dy1, (float)(dy1 - dy0 + 1),
                                       kDistTemplates, kDistCount, &dch, true);
                if (dsc > 0.45f && dch[0] >= '1' && dch[0] <= '9') {
                    out_rb_exit = dch[0] - '0';
                }
            }
        }

        float hole_r = sqrtf((float)max_hole_px / 3.1415926f);
        if (resolveRoundaboutStrokeExit(in_main, main_cc, rw, x0, y0, x1, y1,
                                        max_hole_cx, max_hole_cy, hole_r,
                                        out_rb_exit, out_dir, out_angle)) {
            return true;
        }
        out_dir = (out_rb_exit > 0) ? exitNumToRoundaboutDir(out_rb_exit) : kombi::DIR_ROUNDABOUT_CCW;
        return true;
    }

    // Gradient/dimmed roundabout ring fallback (Waze CarPlay draws roundabouts as a smooth
    // white-to-grey gradient circle with or without an exit number centered inside, so bright-only
    // thresholding breaks the ring into an open arc). Uses normalized ring_mask (v > 0.11)
    // relative to local_bg so it works equally on solid black and frosted CarPlay split-screen glass.
    if (max_hole_px < 85) {
        // Largest 4-connected component in ring_mask
        std::vector<int> rcid((size_t)(rw * rh), -1);
        std::vector<int> best_rcc;
        for (int y = 0; y < rh; ++y) {
            for (int x = 0; x < rw; ++x) {
                int idx = y * rw + x;
                if (!ring_mask[idx] || rcid[idx] >= 0) continue;
                q.clear();
                q.push_back(idx);
                rcid[idx] = 1;
                size_t rhead = 0;
                while (rhead < q.size()) {
                    int cur = q[rhead++];
                    int cx = cur % rw, cy = cur / rw;
                    const int dx[4] = {-1, 1, 0, 0};
                    const int dy[4] = {0, 0, -1, 1};
                    for (int k = 0; k < 4; ++k) {
                        int nx = cx + dx[k], ny = cy + dy[k];
                        if (nx >= 0 && nx < rw && ny >= 0 && ny < rh) {
                            int ni = ny * rw + nx;
                            if (ring_mask[ni] && rcid[ni] < 0) {
                                rcid[ni] = 1;
                                q.push_back(ni);
                            }
                        }
                    }
                }
                if (q.size() > best_rcc.size()) best_rcc.swap(q);
            }
        }
        if (best_rcc.size() >= 180) {
            int rx_0 = rw, rx_1 = 0, ry_0 = rh, ry_1 = 0;
            std::vector<uint8_t> in_ring((size_t)(rw * rh), 0);
            for (size_t i = 0; i < best_rcc.size(); ++i) {
                int idx = best_rcc[i];
                in_ring[idx] = 1;
                int px = idx % rw, py = idx / rw;
                if (px < rx_0) rx_0 = px;
                if (px > rx_1) rx_1 = px;
                if (py < ry_0) ry_0 = py;
                if (py > ry_1) ry_1 = py;
            }
            int rbw = rx_1 - rx_0 + 1, rbh = ry_1 - ry_0 + 1;
            float rasp = (float)rbw / (float)(rbh > 0 ? rbh : 1);
            // Outer bbox can be taller when both bottom entry stem and top straight-exit arrow protrude.
            if (rbw >= 26 && rbh >= 26 && rasp >= 0.42f && rasp <= 1.85f) {
                int rpw = rbw + 2, rph = rbh + 2;
                std::vector<uint8_t> rbvis((size_t)(rpw * rph), 0);
                q.clear();
                q.push_back(0);
                rbvis[0] = 1;
                size_t rhead = 0;
                while (rhead < q.size()) {
                    int cur = q[rhead++];
                    int cx = cur % rpw, cy = cur / rpw;
                    const int dx[4] = {-1, 1, 0, 0};
                    const int dy[4] = {0, 0, -1, 1};
                    for (int k = 0; k < 4; ++k) {
                        int nx = cx + dx[k], ny = cy + dy[k];
                        if (nx < 0 || nx >= rpw || ny < 0 || ny >= rph) continue;
                        int ni = ny * rpw + nx;
                        if (rbvis[ni]) continue;
                        int gx = nx - 1 + rx_0, gy = ny - 1 + ry_0;
                        bool blocked = (gx >= rx_0 && gx <= rx_1 && gy >= ry_0 && gy <= ry_1 && in_ring[gy * rw + gx]);
                        if (!blocked) {
                            rbvis[ni] = 1;
                            q.push_back(ni);
                        }
                    }
                }
                // Count enclosed interior (hole + any bright exit digit floating inside it)
                int interior_px = 0;
                int ihx0 = rw, ihx1 = 0, ihy0 = rh, ihy1 = 0;
                for (int py = 1; py <= rbh; ++py) {
                    for (int px = 1; px <= rbw; ++px) {
                        int pi = py * rpw + px;
                        int gx = px - 1 + rx_0, gy = py - 1 + ry_0;
                        if (!rbvis[pi] && !in_ring[gy * rw + gx]) {
                            ++interior_px;
                            if (gx < ihx0) ihx0 = gx;
                            if (gx > ihx1) ihx1 = gx;
                            if (gy < ihy0) ihy0 = gy;
                            if (gy > ihy1) ihy1 = gy;
                        }
                    }
                }
                int ihw = (ihx1 >= ihx0) ? (ihx1 - ihx0 + 1) : 0;
                int ihh = (ihy1 >= ihy0) ? (ihy1 - ihy0 + 1) : 0;
                float ihasp = (float)ihw / (float)(ihh > 0 ? ihh : 1);
                if (interior_px >= 160 && ihw >= 13 && ihh >= 13 &&
                    ihasp >= 0.68f && ihasp <= 1.45f &&
                    (float)interior_px >= 0.50f * (float)(ihw * ihh)) {
                    // OCR the isolated bright exit digit inside the ring interior (if present)
                    for (size_t i = 0; i < comps.size(); ++i) {
                        if (comps[i].size() < 12) continue;
                        int dx0 = rw, dx1 = 0, dy0 = rh, dy1 = 0;
                        for (size_t k = 0; k < comps[i].size(); ++k) {
                            int px = comps[i][k] % rw, py = comps[i][k] / rw;
                            if (px < dx0) dx0 = px;
                            if (px > dx1) dx1 = px;
                            if (py < dy0) dy0 = py;
                            if (py > dy1) dy1 = py;
                        }
                        if (dx0 >= ihx0 && dx1 <= ihx1 && dy0 >= ihy0 && dy1 <= ihy1 && (dy1 - dy0 + 1) >= 7) {
                            const char* dch = "?";
                            float dsc = matchGlyph(soft, rw, dx0, dy0, dx1, dy1,
                                                   (float)dy0, (float)dy1, (float)(dy1 - dy0 + 1),
                                                   kDistTemplates, kDistCount, &dch, true);
                            if (dsc > 0.40f && dch[0] >= '1' && dch[0] <= '9') {
                                out_rb_exit = dch[0] - '0';
                                break;
                            }
                        }
                    }
                    if (out_rb_exit > 0) {
                        out_dir = exitNumToRoundaboutDir(out_rb_exit);
                        return true;
                    }
                    float ghcx = 0.5f * (float)(ihx0 + ihx1);
                    float ghcy = 0.5f * (float)(ihy0 + ihy1);
                    float ghole_r = sqrtf((float)interior_px / 3.1415926f);
                    if (resolveRoundaboutStrokeExit(in_main, main_cc, rw, x0, y0, x1, y1,
                                                    ghcx, ghcy, ghole_r,
                                                    0, out_dir, out_angle)) {
                        return true;
                    }
                    out_dir = kombi::DIR_ROUNDABOUT_CCW;
                    return true;
                }
            }
        }
    }

    // Standard non-roundabout arrows require >= 90 bright pixels
    if (main_cc.size() < 90) return false;

    // Small upper hole inside teardrop pin -> Destination
    if (max_hole_px >= 20 && max_hole_px < 85 &&
        max_hole_cy < (float)y0 + 0.45f * (float)bh &&
        (float)bw < 0.78f * (float)bh) {
        out_dir = kombi::DIR_DESTINATION;
        out_arrival = true;
        return true;
    }

    // ---- Standard Turn / Fork / U-Turn via Geodesic BFS from Entry Stem ----
    // Split bottom slice (y1 - 6 .. y1) into horizontal x-clusters so U-turn stem & downward tip both appear.
    std::vector<int> bot_pts;
    for (size_t i = 0; i < main_cc.size(); ++i) {
        int py = main_cc[i] / rw;
        if (py >= y1 - 6) bot_pts.push_back(main_cc[i]);
    }
    if (bot_pts.empty()) return false;

    // Sort bottom points by x
    std::vector<std::pair<int, int> > bot_xy;
    bot_xy.reserve(bot_pts.size());
    for (size_t i = 0; i < bot_pts.size(); ++i) {
        bot_xy.push_back(std::make_pair(bot_pts[i] % rw, bot_pts[i] / rw));
    }
    std::sort(bot_xy.begin(), bot_xy.end());

    std::vector<std::vector<std::pair<int, int> > > clusters;
    for (size_t i = 0; i < bot_xy.size(); ++i) {
        if (clusters.empty() || bot_xy[i].first > clusters.back().back().first + 5) {
            clusters.push_back(std::vector<std::pair<int, int> >());
        }
        clusters.back().push_back(bot_xy[i]);
    }

    // Pick narrowest-flare cluster as entry stem (~7px stem vs ~22px downward arrowhead)
    size_t stem_idx = 0;
    int min_flare = 9999, max_flare = 0;
    for (size_t c = 0; c < clusters.size(); ++c) {
        double sx = 0.0;
        for (size_t k = 0; k < clusters[c].size(); ++k) sx += clusters[c][k].first;
        int mx = (int)(sx / (double)clusters[c].size() + 0.5);
        int fw = 0;
        int ry_start = y1 - 14; if (ry_start < y0) ry_start = y0;
        int ry_end = y1 - 3;    if (ry_end < ry_start) ry_end = ry_start;
        for (int yy = ry_start; yy <= ry_end; ++yy) {
            int rmin = rw, rmax = -1;
            int lx = mx - 18; if (lx < 0) lx = 0;
            int rx = mx + 18; if (rx >= rw) rx = rw - 1;
            for (int xx = lx; xx <= rx; ++xx) {
                if (in_main[yy * rw + xx]) {
                    if (xx < rmin) rmin = xx;
                    if (xx > rmax) rmax = xx;
                }
            }
            if (rmax >= rmin && (rmax - rmin + 1) > fw) fw = rmax - rmin + 1;
        }
        if (fw < min_flare) { min_flare = fw; stem_idx = c; }
        if (fw > max_flare) max_flare = fw;
    }

    double ex_sum = 0.0;
    for (size_t k = 0; k < clusters[stem_idx].size(); ++k) ex_sum += clusters[stem_idx][k].first;
    float entry_x = (float)(ex_sum / (double)clusters[stem_idx].size());

    // 4-connected Geodesic BFS from entry stem
    std::vector<int> gdist((size_t)(rw * rh), -1);
    q.clear();
    for (size_t k = 0; k < clusters[stem_idx].size(); ++k) {
        int idx = clusters[stem_idx][k].second * rw + clusters[stem_idx][k].first;
        if (gdist[idx] < 0) {
            gdist[idx] = 0;
            q.push_back(idx);
        }
    }
    int max_d = 0;
    head = 0;
    while (head < q.size()) {
        int cur = q[head++];
        int d = gdist[cur];
        if (d > max_d) max_d = d;
        int cx = cur % rw, cy = cur / rw;
        const int dx[4] = {-1, 1, 0, 0};
        const int dy[4] = {0, 0, -1, 1};
        for (int k = 0; k < 4; ++k) {
            int nx = cx + dx[k], ny = cy + dy[k];
            if (nx >= 0 && nx < rw && ny >= 0 && ny < rh) {
                int ni = ny * rw + nx;
                if (in_main[ni] && gdist[ni] < 0) {
                    gdist[ni] = d + 1;
                    q.push_back(ni);
                }
            }
        }
    }
    if (max_d < 10) return false;

    int back_lo = max_d - 24;
    int back_hi = max_d - 18;
    if (back_lo < 2) {
        back_lo = max_d / 3;
        back_hi = max_d / 2;
    }
    double tx = 0.0, ty = 0.0, bx = 0.0, by = 0.0;
    int tcnt = 0, bcnt = 0;
    for (size_t i = 0; i < main_cc.size(); ++i) {
        int idx = main_cc[i];
        int d = gdist[idx];
        if (d < 0) continue;
        int px = idx % rw, py = idx / rw;
        if (d >= max_d - 6) { tx += px; ty += py; ++tcnt; }
        if (d >= back_lo && d <= back_hi) { bx += px; by += py; ++bcnt; }
    }
    if (tcnt == 0 || bcnt == 0) return false;

    float tip_x = (float)(tx / (double)tcnt);
    float tip_y = (float)(ty / (double)tcnt);
    float back_x = (float)(bx / (double)bcnt);
    float back_y = (float)(by / (double)bcnt);
    float angle = atan2f(tip_x - back_x, -(tip_y - back_y)) * 57.29578f;
    out_angle = angle;

    // Count dimmed inactive branch pixels (outside main_cc dilated by 2px) and measure whether
    // the dimmed stub continues straight above the entry stem (highway exit / slip lane) vs
    // splitting off at an angle (symmetric Y-fork).
    int dim_px = 0;
    double dim_x_sum = 0.0;
    int dim_upper_px = 0;
    for (int y = 2; y < rh - 2; ++y) {
        for (int x = 2; x < rw - 2; ++x) {
            if (!dim_mask[y * rw + x]) continue;
            bool near_main = false;
            for (int dy = -2; dy <= 2 && !near_main; ++dy) {
                for (int dx = -2; dx <= 2; ++dx) {
                    if (in_main[(y + dy) * rw + (x + dx)]) { near_main = true; break; }
                }
            }
            if (!near_main) {
                ++dim_px;
                if (y <= (y0 + y1) / 2) {
                    dim_x_sum += x;
                    ++dim_upper_px;
                }
            }
        }
    }
    bool has_dim_branch = (dim_px >= 45);
    bool dim_is_straight = false;
    if (has_dim_branch && dim_upper_px >= 12) {
        float dim_upper_cx = (float)(dim_x_sum / (double)dim_upper_px);
        dim_is_straight = (fabsf(dim_upper_cx - entry_x) <= 6.5f);
    }

    // Map angle to KOMBI Direction
    bool is_uturn = (fabsf(angle) >= 152.0f) ||
                    (clusters.size() >= 2 && max_flare >= min_flare * 2 && fabsf(angle) >= 135.0f);
    if (is_uturn) {
        out_dir = (tip_x < entry_x) ? kombi::DIR_UTURN_LEFT : kombi::DIR_UTURN_RIGHT;
    } else if (fabsf(angle) < 22.0f) {
        out_dir = kombi::DIR_STRAIGHT;
    } else if (angle >= 22.0f && angle < 64.0f) {
        out_dir = !has_dim_branch ? kombi::DIR_HALF_RIGHT
                                  : (dim_is_straight ? kombi::DIR_HIGHWAY_OUT_R : kombi::DIR_FORK_RIGHT);
    } else if (angle <= -22.0f && angle > -64.0f) {
        out_dir = !has_dim_branch ? kombi::DIR_HALF_LEFT
                                  : (dim_is_straight ? kombi::DIR_HIGHWAY_OUT_L : kombi::DIR_FORK_LEFT);
    } else if (angle >= 64.0f && angle < 120.0f) {
        out_dir = kombi::DIR_RIGHT;
    } else if (angle <= -64.0f && angle > -120.0f) {
        out_dir = kombi::DIR_LEFT;
    } else if (angle >= 120.0f) {
        out_dir = kombi::DIR_TIGHT_RIGHT;
    } else {
        out_dir = kombi::DIR_TIGHT_LEFT;
    }
    return true;
}

inline int scaleX(int x1440, int w) { return (x1440 * w + 720) / 1440; }
inline int scaleY(int y540, int h)  { return (y540 * h + 270) / 540; }
inline int layout_guard_left(int cx, int card_left) { return card_left > cx ? card_left + 4 : cx + 2; }

// Full-screen Waze draws a centered 270 px strip. Work in 1440x540
// coordinates so the narrow grey dividers and the arrows use the same grid.
inline int laneInk(const FrameView& f, int x, int y) {
    int sat;
    int l = pixelLumaSat(f, scaleX(x, f.width), scaleY(y, f.height), sat);
    if (sat > 5 && l < 245) return 0; // blue snow and map details
    if (l >= 205) return kombi::LANE_TAKE;
    return l >= 90 && l <= 170 ? kombi::LANE_OTHER : 0;
}

inline bool laneDivider(const FrameView& f, int x, int bottom) {
    for (int dx = -2; dx <= 2; ++dx) {
        int col = x + dx;
        if (laneInk(f, col, bottom) != kombi::LANE_OTHER ||
            laneInk(f, col, bottom + 1) || laneInk(f, col, bottom - 13)) continue;
        int grey = 0;
        for (int dy = 1; dy <= 10; ++dy)
            if (laneInk(f, col, bottom - dy) == kombi::LANE_OTHER) ++grey;
        if (grey >= 8) return true;
    }
    return false;
}

inline bool readLaneArrow(const FrameView& f, int center, int bottom, int half_width,
                          kombi::Lane& lane) {
    // The stem sits a few pixels off center on bent arrows. Its colour
    // selects the branch to follow when a lane has two arrowheads.
    int xsum = 0, columns = 0, white_cols = 0;
    for (int dx = -7; dx <= 7; ++dx) {
        int bright = 0, grey = 0;
        for (int dy = 4; dy <= 13; ++dy) {
            int ink = laneInk(f, center + dx, bottom - dy);
            if (ink == kombi::LANE_TAKE) ++bright;
            if (ink == kombi::LANE_OTHER) ++grey;
        }
        if (bright < 7 && grey < 6) continue;
        if (bright >= 7) ++white_cols;
        xsum += center + dx;
        ++columns;
    }
    if (columns < 2 || columns > 6 || white_cols == 1) return false;
    int kind = white_cols >= 2 ? kombi::LANE_TAKE : kombi::LANE_OTHER;
    int stem = (xsum + columns / 2) / columns;
    int left = 0, right = 0, up = 0, area = 0;
    int inner_left = 0, inner_right = 0;
    for (int dy = 12; dy <= 39; ++dy) {
        for (int dx = -22; dx <= 22; ++dx) {
            if (abs(stem + dx - center) >= half_width ||
                laneInk(f, stem + dx, bottom - dy) != kind) continue;
            ++area;
            if (dx <= -10) ++left;
            if (dx >= 10) ++right;
            if (abs(dx) <= 6 && dy >= 27) ++up;
            if (dx >= 4 && dx <= 7) ++inner_right;
            if (dx <= -4 && dx >= -7) ++inner_left;
        }
    }
    if (area < 105 || area > 290) return false;
    int arrow;
    // A diagonal head reaches back towards the stem. A square turn
    // has only a thin horizontal stroke there.
    if (left >= 38 && right < 20)
        arrow = inner_left >= 30 ? kombi::DIR_HALF_LEFT : kombi::DIR_LEFT;
    else if (right >= 38 && left < 20)
        arrow = inner_right >= 30 ? kombi::DIR_HALF_RIGHT : kombi::DIR_RIGHT;
    else if (left < 20 && right < 20 && up >= 55)
        arrow = kombi::DIR_STRAIGHT;
    else return false;
    lane = kombi::Lane((uint8_t)kind, (uint8_t)arrow);
    return true;
}

inline int laneSide(int d) {
    switch (d) {
    case kombi::DIR_LEFT: case kombi::DIR_HALF_LEFT: case kombi::DIR_TIGHT_LEFT:
    case kombi::DIR_FORK_LEFT: case kombi::DIR_HIGHWAY_OUT_L: return -1;
    case kombi::DIR_RIGHT: case kombi::DIR_HALF_RIGHT: case kombi::DIR_TIGHT_RIGHT:
    case kombi::DIR_FORK_RIGHT: case kombi::DIR_HIGHWAY_OUT_R: return 1;
    case kombi::DIR_STRAIGHT: return 0;
    default: return 2;
    }
}

inline kombi::Lanes readLaneRow(const FrameView& f, int direction) {
    kombi::Lanes result;
    int side = laneSide(direction);
    if (side == 2) return result;
    const int x0 = 230, width = 270;
    // The row moves vertically with wrapped names and the next-turn panel.
    // Require a complete row, even when one divider is obscured by snow.
    for (int bottom = 197; bottom <= 268; ++bottom) {
        for (int n = 2; n <= (int)kombi::LANE_MAX; ++n) {
            int missing = 0, allowed = n >= 5 ? 1 : 0;
            for (int j = 1; j < n; ++j) {
                if (!laneDivider(f, x0 + (width * j + n / 2) / n, bottom) &&
                    ++missing > allowed) break;
            }
            if (missing > allowed) continue;
            // Do not collapse a wider row into a subset (e.g. 6 lanes
            // into 2) or read the map underneath a short card.
            int dark = 0;
            bool extra = false;
            for (int x = x0; x < x0 + width; x += 3) {
                int sat;
                if (pixelLumaSat(f, scaleX(x, f.width), scaleY(bottom + 6, f.height), sat) < 30) ++dark;
                int offset = ((x - x0) * n) % width;
                if (offset > 5 * n && offset < width - 5 * n && laneDivider(f, x, bottom)) {
                    extra = true;
                    break;
                }
            }
            if (extra || dark < 75) continue;
            kombi::Lanes row;
            int take = 0;
            for (int i = 0; i < n; ++i) {
                int cx = x0 + (width * (2 * i + 1) + n) / (2 * n);
                kombi::Lane lane;
                if (!readLaneArrow(f, cx, bottom, width / (2 * n), lane)) break;
                if (lane.kind == kombi::LANE_TAKE) {
                    if (laneSide(lane.arrow) != side) break;
                    ++take;
                }
                row.push_back(lane);
            }
            if ((int)row.size() != n || !take) continue;
            if (!result.empty() && result != row) return kombi::Lanes();
            result.swap(row);
        }
    }
    return result;
}

// Locate the dynamic horizontal split between the turn icon and the leading distance digit
// across a wide top-band scan so Waze's +/-60 px horizontal slide transitions never clip digits or icons.
inline bool findIconAndDistSpans(const FrameView& f, int cx, int cy, int cw, bool dark_bg, int bg, bool snow,
                                 int& irx, int& irw, int& drx, int& drw, int& content_left) {
    // Detect actual left card edge along the icon/distance midline so a sliding L0 black card
    // never scans bright map pixels to the left of the card (e.g. 002_L0 at card_x=179).
    int card_left = cx;
    int mid_y = cy + scaleY(56, f.height);
    if (mid_y >= 0 && mid_y < f.height) {
        for (int x = cx; x < cx + cw / 2 && x < f.width; ++x) {
            int s0 = 0;
            int L = pixelLumaSat(f, x, mid_y, s0);
            bool inside = dark_bg ? (L <= bg + 45) : (L >= bg - 55);
            if (inside) { card_left = x; break; }
        }
    }

    int scan_x0 = card_left + scaleX(6, f.width);
    int scan_x1 = cx + cw - scaleX(14, f.width);
    int scan_y0 = cy + scaleY(18, f.height);
    // On solid cards the shield can start at y=110, bridging the entire
    // icon/distance gutter and forcing a fallback that clips the first digit.
    int scan_y1 = cy + scaleY(dark_bg && bg < 10 ? 96 : 100, f.height);
    if (scan_x0 < 0) scan_x0 = 0;
    if (scan_y0 < 0) scan_y0 = 0;
    if (scan_x1 > f.width) scan_x1 = f.width;
    if (scan_y1 > f.height) scan_y1 = f.height;
    int sw = scan_x1 - scan_x0;
    if (sw < scaleX(140, f.width) || scan_y1 - scan_y0 < 16) return false;

    float denom = dark_bg ? (float)(255 - bg > 64 ? 255 - bg : 64) : (float)(bg > 64 ? bg : 64);
    std::vector<int> col_ink((size_t)sw, 0);
    for (int y = scan_y0; y < scan_y1; ++y) {
        for (int x = 0; x < sw; ++x) {
            int sat = 0;
            int L = pixelLumaSat(f, scan_x0 + x, y, sat);
            if (snow && snowPixel(L, sat)) continue;
            float v = dark_bg ? ((float)(L - bg) / denom) : ((float)(bg - L) / denom);
            if (v > 0.36f && sat < 85) ++col_ink[x];
        }
    }

    // Group active columns (>= 2 ink px) into horizontal runs, bridging <= 3 px internal gaps
    // (such as a broken vertical gap inside a gradient roundabout ring) while preserving the ~25..40 px
    // blank gutter between the turn icon and the first distance digit.
    // Drop isolated small snow/particle runs (peak col_ink < 10 and total ink < 60 px) so a
    // snowflake to the left of the icon or inside the gutter cannot corrupt the horizontal split.
    int max_bridge = scaleX(6, f.width);
    if (max_bridge < 3) max_bridge = 3;
    std::vector<std::pair<int, int> > raw_runs;
    for (int x = 0; x < sw; ++x) {
        if (col_ink[x] < 2) continue;
        if (raw_runs.empty() || x > raw_runs.back().second + max_bridge) {
            raw_runs.push_back(std::make_pair(x, x));
        } else {
            raw_runs.back().second = x;
        }
    }
    std::vector<std::pair<int, int> > runs;
    for (size_t i = 0; i < raw_runs.size(); ++i) {
        int r0 = raw_runs[i].first, r1 = raw_runs[i].second;
        int peak = 0, tot = 0;
        for (int x = r0; x <= r1; ++x) {
            if (col_ink[x] > peak) peak = col_ink[x];
            tot += col_ink[x];
        }
        if (peak < 10 && tot < 60) continue;
        runs.push_back(raw_runs[i]);
    }

    // Find the icon run: first substantial run (>= 12 px wide, not touching right card border)
    // located in the left half of the card, followed by a clear >= 12 px gutter before the distance digits.
    int min_icon_w = scaleX(14, f.width);
    if (min_icon_w < 8) min_icon_w = 8;
    int max_icon_w = scaleX(102, f.width);
    int min_gutter = scaleX(12, f.width);
    if (min_gutter < 6) min_gutter = 6;

    for (size_t i = 0; i < runs.size(); ++i) {
        int r0 = runs[i].first;
        int r1 = runs[i].second;
        int rw = r1 - r0 + 1;
        if (r0 > scaleX(180, f.width)) break;
        // Skip thin vertical card border artefacts at the very left edge
        if (rw < min_icon_w || rw > max_icon_w) continue;
        if (i + 1 >= runs.size()) break;
        int next_r0 = runs[i + 1].first;
        int gutter = next_r0 - r1 - 1;
        if (gutter < min_gutter) continue;

        int pad_i = scaleX(10, f.width);
        int gx0 = scan_x0 + r0 - pad_i;
        int gx1 = scan_x0 + r1 + (gutter / 2);
        if (gx0 < cx + 2) gx0 = cx + 2;
        if (gx1 - gx0 < scaleX(44, f.width)) {
            int extra = (scaleX(44, f.width) - (gx1 - gx0)) / 2;
            gx0 -= extra;
            if (gx0 < cx + 2) gx0 = cx + 2;
        }

        int dx0 = scan_x0 + next_r0 - (gutter / 2);
        int dx1 = scan_x1;
        if (dx1 - dx0 < scaleX(80, f.width)) continue;

        irx = gx0;
        irw = gx1 - gx0;
        drx = dx0;
        drw = dx1 - dx0;
        content_left = scan_x0 + r0 - scaleX(16, f.width);
        int min_str_left = card_left + scaleX(4, f.width);
        if (layout_guard_left(cx, card_left) > min_str_left) min_str_left = layout_guard_left(cx, card_left);
        if (content_left < min_str_left) content_left = min_str_left;
        return true;
    }

    // Fallback to nominal card offsets (e.g. narrow synthetic unit-test cards)
    irx = cx + scaleX(20, f.width);
    irw = scaleX(84, f.width);
    drx = cx + scaleX(106, f.width);
    drw = scaleX(364, f.width);
    content_left = cx + scaleX(20, f.width);
    return true;
}

// Try reading a Waze card at candidate anchor (cx, cy).
inline bool tryReadCard(const FrameView& f, int layout, int cx, int cy, int cw, int ch,
                        bool require_dark_card, ParsedBanner& out) {
    // Sample interior background luma distribution
    int sx0 = cx + scaleX(14, f.width);
    int sx1 = cx + cw - scaleX(14, f.width);
    int sy0 = cy + scaleY(10, f.height);
    int sy1 = cy + ch - scaleY(10, f.height);
    if (sx0 < 0 || sy0 < 0 || sx1 >= f.width || sy1 >= f.height || sx1 <= sx0 || sy1 <= sy0)
        return false;

    std::vector<int> lumas;
    lumas.reserve(1024);
    int dark_cnt = 0;
    for (int y = sy0; y <= sy1; y += 6) {
        for (int x = sx0; x <= sx1; x += 6) {
            int sat = 0;
            int L = pixelLumaSat(f, x, y, sat);
            lumas.push_back(L);
            if (L < 45) ++dark_cnt;
        }
    }
    if (lumas.size() < 40) return false;
    std::sort(lumas.begin(), lumas.end());
    int bg = lumas[lumas.size() / 2];

    bool dark_bg = false;
    if (require_dark_card) {
        float dark_frac = (float)dark_cnt / (float)lumas.size();
        if (bg > 38 || dark_frac < 0.60f) return false;
        dark_bg = true;
    } else {
        int near_cnt = 0;
        for (size_t i = 0; i < lumas.size(); ++i) {
            int d = lumas[i] - bg;
            if (d >= -50 && d <= 50) ++near_cnt;
        }
        float unif = (float)near_cnt / (float)lumas.size();
        if (unif < 0.65f) return false;
        if (bg >= 135)      dark_bg = false;
        else if (bg <= 115) dark_bg = true;
        else                return false;
    }

    // Dynamically locate icon & distance X spans (handles horizontal slide-in/out animations cleanly)
    int irx = 0, irw = 0, drx = 0, drw = 0, content_left = 0;
    bool snow = layout == 0 && bg < 10 && hasSnow(f, sx0, sy0, sx1, sy1);
    if (!findIconAndDistSpans(f, cx, cy, cw, dark_bg, bg, snow, irx, irw, drx, drw, content_left)) {
        return false;
    }

    // 1. Parse distance first — strict gate that rejects non-navigation cards immediately!
    int dry = cy + scaleY(28, f.height);
    int drh = scaleY(68, f.height);
    float dist_sc = 0.0f;
    std::string raw_dist = ocrLine(f, drx, dry, drw, drh, dark_bg, bg,
                                   kDistTemplates, kDistCount, false, dist_sc, snow);
    std::string dist_text;
    int unit = kombi::U_M;
    int dist_m = 0;
    if (dist_sc < 0.55f || !parseDistance(raw_dist, dist_text, unit, dist_m)) {
        return false;
    }

    // 2. Classify turn icon
    int iry = cy + scaleY(18, f.height);
    int irh = scaleY(layout == 0 ? 78 : 88, f.height);
    int dir = kombi::DIR_STRAIGHT;
    int rb_exit = 0;
    bool arrival = false;
    float angle = 0.0f;
    if (!classifyIcon(f, irx, iry, irw, irh, dark_bg, bg, dir, rb_exit, arrival, angle)) {
        return false;
    }

    // 3. OCR street line 1 (and optional wrapped line 2 on taller full-screen banners).
    //    If a full-screen card is actively sliding off the left edge (`srx` clamped against `cx`),
    //    skip street OCR when bright glyph ink is sliced directly on the left clip column.
    int srx = content_left;
    int sry = cy + scaleY(layout == 0 ? 96 : 104, f.height);
    int srw = (cx + cw - scaleX(16, f.width)) - srx;
    int srh = scaleY(layout == 0 ? 52 : 44, f.height);
    float str_sc = 0.0f;
    std::string road;
    bool left_clipped = false;
    if (layout == 0 && srx <= cx + scaleX(6, f.width)) {
        int edge_ink = 0;
        for (int yy = sry + 2; yy < sry + srh - 2 && yy < f.height; ++yy) {
            int s0 = 0, s1 = 0;
            if (pixelLumaSat(f, srx, yy, s0) > 120 || pixelLumaSat(f, srx + 1, yy, s1) > 120) ++edge_ink;
        }
        if (edge_ink >= 3) left_clipped = true;
    }
    if (!left_clipped && srw > scaleX(60, f.width)) {
        road = ocrLine(f, srx, sry, srw, srh, dark_bg, bg,
                       kStreetTemplates, kStreetCount, true, str_sc, snow);
        if (str_sc < 0.58f) {
            road.clear();
        } else if (layout == 0) {
            // Check if the black card extends downward to hold a second wrapped street line
            int y_line2 = cy + scaleY(144, f.height);
            int h_line2 = scaleY(42, f.height);
            if (y_line2 + h_line2 <= f.height) {
                int dark2 = 0, tot2 = 0;
                for (int yy = y_line2 + 4; yy < y_line2 + h_line2 - 4; yy += 6) {
                    for (int xx = srx + 10; xx < srx + srw - 10; xx += 12) {
                        int s2 = 0;
                        if (pixelLumaSat(f, xx, yy, s2) < 42) ++dark2;
                        ++tot2;
                    }
                }
                if (tot2 > 0 && (float)dark2 >= 0.65f * (float)tot2) {
                    float sc2 = 0.0f;
                    std::string road2 = ocrLine(f, srx, y_line2, srw, h_line2, dark_bg, bg,
                                                kStreetTemplates, kStreetCount, true, sc2, snow);
                    if (!road2.empty() && sc2 >= 0.62f) {
                        road += ' ';
                        road += road2;
                        str_sc = 0.5f * (str_sc + sc2);
                    }
                }
            }
        }
    }

    out.valid = true;
    out.layout = layout;
    out.direction = dir;
    out.roundabout_exit = rb_exit;
    out.arrival = arrival;
    out.unit = unit;
    out.distance_m = dist_m;
    out.dist_text = dist_text;
    out.road = road;
    out.dist_score = dist_sc;
    out.street_score = str_sc;
    out.icon_angle = angle;
    if (layout == 0 && !arrival) out.lanes = readLaneRow(f, dir);
    return true;
}

} // namespace detail

// Parse one captured framebuffer for a Waze CarPlay turn banner (full-screen or Dashboard split).
inline ParsedBanner parseFrame(const FrameView& f) {
    ParsedBanner res;
    if (!f.data || f.width < 320 || f.height < 180) return res;

    // Layout 0: Full-screen Waze (top-left solid black banner)
    if (detail::tryReadCard(f, 0,
                            detail::scaleX(122, f.width), detail::scaleY(12, f.height),
                            detail::scaleX(487, f.width), detail::scaleY(167, f.height),
                            true, res)) {
        return res;
    }

    // Layout 1: CarPlay Dashboard split-screen (top-right frosted widget).
    // Card left edge sits around x=878 on 1440x540; starting at 880 avoids clipping the first
    // letter when Waze slides the content left during maneuver transitions (e.g. x=888).
    static const int kDashYs[4] = { 19, 55, 37, 5 };
    for (int i = 0; i < 4; ++i) {
        if (detail::tryReadCard(f, 1,
                                detail::scaleX(880, f.width), detail::scaleY(kDashYs[i], f.height),
                                detail::scaleX(542, f.width), detail::scaleY(144, f.height),
                                false, res)) {
            return res;
        }
    }

    return res;
}

// Temporal filter: Debounce(2) on maneuver direction, immediate distance updates, StreetHold,
// and CardHold(4000ms) across brief popups/transitions.
class WazeTracker {
public:
    WazeTracker(int debounce_frames = 2, int64_t card_hold_ms = 4000)
        : debounce_n_(debounce_frames < 1 ? 1 : debounce_frames),
          hold_ms_(card_hold_ms),
          cand_dir_(-1), cand_rb_(0), cand_arr_(false), cand_count_(0),
          cand_road_count_(0),
          pending_distance_(-1), last_seen_ms_(0), last_nonzero_dist_ms_(0), active_(false) {}

    void reset() {
        cand_dir_ = -1; cand_rb_ = 0; cand_arr_ = false; cand_count_ = 0;
        pending_lanes_.clear();
        cand_road_.clear(); cand_road_count_ = 0;
        pending_distance_ = -1;
        last_seen_ms_ = 0;
        last_nonzero_dist_ms_ = 0;
        active_ = false;
        cur_ = ParsedBanner();
    }

    // Feed one parsed frame at monotonic timestamp `now_ms`. Returns current stabilized state.
    const ParsedBanner& update(const ParsedBanner& obs, int64_t now_ms) {
        if (!obs.valid) {
            pending_distance_ = -1;
            cand_count_ = 0;
            pending_lanes_.clear();
            cur_.lanes.clear();
            if (active_ && (now_ms - last_seen_ms_) >= hold_ms_) {
                active_ = false;
                cur_ = ParsedBanner();
            }
            return cur_;
        }

        // Unlike the street, never hold a lane recommendation over a
        // missing row, layout switch or maneuver change. Confirm twice.
        bool have_row = obs.layout == 0 && !obs.arrival && !obs.lanes.empty();
        bool confirmed = have_row && cand_dir_ == obs.direction &&
                         cand_rb_ == obs.roundabout_exit && cand_arr_ == obs.arrival &&
                         now_ms - last_seen_ms_ <= 1500 && pending_lanes_ == obs.lanes;
        if (have_row) pending_lanes_ = obs.lanes;
        else pending_lanes_.clear();
        if (!confirmed) cur_.lanes.clear();
        int64_t elapsed = now_ms - last_seen_ms_;
        last_seen_ms_ = now_ms;

        bool same_active = active_ &&
                           obs.direction == cur_.direction &&
                           obs.roundabout_exit == cur_.roundabout_exit &&
                           obs.arrival == cur_.arrival;
        if (same_active) {
            if (confirmed) cur_.lanes = obs.lanes;
            cand_dir_ = obs.direction;
            cand_rb_ = obs.roundabout_exit;
            cand_arr_ = obs.arrival;
            cand_count_ = debounce_n_;
            // Reject impossible >150m -> 0m transient Waze recalculation drops (e.g. 2.5 km -> 0 m -> 2.4 km)
            // so cphud-hg never falsely enters High-Guidance at highway/boulevard distances.
            bool bogus_zero_drop = (obs.distance_m == 0 && cur_.distance_m > 150 &&
                                    last_nonzero_dist_ms_ > 0 && (now_ms - last_nonzero_dist_ms_) < 5000);
            // A single misread near the GS3 threshold can switch the entire
            // display. Confirm large jumps on a second nearby sample while
            // the same turn is approaching. Do not delay the next maneuver.
            bool jump = elapsed >= 0 && elapsed <= 1100 && cur_.distance_m >= 60 &&
                        (cur_.distance_m <= 300 || obs.distance_m <= 300) &&
                        abs(obs.distance_m - cur_.distance_m) >= 90 &&
                        (obs.road.empty() || obs.road == cur_.road);
            bool wait = jump && (pending_distance_ < 0 || abs(obs.distance_m - pending_distance_) > 50);
            pending_distance_ = wait ? obs.distance_m : -1;
            if (!bogus_zero_drop && !wait) {
                cur_.dist_text = obs.dist_text;
                cur_.unit = obs.unit;
                cur_.distance_m = obs.distance_m;
                cur_.dist_score = obs.dist_score;
                if (obs.distance_m > 0) last_nonzero_dist_ms_ = now_ms;
            }
            cur_.layout = obs.layout;
            cur_.icon_angle = obs.icon_angle;
            // StreetHold: populate an initially empty street immediately; require 2 consecutive matching
            // frames + strong confidence before replacing an already-shown street on the same maneuver.
            float min_sscore = (!cur_.road.empty() && cur_.street_score >= 0.78f)
                                   ? (cur_.street_score - 0.04f)
                                   : 0.62f;
            if (!obs.road.empty() && obs.street_score >= min_sscore) {
                if (cur_.road.empty() || obs.road == cur_.road) {
                    cur_.road = obs.road;
                    if (obs.street_score > cur_.street_score) cur_.street_score = obs.street_score;
                    cand_road_.clear();
                    cand_road_count_ = 0;
                } else {
                    if (obs.road == cand_road_) ++cand_road_count_;
                    else { cand_road_ = obs.road; cand_road_count_ = 1; }
                    if (cand_road_count_ >= 2) {
                        cur_.road = obs.road;
                        cur_.street_score = obs.street_score;
                        cand_road_.clear();
                        cand_road_count_ = 0;
                    }
                }
            } else {
                cand_road_.clear();
                cand_road_count_ = 0;
            }
            return cur_;
        }

        pending_distance_ = -1;
        // Debounce new maneuver direction
        if (obs.direction == cand_dir_ && obs.roundabout_exit == cand_rb_ && obs.arrival == cand_arr_) {
            ++cand_count_;
        } else {
            cand_dir_ = obs.direction;
            cand_rb_ = obs.roundabout_exit;
            cand_arr_ = obs.arrival;
            cand_count_ = 1;
        }

        if (cand_count_ >= debounce_n_) {
            std::string prev_road = cur_.road;
            float prev_sscore = cur_.street_score;
            bool was_active = active_;
            active_ = true;
            cur_ = obs;
            if (!confirmed) cur_.lanes.clear();
            cand_road_.clear();
            cand_road_count_ = 0;
            if (obs.distance_m > 0) last_nonzero_dist_ms_ = now_ms;
            if (cur_.road.empty() && was_active && !prev_road.empty()) {
                cur_.road = prev_road;
                cur_.street_score = prev_sscore;
            }
        }
        return cur_;
    }

    const ParsedBanner& current() const { return cur_; }

private:
    int debounce_n_;
    int64_t hold_ms_;
    int cand_dir_;
    int cand_rb_;
    bool cand_arr_;
    int cand_count_;
    kombi::Lanes pending_lanes_;
    std::string cand_road_;
    int cand_road_count_;
    int pending_distance_;
    int64_t last_seen_ms_;
    int64_t last_nonzero_dist_ms_;
    bool active_;
    ParsedBanner cur_;
};

} // namespace waze
} // namespace cp

#endif
