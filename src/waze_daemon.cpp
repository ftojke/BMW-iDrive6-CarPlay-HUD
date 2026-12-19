// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI: standalone Waze CarPlay banner capture daemon (cphud-waze).
//
// Reads display 0 via QNX 6.5 libscreen.so.1 (screen_read_display, loaded via dlopen), parses the
// Waze turn banner (full-screen black card OR CarPlay Dashboard split-screen frosted widget),
// stabilizes transitions with WazeTracker, and atomically writes /dev/shmem/cphud_waze.state for
// hook/cp_hook.c to forward through its existing SOME/IP 0xB006 KombiClient.
//
// Power / CPU safety:
//   - Only captures when /dev/shmem/cphud_waze.ctl starts with '1' (written by cp_hook.c when
//     sourceSupportsRouteGuidance == NO, e.g. Waze). When '0' or absent (Apple Maps, Google Maps,
//     no CarPlay), sleeps at 1 Hz with 0% capture/libscreen CPU.
//   - Arms a 10-second SIGALRM watchdog around every libscreen call so a compositor stall can
//     never hang the process.
//   - Offline mode (--ppm <file>) works on both host PC and HU for testing without libscreen.

#include "waze_banner.hpp"
#include "waze_ipc.h"
#include "cp_log.h"

#include <errno.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <dlfcn.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/statvfs.h>
#include <unistd.h>
#endif

static volatile sig_atomic_t g_quit = 0;

static void on_sigterm(int sig) {
    (void)sig;
    g_quit = 1;
}

#ifndef _WIN32
static void on_alarm(int sig) {
    (void)sig;
    static const char msg[] = "cphud-waze: libscreen watchdog timeout (10s), exiting cleanly\n";
    ssize_t nw = write(2, msg, sizeof(msg) - 1);
    (void)nw;
    _exit(19);
}
#endif

static int64_t monotonic_ms(void) {
#ifdef _WIN32
    return (int64_t)((double)clock() * 1000.0 / (double)CLOCKS_PER_SEC);
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
#endif
}

static void log_msg(const char* log_path, const char* msg) {
    static cp_log_sink_t sink = CP_LOG_INIT;
    cp_log_write(&sink, log_path, CP_WAZE_LOG_PATH, CP_WAZE_LOG_MAX, monotonic_ms(), 1, msg);
}

static bool read_ppm_token(FILE* f, char* out, size_t cap, int* cx, int* cy, int* fw, int* fh, bool* has_crop) {
    int c;
    while (true) {
        c = fgetc(f);
        if (c == EOF) return false;
        if (c == '#') {
            char line[256];
            if (fgets(line, (int)sizeof(line), f)) {
                int x0 = 0, y0 = 0, full_w = 0, full_h = 0;
                if (sscanf(line, " crop %d %d %d %d", &x0, &y0, &full_w, &full_h) == 4 &&
                    full_w > 0 && full_h > 0 && x0 >= 0 && y0 >= 0) {
                    *cx = x0; *cy = y0; *fw = full_w; *fh = full_h; *has_crop = true;
                }
            }
            continue;
        }
        if (c != ' ' && c != '\t' && c != '\r' && c != '\n') break;
    }
    size_t n = 0;
    while (c != EOF && c != ' ' && c != '\t' && c != '\r' && c != '\n') {
        if (n + 1 < cap) out[n++] = (char)c;
        c = fgetc(f);
    }
    out[n] = '\0';
    return n > 0;
}

static bool load_ppm(const char* path, int& w, int& h, std::vector<uint8_t>& rgb) {
    FILE* f = fopen(path, "rb");
    if (!f) return false;
    char tok[32];
    int cx = 0, cy = 0, fw = 0, fh = 0;
    bool has_crop = false;
    if (!read_ppm_token(f, tok, sizeof(tok), &cx, &cy, &fw, &fh, &has_crop) || strcmp(tok, "P6") != 0) {
        fclose(f); return false;
    }
    int cw = 0, ch = 0, maxv = 0;
    if (!read_ppm_token(f, tok, sizeof(tok), &cx, &cy, &fw, &fh, &has_crop)) { fclose(f); return false; }
    cw = atoi(tok);
    if (!read_ppm_token(f, tok, sizeof(tok), &cx, &cy, &fw, &fh, &has_crop)) { fclose(f); return false; }
    ch = atoi(tok);
    if (!read_ppm_token(f, tok, sizeof(tok), &cx, &cy, &fw, &fh, &has_crop)) { fclose(f); return false; }
    maxv = atoi(tok);
    if (cw <= 0 || ch <= 0 || maxv != 255) { fclose(f); return false; }

    size_t cn = (size_t)cw * (size_t)ch * 3;
    std::vector<uint8_t> crop(cn);
    bool ok = (fread(&crop[0], 1, cn, f) == cn);
    fclose(f);
    if (!ok) return false;

    if (has_crop && cx + cw <= fw && cy + ch <= fh) {
        w = fw; h = fh;
        rgb.assign((size_t)fw * (size_t)fh * 3, 0);
        for (int y = 0; y < ch; ++y) {
            memcpy(&rgb[((size_t)(cy + y) * (size_t)fw + (size_t)cx) * 3],
                   &crop[(size_t)y * (size_t)cw * 3],
                   (size_t)cw * 3);
        }
    } else {
        w = cw; h = ch;
        rgb.swap(crop);
    }
    return true;
}

static bool save_crop_ppm(const char* path, const cp::waze::FrameView& fv, int x0, int y0, int cw, int ch) {
    if (x0 < 0) x0 = 0;
    if (y0 < 0) y0 = 0;
    if (x0 + cw > fv.width) cw = fv.width - x0;
    if (y0 + ch > fv.height) ch = fv.height - y0;
    if (cw <= 0 || ch <= 0) return false;

    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n# crop %d %d %d %d\n%d %d\n255\n", x0, y0, fv.width, fv.height, cw, ch);
    std::vector<uint8_t> row((size_t)cw * 3);
    for (int y = 0; y < ch; ++y) {
        const uint8_t* src = fv.data + (size_t)(y0 + y) * (size_t)fv.stride;
        if (fv.fmt == cp::waze::FMT_BGRX) {
            for (int x = 0; x < cw; ++x) {
                const uint8_t* p = src + (size_t)(x0 + x) * 4;
                row[(size_t)x * 3 + 0] = p[2];
                row[(size_t)x * 3 + 1] = p[1];
                row[(size_t)x * 3 + 2] = p[0];
            }
        } else {
            memcpy(&row[0], src + (size_t)x0 * 3, (size_t)cw * 3);
        }
        if (fwrite(&row[0], 1, row.size(), f) != row.size()) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

static int read_ctl_enabled(const char* ctl_path) {
    FILE* f = fopen(ctl_path, "rb");
    if (!f) return 0;
    char buf[64];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    int en = 0;
    long owner_pid = 0;
    int got = sscanf(buf, "%d %ld", &en, &owner_pid);
    if (got < 1 || en != 1) return 0;
#ifndef _WIN32
    if (got >= 2 && owner_pid > 1) {
        if (kill((pid_t)owner_pid, 0) != 0 && errno != EPERM) return 0;
    }
#endif
    return 1;
}

// Left to right. '+' marks a recommended lane, e.g. S,S,+R.
static std::string lane_signature(const cp::waze::ParsedBanner& b) {
    static const char* const arrows[] = {"?", "S", "HL", "HR", "TL", "TR", "L", "R", "UL", "UR"};
    std::string s;
    for (size_t i = 0; i < b.lanes.size(); ++i) {
        const cp::kombi::Lane& lane = b.lanes[i];
        if (i) s += ',';
        if (lane.kind == cp::kombi::LANE_TAKE) s += '+';
        s += lane.arrow < sizeof(arrows) / sizeof(arrows[0]) ? arrows[lane.arrow] : "?";
    }
    return s.empty() ? "-" : s;
}

static void fill_state(cp_waze_state_t& st, const cp::waze::ParsedBanner& b, int64_t now_ms) {
    memset(&st, 0, sizeof(st));
    st.magic   = CP_WAZE_STATE_MAGIC;
    st.version = CP_WAZE_STATE_VERSION;
    st.flags   = (uint16_t)(b.layout >= 0 ? b.layout : 0);
    st.ts_ms   = now_ms;
    st.valid   = b.valid ? 1 : 0;
    if (b.valid) {
        st.direction       = b.direction;
        st.roundabout_exit = b.roundabout_exit;
        st.arrival         = b.arrival ? 1 : 0;
        st.unit            = b.unit;
        st.distance_m      = b.distance_m;
        strncpy(st.dist_text, b.dist_text.c_str(), sizeof(st.dist_text) - 1);
        strncpy(st.road, b.road.c_str(), sizeof(st.road) - 1);
        if (!b.lanes.empty() && b.lanes.size() <= CP_WAZE_MAX_LANES) {
            st.flags |= CP_WAZE_HAS_LANES;
            st.lane_count = (int32_t)b.lanes.size();
            for (size_t i = 0; i < b.lanes.size(); ++i) {
                st.lane_kind[i] = b.lanes[i].kind;
                st.lane_arrow[i] = b.lanes[i].arrow;
            }
        }
    }
}

static void write_state_atomic(const cp::waze::ParsedBanner& b, int64_t now_ms) {
    cp_waze_state_t st;
    fill_state(st, b, now_ms);
#ifndef _WIN32
    // Note: QNX /dev/shmem does not support rename() (returns ENOSYS). Overwriting the
    // fixed-size snapshot in place via a single pwrite() avoids truncation and
    // is a single procnto IPC write.
    int fd = open(CP_WAZE_STATE_PATH, O_WRONLY | O_CREAT, 0666);
    if (fd < 0) return;
    ssize_t wr = pwrite(fd, &st, sizeof(st), 0);
    (void)wr;
    close(fd);
#else
    FILE* f = fopen(CP_WAZE_STATE_PATH, "wb");
    if (!f) return;
    size_t n = fwrite(&st, 1, sizeof(st), f);
    (void)n;
    fclose(f);
#endif
}

#ifndef _WIN32
// ---- QNX 6.5 libscreen.so.1 runtime grabber (zero link-time libscreen dependency) ----
enum {
    SCREEN_DISPLAY_MANAGER_CONTEXT = (1 << 3),
    SCREEN_PROPERTY_BUFFER_PIXELS  = 5,
    SCREEN_PROPERTY_FORMAT         = 14,
    SCREEN_PROPERTY_POINTER        = 34,
    SCREEN_PROPERTY_RENDER_BUFFERS = 37,
    SCREEN_PROPERTY_SIZE           = 40,
    SCREEN_PROPERTY_STRIDE         = 44,
    SCREEN_PROPERTY_USAGE          = 48,
    SCREEN_PROPERTY_DISPLAY_COUNT  = 59,
    SCREEN_PROPERTY_DISPLAYS       = 60,
    SCREEN_FORMAT_RGBA8888         = 8,
    SCREEN_USAGE_READ              = (1 << 1),
    SCREEN_USAGE_HW_NATIVE         = (1 << 3)
};

class ScreenGrabber {
public:
    typedef int (*fn_create_context)(void**, int);
    typedef int (*fn_destroy_context)(void*);
    typedef int (*fn_get_ctx_iv)(void*, int, int*);
    typedef int (*fn_get_ctx_pv)(void*, int, void**);
    typedef int (*fn_get_disp_iv)(void*, int, int*);
    typedef int (*fn_create_pixmap)(void**, void*);
    typedef int (*fn_destroy_pixmap)(void*);
    typedef int (*fn_set_pix_iv)(void*, int, const int*);
    typedef int (*fn_create_pix_buf)(void*);
    typedef int (*fn_get_pix_pv)(void*, int, void**);
    typedef int (*fn_get_buf_iv)(void*, int, int*);
    typedef int (*fn_get_buf_pv)(void*, int, void**);
    typedef int (*fn_read_display)(void*, void*, int, const int*, int);

    ScreenGrabber()
        : lib_(0), ctx_(0), disp_(0), pix_(0), buf_(0), ptr_(0), w_(0), h_(0), stride_(0),
          p_create_ctx_(0), p_destroy_ctx_(0), p_get_ctx_iv_(0), p_get_ctx_pv_(0),
          p_get_disp_iv_(0), p_create_pix_(0), p_destroy_pix_(0), p_set_pix_iv_(0),
          p_create_pix_buf_(0), p_get_pix_pv_(0), p_get_buf_iv_(0), p_get_buf_pv_(0),
          p_read_display_(0) {}

    ~ScreenGrabber() { close(); }

    bool open(int disp_idx, const char* log_path) {
        if (ctx_) return true;
        alarm(10);
        if (!lib_) {
            lib_ = dlopen("/lib/libscreen.so.1", RTLD_LAZY);
            if (!lib_) {
                alarm(0);
                log_msg(log_path, "screen: dlopen(/lib/libscreen.so.1) failed");
                return false;
            }
            p_create_ctx_     = (fn_create_context)dlsym(lib_, "screen_create_context");
            p_destroy_ctx_    = (fn_destroy_context)dlsym(lib_, "screen_destroy_context");
            p_get_ctx_iv_     = (fn_get_ctx_iv)dlsym(lib_, "screen_get_context_property_iv");
            p_get_ctx_pv_     = (fn_get_ctx_pv)dlsym(lib_, "screen_get_context_property_pv");
            p_get_disp_iv_    = (fn_get_disp_iv)dlsym(lib_, "screen_get_display_property_iv");
            p_create_pix_     = (fn_create_pixmap)dlsym(lib_, "screen_create_pixmap");
            p_destroy_pix_    = (fn_destroy_pixmap)dlsym(lib_, "screen_destroy_pixmap");
            p_set_pix_iv_     = (fn_set_pix_iv)dlsym(lib_, "screen_set_pixmap_property_iv");
            p_create_pix_buf_ = (fn_create_pix_buf)dlsym(lib_, "screen_create_pixmap_buffer");
            p_get_pix_pv_     = (fn_get_pix_pv)dlsym(lib_, "screen_get_pixmap_property_pv");
            p_get_buf_iv_     = (fn_get_buf_iv)dlsym(lib_, "screen_get_buffer_property_iv");
            p_get_buf_pv_     = (fn_get_buf_pv)dlsym(lib_, "screen_get_buffer_property_pv");
            p_read_display_   = (fn_read_display)dlsym(lib_, "screen_read_display");
            if (!p_create_ctx_ || !p_destroy_ctx_ || !p_get_ctx_iv_ || !p_get_ctx_pv_ ||
                !p_get_disp_iv_ || !p_create_pix_ || !p_destroy_pix_ || !p_set_pix_iv_ ||
                !p_create_pix_buf_ || !p_get_pix_pv_ || !p_get_buf_iv_ || !p_get_buf_pv_ ||
                !p_read_display_) {
                alarm(0);
                log_msg(log_path, "screen: missing libscreen symbols");
                return false;
            }
        }

        if (p_create_ctx_(&ctx_, SCREEN_DISPLAY_MANAGER_CONTEXT) != 0) {
            alarm(0);
            log_msg(log_path, "screen: screen_create_context failed");
            return false;
        }
        int ndisp = 0;
        void* disps[8];
        memset(disps, 0, sizeof(disps));
        if (p_get_ctx_iv_(ctx_, SCREEN_PROPERTY_DISPLAY_COUNT, &ndisp) != 0 || ndisp <= disp_idx) {
            close();
            alarm(0);
            log_msg(log_path, "screen: display count query failed");
            return false;
        }
        if (ndisp > 8) ndisp = 8;
        if (p_get_ctx_pv_(ctx_, SCREEN_PROPERTY_DISPLAYS, disps) != 0) {
            close();
            alarm(0);
            return false;
        }
        disp_ = disps[disp_idx];
        int sz[2] = {0, 0};
        if (p_get_disp_iv_(disp_, SCREEN_PROPERTY_SIZE, sz) != 0 || sz[0] <= 0 || sz[1] <= 0) {
            close();
            alarm(0);
            return false;
        }
        w_ = sz[0]; h_ = sz[1];

        int usage = SCREEN_USAGE_READ | SCREEN_USAGE_HW_NATIVE;
        int fmt = SCREEN_FORMAT_RGBA8888;
        if (p_create_pix_(&pix_, ctx_) != 0 ||
            p_set_pix_iv_(pix_, SCREEN_PROPERTY_USAGE, &usage) != 0 ||
            p_set_pix_iv_(pix_, SCREEN_PROPERTY_FORMAT, &fmt) != 0 ||
            p_set_pix_iv_(pix_, SCREEN_PROPERTY_BUFFER_PIXELS, sz) != 0 ||
            p_create_pix_buf_(pix_) != 0 ||
            p_get_pix_pv_(pix_, SCREEN_PROPERTY_RENDER_BUFFERS, &buf_) != 0 || !buf_ ||
            p_get_buf_pv_(buf_, SCREEN_PROPERTY_POINTER, &ptr_) != 0 || !ptr_ ||
            p_get_buf_iv_(buf_, SCREEN_PROPERTY_STRIDE, &stride_) != 0 || stride_ < w_ * 4) {
            close();
            alarm(0);
            log_msg(log_path, "screen: pixmap setup failed");
            return false;
        }
        alarm(0);
        char b[128];
        snprintf(b, sizeof(b), "screen: opened display[%d] %dx%d stride=%d", disp_idx, w_, h_, stride_);
        log_msg(log_path, b);
        return true;
    }

    bool grab(cp::waze::FrameView& out) {
        if (!ctx_ || !disp_ || !buf_ || !ptr_) return false;
        alarm(10);
        int rc = p_read_display_(disp_, buf_, 0, 0, 0);
        alarm(0);
        if (rc != 0) return false;
        out = cp::waze::FrameView((const uint8_t*)ptr_, w_, h_, stride_, cp::waze::FMT_BGRX);
        return true;
    }

    void close() {
        if (pix_ && p_destroy_pix_) { p_destroy_pix_(pix_); pix_ = 0; }
        if (ctx_ && p_destroy_ctx_) { p_destroy_ctx_(ctx_); ctx_ = 0; }
        disp_ = 0; buf_ = 0; ptr_ = 0; w_ = 0; h_ = 0; stride_ = 0;
    }

private:
    void *lib_, *ctx_, *disp_, *pix_, *buf_, *ptr_;
    int w_, h_, stride_;
    fn_create_context p_create_ctx_;
    fn_destroy_context p_destroy_ctx_;
    fn_get_ctx_iv p_get_ctx_iv_;
    fn_get_ctx_pv p_get_ctx_pv_;
    fn_get_disp_iv p_get_disp_iv_;
    fn_create_pixmap p_create_pix_;
    fn_destroy_pixmap p_destroy_pix_;
    fn_set_pix_iv p_set_pix_iv_;
    fn_create_pix_buf p_create_pix_buf_;
    fn_get_pix_pv p_get_pix_pv_;
    fn_get_buf_iv p_get_buf_iv_;
    fn_get_buf_pv p_get_buf_pv_;
    fn_read_display p_read_display_;
};

// Optional opt-in banner-crop recorder for field calibration (0 writes unless rec dir exists).
// Saves ~330 KB lossless P6 PPM crops with "# crop x0 y0 fw fh" headers (directly replayable via --ppm)
// into /var/opt/aa-cp/waze_rec (persistent) or /dev/shmem/waze_rec (RAM), guarded by statvfs >= 32 MB free
// and a hard 60-image cap.
class BannerRecorder {
public:
    enum { MAX_IMAGES = 60, MAX_MISS_EVENTS = 8 };

    BannerRecorder()
        : last_probe_ms_(0), last_save_ms_(0), last_miss_ms_(0),
          img_count_(0), miss_events_(0), miss_streak_(0),
          had_valid_(false), cap_logged_(false) {}

    void reset() {
        miss_streak_ = 0;
        had_valid_ = false;
        last_key_.clear();
    }

    void maybeRecord(const cp::waze::FrameView& fv, const cp::waze::ParsedBanner& obs,
                     int64_t now_ms, const char* log_path) {
        if (dir_.empty() || (now_ms - last_probe_ms_) >= 2000) {
            last_probe_ms_ = now_ms;
            std::string found = findDir();
            if (found != dir_) {
                dir_ = found;
                img_count_ = 0;
                miss_events_ = 0;
                miss_streak_ = 0;
                cap_logged_ = false;
                last_key_.clear();
                if (!dir_.empty()) {
                    img_count_ = scanExistingCount(dir_);
                    char m[200];
                    snprintf(m, sizeof(m), "rec: active dir=%s existing=%d/%d",
                             dir_.c_str(), img_count_, (int)MAX_IMAGES);
                    log_msg(log_path, m);
                }
            }
        }
        if (dir_.empty()) return;
        if (img_count_ >= MAX_IMAGES) {
            if (!cap_logged_) {
                cap_logged_ = true;
                log_msg(log_path, "rec: reached 60-image cap, stopping");
            }
            return;
        }

        if (obs.valid) {
            had_valid_ = true;
            miss_streak_ = 0;
            char key[200];
            snprintf(key, sizeof(key), "%d|%d|%d|%d|%d|%s|%s",
                     obs.layout, obs.direction, obs.roundabout_exit,
                     obs.arrival ? 1 : 0, obs.unit, lane_signature(obs).c_str(), obs.road.c_str());
            bool key_changed = (last_key_ != key);
            bool periodic = (last_save_ms_ == 0) || ((now_ms - last_save_ms_) >= 10000);
            if (!key_changed && !periodic) return;
            if ((now_ms - last_save_ms_) < 1500) return;

            if (!hasFreeSpace(dir_, log_path)) return;

            int x0 = (obs.layout == 1) ? 876 : 110;
            int cw = (obs.layout == 1) ? 564 : 560;
            int y0 = 0, ch = 280;
            char fname[64], full[256];
            snprintf(fname, sizeof(fname), "%03d_L%d_%s.ppm",
                     img_count_ + 1, obs.layout, cp::kombi::directionName(obs.direction));
            snprintf(full, sizeof(full), "%s/%s", dir_.c_str(), fname);
            if (save_crop_ppm(full, fv, x0, y0, cw, ch)) {
                ++img_count_;
                last_save_ms_ = now_ms;
                last_key_ = key;
                appendCsv(now_ms, key_changed ? "chg" : "tick", obs, fname);
            }
        } else {
            ++miss_streak_;
            if (miss_events_ >= MAX_MISS_EVENTS) return;
            bool after_valid = (had_valid_ && miss_streak_ == 6);
            bool periodic_miss = (miss_streak_ >= 6 && (last_miss_ms_ == 0 || (now_ms - last_miss_ms_) >= 25000));
            if (!after_valid && !periodic_miss) return;
            if (img_count_ + 2 > MAX_IMAGES) return;
            if (!hasFreeSpace(dir_, log_path)) return;

            char f0[64], f1[64], p0[256], p1[256];
            snprintf(f0, sizeof(f0), "%03d_miss_L0.ppm", img_count_ + 1);
            snprintf(f1, sizeof(f1), "%03d_miss_L1.ppm", img_count_ + 2);
            snprintf(p0, sizeof(p0), "%s/%s", dir_.c_str(), f0);
            snprintf(p1, sizeof(p1), "%s/%s", dir_.c_str(), f1);
            bool ok0 = save_crop_ppm(p0, fv, 110, 0, 560, 280);
            bool ok1 = save_crop_ppm(p1, fv, 876, 0, 564, 280);
            if (ok0) { ++img_count_; appendCsv(now_ms, "miss", obs, f0); }
            if (ok1) { ++img_count_; appendCsv(now_ms, "miss", obs, f1); }
            if (ok0 || ok1) {
                ++miss_events_;
                last_miss_ms_ = now_ms;
                had_valid_ = false;
            }
        }
    }

private:
    static bool isDir(const char* p) {
        struct stat st;
        return (stat(p, &st) == 0) && S_ISDIR(st.st_mode);
    }

    static std::string findDir() {
        if (isDir(CP_WAZE_REC_VAR_DIR))   return std::string(CP_WAZE_REC_VAR_DIR);
        if (isDir(CP_WAZE_REC_SHMEM_DIR)) return std::string(CP_WAZE_REC_SHMEM_DIR);
        return std::string();
    }

    static int scanExistingCount(const std::string& d) {
        std::string csv = d + "/index.csv";
        FILE* f = fopen(csv.c_str(), "rb");
        if (!f) return 0;
        int lines = 0;
        char buf[512];
        while (fgets(buf, (int)sizeof(buf), f)) ++lines;
        fclose(f);
        return (lines > 1) ? (lines - 1) : 0;
    }

    bool hasFreeSpace(const std::string& d, const char* log_path) {
        struct statvfs sv;
        if (statvfs(d.c_str(), &sv) != 0) return false;
        unsigned long long free_bytes = (unsigned long long)sv.f_bavail * (unsigned long long)sv.f_frsize;
        if (free_bytes < 32ULL * 1024ULL * 1024ULL) {
            if (!cap_logged_) {
                cap_logged_ = true;
                log_msg(log_path, "rec: <32 MB free space, stopping");
            }
            return false;
        }
        return true;
    }

    void appendCsv(int64_t now_ms, const char* ev, const cp::waze::ParsedBanner& obs, const char* fname) {
        std::string csv = dir_ + "/index.csv";
        struct stat st;
        bool need_hdr = (stat(csv.c_str(), &st) != 0 || st.st_size == 0);
        FILE* f = fopen(csv.c_str(), "a");
        if (!f) return;
        if (need_hdr) {
            fprintf(f, "seq,ts_ms,event,valid,layout,dir,dir_name,rbx,arrival,dist,unit,road,dist_score,str_score,angle,file\n");
        }
        std::string safe_road = obs.road;
        for (size_t i = 0; i < safe_road.size(); ++i) {
            if (safe_road[i] == ',' || safe_road[i] == '\n' || safe_road[i] == '\r') safe_road[i] = ' ';
        }
        fprintf(f, "%d,%lld,%s,%d,%d,%d,%s,%d,%d,%s,%s,%s,%.2f,%.2f,%.1f,%s\n",
                img_count_, (long long)now_ms, ev, obs.valid ? 1 : 0, obs.layout,
                obs.direction, cp::kombi::directionName(obs.direction),
                obs.roundabout_exit, obs.arrival ? 1 : 0,
                obs.dist_text.c_str(), cp::kombi::unitName(obs.unit),
                safe_road.c_str(), obs.dist_score, obs.street_score, obs.icon_angle, fname);
        fclose(f);
    }

    std::string dir_;
    std::string last_key_;
    int64_t last_probe_ms_;
    int64_t last_save_ms_;
    int64_t last_miss_ms_;
    int img_count_;
    int miss_events_;
    int miss_streak_;
    bool had_valid_;
    bool cap_logged_;
};
#endif

int main(int argc, char** argv) {
    const char* ppm_path = 0;
    const char* dump_crop_path = 0;
    const char* log_path = CP_WAZE_LOG_PATH;
    bool force = false;
    bool dry_run = false;
    int hz = 3;
    int disp_idx = 0;

    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--ppm") == 0 && i + 1 < argc) {
            ppm_path = argv[++i];
        } else if (strcmp(argv[i], "--dump-crop") == 0 && i + 1 < argc) {
            dump_crop_path = argv[++i];
        } else if (strcmp(argv[i], "--log") == 0 && i + 1 < argc) {
            log_path = argv[++i];
        } else if (strcmp(argv[i], "--force") == 0) {
            force = true;
        } else if (strcmp(argv[i], "--dry-run") == 0) {
            dry_run = true;
        } else if (strcmp(argv[i], "--hz") == 0 && i + 1 < argc) {
            hz = atoi(argv[++i]);
            if (hz < 1) hz = 1;
            if (hz > 5) hz = 5;
        } else if (strcmp(argv[i], "--display") == 0 && i + 1 < argc) {
            disp_idx = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--selftest") == 0) {
            printf("cphud-waze ok\n");
            return 0;
        } else {
            fprintf(stderr, "Usage: %s [--ppm <file>] [--selftest] [--force] [--dry-run] [--hz 1..5] [--log <path>]\n",
                    argv[0]);
            return 1;
        }
    }

    if (ppm_path) {
        int w = 0, h = 0;
        std::vector<uint8_t> rgb;
        if (!load_ppm(ppm_path, w, h, rgb)) {
            fprintf(stderr, "Failed to load P6 PPM: %s\n", ppm_path);
            return 2;
        }
        cp::waze::FrameView fv(&rgb[0], w, h, w * 3, cp::waze::FMT_RGB);
        cp::waze::ParsedBanner b = cp::waze::parseFrame(fv);
        if (!b.valid) {
            printf("valid=0 (no Waze banner detected in %s %dx%d)\n", ppm_path, w, h);
            return 0;
        }
        if (dump_crop_path) {
            int x0 = (b.layout == 1) ? 876 : 110;
            int cw = (b.layout == 1) ? 564 : 560;
            if (!save_crop_ppm(dump_crop_path, fv, x0, 0, cw, 280)) {
                fprintf(stderr, "Failed to save crop PPM: %s\n", dump_crop_path);
                return 3;
            }
        }
        printf("valid=1 layout=%d dir=%d(%s) rbx=%d arrival=%d dist='%s' unit=%d(%s) dist_m=%d "
               "road='%s' dist_score=%.2f str_score=%.2f angle=%.1f lanes=%s\n",
               b.layout, b.direction, cp::kombi::directionName(b.direction),
               b.roundabout_exit, b.arrival ? 1 : 0,
               b.dist_text.c_str(), b.unit, cp::kombi::unitName(b.unit), b.distance_m,
               b.road.c_str(), b.dist_score, b.street_score, b.icon_angle, lane_signature(b).c_str());
        return 0;
    }

#ifdef _WIN32
    fprintf(stderr, "Live screen capture requires QNX (--ppm mode works on Windows).\n");
    return 1;
#else
    signal(SIGTERM, on_sigterm);
    signal(SIGINT,  on_sigterm);
    signal(SIGALRM, on_alarm);

    // Avoid duplicate daemon instances and record our PID
    if (!dry_run) {
        FILE* oldf = fopen(CP_WAZE_PID_PATH, "rb");
        if (oldf) {
            long old_pid = 0;
            if (fscanf(oldf, "%ld", &old_pid) == 1 && old_pid > 1 && old_pid != (long)getpid()) {
                if (kill((pid_t)old_pid, 0) == 0 || errno == EPERM) {
                    fclose(oldf);
                    return 0;
                }
            }
            fclose(oldf);
        }
        FILE* pf = fopen(CP_WAZE_PID_PATH, "w");
        if (pf) { fprintf(pf, "%ld\n", (long)getpid()); fclose(pf); }
    }

    log_msg(log_path, force ? "cphud-waze: started (FORCE mode)" : "cphud-waze: started (ctl-gated)");

    ScreenGrabber grabber;
    BannerRecorder recorder;
    cp::waze::WazeTracker tracker(2, 4000);
    int64_t period_ms = 1000 / hz;
    int64_t last_write_ms = 0;
    std::string last_sig;
    bool was_enabled = false;
    bool was_valid = false;
    int idle_misses = 0;

    while (!g_quit) {
        int enabled = force ? 1 : read_ctl_enabled(CP_WAZE_CTL_PATH);
        if (!enabled) {
            if (was_enabled) {
                log_msg(log_path, "cphud-waze: paused (ctl=0)");
                grabber.close();
                tracker.reset();
                recorder.reset();
                if (!dry_run && was_valid) {
                    cp::waze::ParsedBanner empty;
                    write_state_atomic(empty, monotonic_ms());
                }
                was_valid = false;
                last_sig.clear();
                was_enabled = false;
                idle_misses = 0;
            }
            usleep(1000 * 1000); // 1 Hz idle sleep: 0% capture CPU
            continue;
        }

        if (!was_enabled) {
            log_msg(log_path, "cphud-waze: active (ctl=1)");
            was_enabled = true;
            idle_misses = 0;
        }

        if (!grabber.open(disp_idx, log_path)) {
            usleep(2000 * 1000);
            continue;
        }

        int64_t t0 = monotonic_ms();
        cp::waze::FrameView fv;
        if (!grabber.grab(fv)) {
            log_msg(log_path, "screen: grab failed, reopening");
            grabber.close();
            usleep(1000 * 1000);
            continue;
        }

        cp::waze::ParsedBanner obs = cp::waze::parseFrame(fv);
        recorder.maybeRecord(fv, obs, t0, log_path);
        const cp::waze::ParsedBanner& cur = tracker.update(obs, t0);

        char sig[256];
        const std::string lanes = lane_signature(cur);
        if (cur.valid) {
            snprintf(sig, sizeof(sig), "1|%d|%d|%d|%d|%s|%s|%s",
                     cur.direction, cur.roundabout_exit, cur.arrival ? 1 : 0,
                     cur.unit, lanes.c_str(), cur.dist_text.c_str(), cur.road.c_str());
        } else {
            snprintf(sig, sizeof(sig), "0");
        }

        bool changed = (last_sig != sig);
        bool heartbeat = cur.valid && ((t0 - last_write_ms) >= 1500);
        if (changed) {
            last_sig = sig;
            char msg[300];
            if (cur.valid) {
                snprintf(msg, sizeof(msg), "banner[L%d]: %s rbx=%d %s %s road='%s' (d=%.2f s=%.2f ang=%.0f) lanes=%s",
                         cur.layout, cp::kombi::directionName(cur.direction), cur.roundabout_exit,
                         cur.dist_text.c_str(), cp::kombi::unitName(cur.unit),
                         cur.road.c_str(), cur.dist_score, cur.street_score, cur.icon_angle, lanes.c_str());
            } else {
                snprintf(msg, sizeof(msg), "banner: cleared");
            }
            log_msg(log_path, msg);
            if (dry_run) fprintf(stderr, "%s\n", msg);
        }

        if (!dry_run && (changed || heartbeat)) {
            write_state_atomic(cur, t0);
            last_write_ms = t0;
            was_valid = cur.valid;
        }

        if (obs.valid || cur.valid) {
            idle_misses = 0;
        } else if (idle_misses < 100) {
            ++idle_misses;
        }

        int64_t target_period = (idle_misses >= 15) ? 1000 : period_ms;
        int64_t elapsed = monotonic_ms() - t0;
        int64_t sleep_ms = target_period - elapsed;
        if (sleep_ms < 50) sleep_ms = 50;
        usleep((useconds_t)(sleep_ms * 1000));
    }

    if (!dry_run) {
        cp::waze::ParsedBanner empty;
        write_state_atomic(empty, monotonic_ms());
        unlink(CP_WAZE_PID_PATH);
    }
    grabber.close();
    log_msg(log_path, "cphud-waze: stopped");
    return 0;
#endif
}
