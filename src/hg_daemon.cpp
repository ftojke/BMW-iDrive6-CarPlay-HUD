// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI (NBT Evo ID6, G30 6WB + HUD):
// Standalone High-Guidance (GS 3) & countdown-bar sidecar daemon (cphud-hg).
//
// Responsibilities:
//   - Reads maneuver updates published by hook/cp_kombi.cpp in /dev/shmem/cphud_hg.state.
//   - Drives BMW.IC.Guidance (SOME/IP 0xB006 on 160.48.199.96:30502) as the single owner while running.
//   - While a CarPlay route is active, acquires temporary alias 160.48.199.120/32 on vlan73, completes
//     the DisplaySink (0xB009 on 160.48.199.96:30503 + SOME/IP-SD :30490) handshake, opens a dedicated
//     800x480 window on QNX Screen Display 1 (never touching Display 0 or factory window 1056), and
//     attaches PiP resource 0x02000000 to maneuver 0 with GS 3 threshold = 220 m.
//   - Above 220 m: KOMBI stays in GS 2 (compact native arrow, street, distance; 0 fps on Display 1).
//   - At or below 220 m: KOMBI enters GS 3 and displays our anti-aliased perspective arrow / roundabout
//     with exit number + smooth BMW-amber countdown progress bar (277x160 on HUD or 620x313 on 6WB).
//   - On route end, mm-ipod exit, or SIGTERM/SIGINT: detaches 0x02000000, sends 0xB006 cancel, hides &
//     destroys the Display 1 window, unsubscribes 0xB009 (TTL=0), and removes the .120 alias.
//   - Fail-safe: if Display 1 / DisplaySink / alias setup fails on any car or session, falls back
//     transparently to standard GS 2 arrows so navigation guidance never stops working.

#include "hg_ipc.h"
#include "cp_log.h"
#include "hg_kombi.hpp"
#include "hg_render.hpp"
#include "../hook/kombi/kombi_client.hpp"

#include <errno.h>
#include <math.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifndef _WIN32
#include <arpa/inet.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#ifdef __QNXNTO__
#include <process.h>
#include <spawn.h>
#endif
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <unistd.h>
extern char** environ;
#endif

static volatile sig_atomic_t g_quit = 0;

static void on_quit_signal(int sig) {
    (void)sig;
    g_quit = 1;
}

#ifndef _WIN32
static void on_alarm_watchdog(int sig) {
    (void)sig;
    static const char msg[] = "cphud-hg: libscreen watchdog timeout (10s), exiting\n";
    ssize_t nw = write(2, msg, sizeof(msg) - 1);
    (void)nw;
    unlink(CP_HG_READY_PATH);
    unlink(CP_HG_PID_PATH);
    _exit(29);
}
#endif

static int64_t mono_ms(void) {
#ifdef _WIN32
    return (int64_t)((double)clock() * 1000.0 / (double)CLOCKS_PER_SEC);
#else
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000 + (int64_t)(ts.tv_nsec / 1000000);
#endif
}

static void sleep_ms(int ms) {
    if (ms <= 0) return;
#ifdef _WIN32
    clock_t end = clock() + (clock_t)(ms * CLOCKS_PER_SEC / 1000);
    while (clock() < end) {}
#else
    usleep((useconds_t)ms * 1000u);
#endif
}

static void hg_log(const char* log_path, const char* msg) {
    static cp_log_sink_t sink = CP_LOG_INIT;
    cp_log_write(&sink, log_path, CP_HG_LOG_PATH, CP_HG_LOG_MAX, mono_ms(), 1, msg);
}

static bool save_ppm_from_bgra(const char* path, const uint8_t* bgra, int w, int h, int stride) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "P6\n%d %d\n255\n", w, h);
    std::vector<uint8_t> row((size_t)w * 3);
    for (int y = 0; y < h; ++y) {
        const uint8_t* src = bgra + (size_t)y * (size_t)stride;
        for (int x = 0; x < w; ++x) {
            row[(size_t)x * 3 + 0] = src[x * 4 + 2]; // R
            row[(size_t)x * 3 + 1] = src[x * 4 + 1]; // G
            row[(size_t)x * 3 + 2] = src[x * 4 + 0]; // B
        }
        if (fwrite(&row[0], 1, row.size(), f) != row.size()) {
            fclose(f);
            return false;
        }
    }
    fclose(f);
    return true;
}

static int run_selftest(void) {
    // 1. Metadata encoding checks (HUD plane 0 & Cluster plane 1)
    uint8_t meta[84];
    if (!cp::hg::encodeG30MetadataBgra(meta, 0x5678u, cp::hg::META_HUD_MAP)) return 1;
    if (meta[0] != 0x56 || meta[1] != 0x78 || meta[4] != 0 || meta[5] != 1 ||
        meta[7] != 1 || meta[18] != 0x0F || meta[19] != 0xA1) return 2;
    if (!cp::hg::encodeG30MetadataBgra(meta, 0x1234u, cp::hg::META_CLUSTER_MAP)) return 3;
    if (meta[0] != 0x12 || meta[1] != 0x34 || meta[4] != 1 || meta[5] != 0 ||
        meta[7] != 1 || meta[18] != 0x0F || meta[19] != 0xA2) return 4;

    // 2. Renderer check on full 800x480 backing buffer
    std::vector<uint8_t> backing((size_t)800 * 480 * 4, 0xAA);
    cp::hg::RenderParams rp;
    rp.direction = cp::kombi::DIR_RIGHT;
    rp.bar_ratio = 0.65f;
    if (!cp::hg::renderBackingFrameBgra(&backing[0], 800, 480, 800 * 4, 0x5679u,
                                        cp::hg::META_HUD_MAP, 277, 160, rp, false)) return 5;
    if (backing[0] != 0x56 || backing[1] != 0x79 || backing[19] != 0xA1) return 6;
    // Unused area outside 277x160 must be strictly zero
    if (backing[84] != 0 || backing[(size_t)200 * 800 * 4] != 0) return 7;

    // 3. Roundabout + digit renderer smoke check
    rp.direction = cp::kombi::DIR_ROUNDABOUT_CCW_STR;
    rp.roundabout_exit = 2;
    rp.bar_ratio = 0.30f;
    if (!cp::hg::renderBackingFrameBgra(&backing[0], 800, 480, 800 * 4, 0x567Au,
                                        cp::hg::META_HUD_MAP, 277, 160, rp, false)) return 8;

    // 4. 0xB006 PiP setup + graph patching + 0xB009 DisplaySink codec checks
    std::vector<nbt::kombinav::Frame> setup;
    cp::hg::buildPipSetupFrames(0xC8u, setup);
    if (setup.size() != 3 || setup[0].method != 0x0002 || setup[0].body.size() != 9 ||
        setup[1].method != 0x0003 || setup[1].body.size() != 28 ||
        setup[2].method != 0x0004 || setup[2].body.size() != 4) return 9;

    nbt::kombinav::Graph g(0xC8u, 255);
    std::vector<nbt::kombinav::Frame> gf;
    if (!g.start(cp::kombi::DIR_RIGHT, "Omladinskih brigada", "120", cp::kombi::U_M, gf)) return 10;
    cp::hg::patchGraphForHg(g, gf, true, 220.0, 3952.0 + 120.0, false);

    uint8_t sd[56];
    uint16_t sds = 1;
    bool sdr = true;
    const uint8_t pip_ip[4] = {160, 48, 199, 120};
    cp::hg::encodeDisplaySinkSdSubscribe(sd, sds, sdr, pip_ip, 49152, 30);
    if (sd[0] != 0xFF || sd[1] != 0xFF || sd[28] != 0xB0 || sd[29] != 0x09 || sd[35] != 30) return 11;

    uint8_t notif[29];
    memset(notif, 0, sizeof(notif));
    cp::hg::putBE32(notif, 0xB0098001u);
    cp::hg::putBE32(notif + 4, 21u);
    notif[12] = 1; notif[13] = 1; notif[14] = 2; notif[15] = 0;
    cp::hg::putBE16(notif + 24, 277);
    cp::hg::putBE16(notif + 26, 160);
    notif[28] = 0;
    cp::hg::SinkInfo si;
    if (!cp::hg::parseDisplaySinkNotification(notif, sizeof(notif), si) ||
        si.kind != cp::hg::SINK_HUD) return 12;

    printf("cphud-hg ok\n");
    return 0;
}

#ifndef _WIN32

// ---- Process / Network / File Helpers (QNX 6.5 & POSIX) --------------------------------------------

static bool pid_is_alive(long pid) {
    if (pid <= 1) return false;
    return (kill((pid_t)pid, 0) == 0 || errno == EPERM);
}

static bool file_exists(const char* path) {
    struct stat st;
    return path && stat(path, &st) == 0;
}

static long read_pid_file(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return -1;
    char buf[64];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = '\0';
    long p = -1;
    if (sscanf(buf, "%ld", &p) == 1 && p > 1) return p;
    return -1;
}

static bool write_pid_file(const char* path, long pid) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    fprintf(f, "%ld\n", pid);
    fclose(f);
    return true;
}

static bool write_ready_file(bool ready) {
    if (!ready) {
        unlink(CP_HG_READY_PATH);
        return true;
    }
    FILE* f = fopen(CP_HG_READY_PATH, "wb");
    if (!f) return false;
    fprintf(f, "1 %ld\n", (long)getpid());
    fclose(f);
    return true;
}

static bool hg_disabled_by_flag(void) {
    const char* e = getenv("NBT_CARPLAY_HG");
    if (e && e[0] == '0') return true;
    return file_exists(CP_HG_OFF_SHMEM_PATH) || file_exists(CP_HG_OFF_VAR_PATH);
}

static long configured_threshold_m(void) {
    const char* e = getenv("NBT_HG_THRESHOLD_M");
    if (!e || !e[0]) return cp::hg::kDefaultHgThresholdM;
    long v = strtol(e, 0, 10);
    if (v < 80) v = 80;
    if (v > 450) v = 450;
    return v;
}

// Runs a short external command (e.g. /sbin/ifconfig) without a shell and captures stdout/stderr.
static int run_cmd_capture(const char* prog, const char* const argv[], std::string& out, int timeout_ms) {
    out.clear();
    int pfd[2];
    if (pipe(pfd) != 0) return -1;
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[0], F_SETFL, O_NONBLOCK);

#ifdef __QNXNTO__
    int devnull = open("/dev/null", O_RDONLY);
    if (devnull < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    fcntl(devnull, F_SETFD, FD_CLOEXEC);
    int fd_map[3];
    fd_map[0] = devnull;
    fd_map[1] = pfd[1];
    fd_map[2] = pfd[1];
    struct inheritance inh;
    memset(&inh, 0, sizeof(inh));
    pid_t pid = spawn(prog, 3, fd_map, &inh, (char* const*)argv, environ);
    close(devnull);
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
#else
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return -1;
    }
    if (pid == 0) {
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) { dup2(devnull, 0); close(devnull); }
        dup2(pfd[1], 1);
        dup2(pfd[1], 2);
        close(pfd[0]);
        close(pfd[1]);
        execv(prog, (char* const*)argv);
        _exit(127);
    }
#endif
    close(pfd[1]);

    int64_t t0 = mono_ms();
    int status = 0;
    bool done = false;
    while (!done && (mono_ms() - t0) < timeout_ms) {
        char buf[1024];
        ssize_t r;
        while ((r = read(pfd[0], buf, sizeof(buf))) > 0) {
            if (out.size() < 32768) out.append(buf, (size_t)r);
        }
        pid_t wr = waitpid(pid, &status, WNOHANG);
        if (wr == pid) {
            done = true;
            break;
        }
        if (wr < 0 && errno != EINTR) break;
        struct pollfd pf;
        pf.fd = pfd[0]; pf.events = POLLIN; pf.revents = 0;
        poll(&pf, 1, 20);
    }
    if (!done) {
        kill(pid, SIGKILL);
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        close(pfd[0]);
        return -1;
    }
    {
        char buf[1024];
        ssize_t r;
        while ((r = read(pfd[0], buf, sizeof(buf))) > 0) {
            if (out.size() < 32768) out.append(buf, (size_t)r);
        }
    }
    close(pfd[0]);
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

static bool text_has_token_at(const std::string& txt, const std::string& needle) {
    size_t pos = txt.find(needle);
    while (pos != std::string::npos) {
        size_t end = pos + needle.size();
        bool left_ok = (pos == 0 || txt[pos - 1] == ' ' || txt[pos - 1] == '\t' || txt[pos - 1] == '\n');
        bool right_ok = (end == txt.size() || txt[end] == ' ' || txt[end] == '\t' || txt[end] == '\n');
        if (left_ok && right_ok) return true;
        pos = txt.find(needle, pos + 1);
    }
    return false;
}

static bool text_has_inet(const std::string& txt, const char* ip) {
    // QNX io-pkt ifconfig prints primary as "inet <ip>" and aliases as "inet alias <ip>"
    return text_has_token_at(txt, std::string("inet ") + ip) ||
           text_has_token_at(txt, std::string("inet alias ") + ip);
}

// Manages temporary 160.48.199.120/32 alias on vlan73 without ever touching 160.48.199.119.
class VlanAliasLease {
public:
    VlanAliasLease() : acquired_(false) {}
    ~VlanAliasLease() { release(0); }

    bool acquire(const char* log_path) {
        if (acquired_) return true;
        // Refuse if Android Auto kombi-player holds the cluster lease
        if (file_exists("/dev/shmem/aa-cluster.active")) {
            hg_log(log_path, "alias: /dev/shmem/aa-cluster.active present, yielding");
            return false;
        }
        // Refuse if APIX driver is disabled by system flags
        if (file_exists("/dev/shmem/APIX_DRIVER_OFF") || file_exists("/var/opt/sys/flags/APIX_DRIVER_OFF") ||
            file_exists("/mnt/share/flags/APIX_DRIVER_OFF")) {
            hg_log(log_path, "alias: APIX_DRIVER_OFF flag set, yielding");
            return false;
        }

        const char* q_args[] = {"/sbin/ifconfig", "vlan73", 0};
        std::string out;
        if (run_cmd_capture("/sbin/ifconfig", q_args, out, 1500) != 0 ||
            !text_has_inet(out, "160.48.199.119")) {
            hg_log(log_path, "alias: vlan73 missing factory 160.48.199.119, refusing");
            return false;
        }

        if (text_has_inet(out, "160.48.199.120")) {
            long prev_owner = read_pid_file(CP_HG_ALIAS_PATH);
            if (prev_owner > 1 && !pid_is_alive(prev_owner)) {
                hg_log(log_path, "alias: reclaiming stale 160.48.199.120 from exited cphud-hg");
                const char* rm_args[] = {"/sbin/ifconfig", "vlan73", "inet", "160.48.199.120", "-alias", 0};
                run_cmd_capture("/sbin/ifconfig", rm_args, out, 1500);
                unlink(CP_HG_ALIAS_PATH);
            } else {
                hg_log(log_path, "alias: 160.48.199.120 already in use by another process, refusing");
                return false;
            }
        }

        write_pid_file(CP_HG_ALIAS_PATH, (long)getpid());
        const char* add_args[] = {
            "/sbin/ifconfig", "vlan73", "inet", "160.48.199.120",
            "netmask", "255.255.255.255", "alias", 0
        };
        if (run_cmd_capture("/sbin/ifconfig", add_args, out, 1500) != 0) {
            unlink(CP_HG_ALIAS_PATH);
            hg_log(log_path, "alias: ifconfig add 160.48.199.120 failed");
            return false;
        }

        if (run_cmd_capture("/sbin/ifconfig", q_args, out, 1500) != 0 ||
            !text_has_inet(out, "160.48.199.119") || !text_has_inet(out, "160.48.199.120")) {
            const char* rm_args[] = {"/sbin/ifconfig", "vlan73", "inet", "160.48.199.120", "-alias", 0};
            run_cmd_capture("/sbin/ifconfig", rm_args, out, 1500);
            unlink(CP_HG_ALIAS_PATH);
            hg_log(log_path, "alias: post-add verification failed");
            return false;
        }

        acquired_ = true;
        hg_log(log_path, "alias: acquired 160.48.199.120/32 on vlan73");
        return true;
    }

    void release(const char* log_path) {
        if (!acquired_) return;
        const char* rm_args[] = {"/sbin/ifconfig", "vlan73", "inet", "160.48.199.120", "-alias", 0};
        std::string out;
        run_cmd_capture("/sbin/ifconfig", rm_args, out, 1500);
        unlink(CP_HG_ALIAS_PATH);
        acquired_ = false;
        if (log_path) hg_log(log_path, "alias: released 160.48.199.120 from vlan73");
    }

    bool isAcquired() const { return acquired_; }

private:
    bool acquired_;
};

// ---- QNX 6.5 Screen Display 1 Producer (runtime dlopen, zero link-time libscreen dependency) -------

enum {
    HG_SCREEN_WINDOW_MANAGER_CTX = 1,
    HG_SCREEN_PROP_BUFFER_SIZE   = 5,
    HG_SCREEN_PROP_DISPLAY       = 11,
    HG_SCREEN_PROP_FORMAT        = 14,
    HG_SCREEN_PROP_ALPHA         = 16,
    HG_SCREEN_PROP_PIPELINE      = 17,
    HG_SCREEN_PROP_ID_STRING     = 20,
    HG_SCREEN_PROP_POINTER       = 34,
    HG_SCREEN_PROP_POSITION      = 35,
    HG_SCREEN_PROP_RENDER_BUFS   = 37,
    HG_SCREEN_PROP_SIZE          = 40,
    HG_SCREEN_PROP_SOURCE_SIZE   = 42,
    HG_SCREEN_PROP_STRIDE        = 44,
    HG_SCREEN_PROP_TRANSPARENCY  = 46,
    HG_SCREEN_PROP_USAGE         = 48,
    HG_SCREEN_PROP_VISIBLE       = 51,
    HG_SCREEN_PROP_RENDER_COUNT  = 53,
    HG_SCREEN_PROP_ZORDER        = 54,
    HG_SCREEN_PROP_DISPLAY_COUNT = 59,
    HG_SCREEN_PROP_DISPLAYS      = 60,

    HG_SCREEN_FORMAT_RGBA8888    = 8,
    HG_SCREEN_USAGE_RW           = 6, // SCREEN_USAGE_READ | SCREEN_USAGE_WRITE
    HG_SCREEN_TRANSPARENCY_SRC   = 0,
    HG_SCREEN_ZORDER_TOP         = 1000
};

static const char* const kHgWindowId = "268444456"; // scene display index 1 (0x10000000 | 9000)

class SecondaryScreenOutput {
public:
    typedef int (*fn_create_ctx)(void**, int);
    typedef int (*fn_destroy_ctx)(void*);
    typedef int (*fn_get_ctx_iv)(void*, int, int*);
    typedef int (*fn_get_ctx_pv)(void*, int, void**);
    typedef int (*fn_get_disp_iv)(void*, int, int*);
    typedef int (*fn_create_win)(void**, void*);
    typedef int (*fn_destroy_win)(void*);
    typedef int (*fn_set_win_iv)(void*, int, const int*);
    typedef int (*fn_set_win_pv)(void*, int, void**);
    typedef int (*fn_set_win_cv)(void*, int, int, const char*);
    typedef int (*fn_get_win_iv)(void*, int, int*);
    typedef int (*fn_get_win_pv)(void*, int, void**);
    typedef int (*fn_create_win_bufs)(void*, int);
    typedef int (*fn_get_buf_iv)(void*, int, int*);
    typedef int (*fn_get_buf_pv)(void*, int, void**);
    typedef int (*fn_post_win)(void*, void*, int, const int*, int);
    typedef int (*fn_flush_ctx)(void*, int);

    SecondaryScreenOutput()
        : lib_(0), ctx_(0), win_(0), disp_(0), posts_(0),
          p_create_ctx_(0), p_destroy_ctx_(0), p_get_ctx_iv_(0), p_get_ctx_pv_(0),
          p_get_disp_iv_(0), p_create_win_(0), p_destroy_win_(0), p_set_win_iv_(0),
          p_set_win_pv_(0), p_set_win_cv_(0), p_get_win_iv_(0), p_get_win_pv_(0),
          p_create_win_bufs_(0), p_get_buf_iv_(0), p_get_buf_pv_(0),
          p_post_win_(0), p_flush_ctx_(0) {}

    ~SecondaryScreenOutput() { close(); }

    bool loadSymbols(const char* log_path) {
        if (lib_) return true;
        lib_ = dlopen("/lib/libscreen.so.1", RTLD_LAZY);
        if (!lib_) {
            hg_log(log_path, "screen: dlopen(/lib/libscreen.so.1) failed");
            return false;
        }
        p_create_ctx_      = (fn_create_ctx)dlsym(lib_, "screen_create_context");
        p_destroy_ctx_     = (fn_destroy_ctx)dlsym(lib_, "screen_destroy_context");
        p_get_ctx_iv_      = (fn_get_ctx_iv)dlsym(lib_, "screen_get_context_property_iv");
        p_get_ctx_pv_      = (fn_get_ctx_pv)dlsym(lib_, "screen_get_context_property_pv");
        p_get_disp_iv_     = (fn_get_disp_iv)dlsym(lib_, "screen_get_display_property_iv");
        p_create_win_      = (fn_create_win)dlsym(lib_, "screen_create_window");
        p_destroy_win_     = (fn_destroy_win)dlsym(lib_, "screen_destroy_window");
        p_set_win_iv_      = (fn_set_win_iv)dlsym(lib_, "screen_set_window_property_iv");
        p_set_win_pv_      = (fn_set_win_pv)dlsym(lib_, "screen_set_window_property_pv");
        p_set_win_cv_      = (fn_set_win_cv)dlsym(lib_, "screen_set_window_property_cv");
        p_get_win_iv_      = (fn_get_win_iv)dlsym(lib_, "screen_get_window_property_iv");
        p_get_win_pv_      = (fn_get_win_pv)dlsym(lib_, "screen_get_window_property_pv");
        p_create_win_bufs_ = (fn_create_win_bufs)dlsym(lib_, "screen_create_window_buffers");
        p_get_buf_iv_      = (fn_get_buf_iv)dlsym(lib_, "screen_get_buffer_property_iv");
        p_get_buf_pv_      = (fn_get_buf_pv)dlsym(lib_, "screen_get_buffer_property_pv");
        p_post_win_        = (fn_post_win)dlsym(lib_, "screen_post_window");
        p_flush_ctx_       = (fn_flush_ctx)dlsym(lib_, "screen_flush_context");

        if (!p_create_ctx_ || !p_destroy_ctx_ || !p_get_ctx_iv_ || !p_get_ctx_pv_ ||
            !p_get_disp_iv_ || !p_create_win_ || !p_destroy_win_ || !p_set_win_iv_ ||
            !p_set_win_pv_ || !p_set_win_cv_ || !p_get_win_iv_ || !p_get_win_pv_ ||
            !p_create_win_bufs_ || !p_get_buf_iv_ || !p_get_buf_pv_ ||
            !p_post_win_ || !p_flush_ctx_) {
            hg_log(log_path, "screen: missing required libscreen symbols");
            lib_ = 0;
            return false;
        }
        return true;
    }

    // Read-only probe of Display 1 (800x480) without creating any window.
    bool probeSecondaryDisplay(const char* log_path) {
        if (!loadSymbols(log_path)) return false;
        alarm(10);
        void* tmp_ctx = 0;
        if (p_create_ctx_(&tmp_ctx, 0) != 0 || !tmp_ctx) {
            alarm(0);
            hg_log(log_path, "screen: probe create_context(0) failed");
            return false;
        }
        int ndisp = 0;
        void* disps[4] = {0, 0, 0, 0};
        int sz[2] = {0, 0};
        bool ok = (p_get_ctx_iv_(tmp_ctx, HG_SCREEN_PROP_DISPLAY_COUNT, &ndisp) == 0 &&
                   ndisp == 2 &&
                   p_get_ctx_pv_(tmp_ctx, HG_SCREEN_PROP_DISPLAYS, disps) == 0 &&
                   disps[0] != 0 && disps[1] != 0 && disps[0] != disps[1] &&
                   p_get_disp_iv_(disps[1], HG_SCREEN_PROP_SIZE, sz) == 0 &&
                   sz[0] == (int)cp::hg::kBackingWidth && sz[1] == (int)cp::hg::kBackingHeight);
        p_destroy_ctx_(tmp_ctx);
        alarm(0);
        if (!ok) {
            char b[128];
            snprintf(b, sizeof(b), "screen: probe rejected (ndisp=%d disp1=%dx%d)", ndisp, sz[0], sz[1]);
            hg_log(log_path, b);
        }
        return ok;
    }

    bool open(const char* log_path) {
        if (win_) return true;
        if (!loadSymbols(log_path)) return false;
        alarm(10);
        if (p_create_ctx_(&ctx_, HG_SCREEN_WINDOW_MANAGER_CTX) != 0 || !ctx_) {
            alarm(0);
            hg_log(log_path, "screen: create_context(1) failed");
            return false;
        }
        int ndisp = 0;
        void* disps[4] = {0, 0, 0, 0};
        int sz[2] = {0, 0};
        if (p_get_ctx_iv_(ctx_, HG_SCREEN_PROP_DISPLAY_COUNT, &ndisp) != 0 || ndisp != 2 ||
            p_get_ctx_pv_(ctx_, HG_SCREEN_PROP_DISPLAYS, disps) != 0 ||
            !disps[0] || !disps[1] || disps[0] == disps[1] ||
            p_get_disp_iv_(disps[1], HG_SCREEN_PROP_SIZE, sz) != 0 ||
            sz[0] != (int)cp::hg::kBackingWidth || sz[1] != (int)cp::hg::kBackingHeight) {
            close();
            alarm(0);
            hg_log(log_path, "screen: Display 1 geometry check failed");
            return false;
        }
        disp_ = disps[1];
        if (p_create_win_(&win_, ctx_) != 0 || !win_) {
            close();
            alarm(0);
            hg_log(log_path, "screen: create_window failed");
            return false;
        }

        int dims[2] = { (int)cp::hg::kBackingWidth, (int)cp::hg::kBackingHeight };
        int origin[2] = { 0, 0 };
        int fmt = HG_SCREEN_FORMAT_RGBA8888;
        int usage = HG_SCREEN_USAGE_RW;
        int hidden = 0;
        int transp = HG_SCREEN_TRANSPARENCY_SRC;
        int alpha = 255;

        bool ok = (p_set_win_pv_(win_, HG_SCREEN_PROP_DISPLAY, &disp_) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_VISIBLE, &hidden) == 0 &&
                   p_set_win_cv_(win_, HG_SCREEN_PROP_ID_STRING, (int)strlen(kHgWindowId), kHgWindowId) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_FORMAT, &fmt) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_USAGE, &usage) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_BUFFER_SIZE, dims) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_SIZE, dims) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_SOURCE_SIZE, dims) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_POSITION, origin) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_TRANSPARENCY, &transp) == 0 &&
                   p_set_win_iv_(win_, HG_SCREEN_PROP_ALPHA, &alpha) == 0 &&
                   p_create_win_bufs_(win_, 2) == 0);
        alarm(0);
        if (!ok) {
            close();
            hg_log(log_path, "screen: window property/buffer setup failed");
            return false;
        }
        posts_ = 0;
        hg_log(log_path, "screen: Display 1 window 800x480 created");
        return true;
    }

    bool verifyContract(bool require_visible) {
        if (!win_ || !disp_) return false;
        void* actual_disp = 0;
        int bsz[2] = {0, 0}, sz[2] = {0, 0}, ssz[2] = {0, 0}, pos[2] = {0, 0};
        int fmt = 0, alpha = 0, transp = -1, vis = 0;
        bool ok = (p_get_win_pv_(win_, HG_SCREEN_PROP_DISPLAY, &actual_disp) == 0 && actual_disp == disp_ &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_BUFFER_SIZE, bsz) == 0 &&
                   bsz[0] == (int)cp::hg::kBackingWidth && bsz[1] == (int)cp::hg::kBackingHeight &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_SIZE, sz) == 0 &&
                   sz[0] == (int)cp::hg::kBackingWidth && sz[1] == (int)cp::hg::kBackingHeight &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_SOURCE_SIZE, ssz) == 0 &&
                   ssz[0] == (int)cp::hg::kBackingWidth && ssz[1] == (int)cp::hg::kBackingHeight &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_POSITION, pos) == 0 && pos[0] == 0 && pos[1] == 0 &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_FORMAT, &fmt) == 0 && fmt == HG_SCREEN_FORMAT_RGBA8888 &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_ALPHA, &alpha) == 0 && alpha == 255 &&
                   p_get_win_iv_(win_, HG_SCREEN_PROP_TRANSPARENCY, &transp) == 0 &&
                   transp == HG_SCREEN_TRANSPARENCY_SRC);
        if (ok && require_visible) {
            ok = (p_get_win_iv_(win_, HG_SCREEN_PROP_VISIBLE, &vis) == 0 && vis == 1);
        }
        return ok;
    }

    bool present(uint16_t picture_seq, unsigned meta_profile, int inset_w, int inset_h,
                 const cp::hg::RenderParams& rp, bool blank_only, const char* log_path) {
        if (!win_) return false;
        alarm(10);
        if (!verifyContract(posts_ != 0)) {
            alarm(0);
            hg_log(log_path, "screen: window contract check failed before post");
            return false;
        }
        int nbuf = 0, stride = 0, fmt = 0, dims[2] = {0, 0};
        void* bufs[2] = {0, 0};
        void* mem = 0;
        if (p_get_win_iv_(win_, HG_SCREEN_PROP_RENDER_COUNT, &nbuf) != 0 || nbuf < 1 || nbuf > 2 ||
            p_get_win_pv_(win_, HG_SCREEN_PROP_RENDER_BUFS, bufs) != 0 || !bufs[0] ||
            p_get_buf_iv_(bufs[0], HG_SCREEN_PROP_STRIDE, &stride) != 0 ||
            stride < (int)cp::hg::kBackingWidth * 4 || stride > 16384 ||
            p_get_buf_iv_(bufs[0], HG_SCREEN_PROP_BUFFER_SIZE, dims) != 0 ||
            dims[0] != (int)cp::hg::kBackingWidth || dims[1] != (int)cp::hg::kBackingHeight ||
            p_get_buf_iv_(bufs[0], HG_SCREEN_PROP_FORMAT, &fmt) != 0 || fmt != HG_SCREEN_FORMAT_RGBA8888 ||
            p_get_buf_pv_(bufs[0], HG_SCREEN_PROP_POINTER, &mem) != 0 || !mem) {
            alarm(0);
            hg_log(log_path, "screen: render buffer query failed");
            return false;
        }

        if (!cp::hg::renderBackingFrameBgra((uint8_t*)mem, (int)cp::hg::kBackingWidth,
                                            (int)cp::hg::kBackingHeight, stride,
                                            picture_seq, meta_profile, inset_w, inset_h, rp, blank_only)) {
            alarm(0);
            return false;
        }

        int damage[4] = { 0, 0, (int)cp::hg::kBackingWidth, (int)cp::hg::kBackingHeight };
        if (p_post_win_(win_, bufs[0], 1, damage, 0) != 0) {
            alarm(0);
            hg_log(log_path, "screen: screen_post_window failed");
            return false;
        }
        ++posts_;
        if (posts_ == 1) {
            usleep(200000);
            int transp = HG_SCREEN_TRANSPARENCY_SRC;
            int alpha = 255;
            int zord = HG_SCREEN_ZORDER_TOP;
            int vis = 1;
            if (p_set_win_iv_(win_, HG_SCREEN_PROP_TRANSPARENCY, &transp) != 0 ||
                p_set_win_iv_(win_, HG_SCREEN_PROP_ALPHA, &alpha) != 0 ||
                p_set_win_iv_(win_, HG_SCREEN_PROP_ZORDER, &zord) != 0 ||
                p_set_win_iv_(win_, HG_SCREEN_PROP_VISIBLE, &vis) != 0 ||
                p_flush_ctx_(ctx_, 1) != 0) {
                alarm(0);
                hg_log(log_path, "screen: first-post visibility/zorder commit failed");
                return false;
            }
            hg_log(log_path, "screen: first post committed (ZOrder=1000 Visible=1)");
        }
        bool ok = verifyContract(true);
        alarm(0);
        return ok;
    }

    void close() {
        alarm(10);
        if (win_ && p_destroy_win_) {
            int hide = 0;
            if (p_set_win_iv_) p_set_win_iv_(win_, HG_SCREEN_PROP_VISIBLE, &hide);
            if (ctx_ && p_flush_ctx_) p_flush_ctx_(ctx_, 0);
            p_destroy_win_(win_);
            win_ = 0;
        }
        if (ctx_ && p_destroy_ctx_) {
            p_destroy_ctx_(ctx_);
            ctx_ = 0;
        }
        disp_ = 0;
        posts_ = 0;
        alarm(0);
    }

    bool isOpen() const { return win_ != 0; }

private:
    void *lib_, *ctx_, *win_, *disp_;
    unsigned posts_;
    fn_create_ctx p_create_ctx_;
    fn_destroy_ctx p_destroy_ctx_;
    fn_get_ctx_iv p_get_ctx_iv_;
    fn_get_ctx_pv p_get_ctx_pv_;
    fn_get_disp_iv p_get_disp_iv_;
    fn_create_win p_create_win_;
    fn_destroy_win p_destroy_win_;
    fn_set_win_iv p_set_win_iv_;
    fn_set_win_pv p_set_win_pv_;
    fn_set_win_cv p_set_win_cv_;
    fn_get_win_iv p_get_win_iv_;
    fn_get_win_pv p_get_win_pv_;
    fn_create_win_bufs p_create_win_bufs_;
    fn_get_buf_iv p_get_buf_iv_;
    fn_get_buf_pv p_get_buf_pv_;
    fn_post_win p_post_win_;
    fn_flush_ctx p_flush_ctx_;
};

// ---- DisplaySink (SOME/IP 0xB009 :30503 + SOME/IP-SD :30490) Client --------------------------------

static void fill_sockaddr(struct sockaddr_in& a, const char* ip, uint16_t port) {
    memset(&a, 0, sizeof(a));
#ifdef __QNXNTO__
    a.sin_len = sizeof(a);
#endif
    a.sin_family = AF_INET;
    a.sin_port = htons(port);
    inet_pton(AF_INET, ip, &a.sin_addr);
}

class DisplaySinkClient {
public:
    DisplaySinkClient()
        : tcp_fd_(-1), udp_fd_(-1), local_port_(0), sd_session_(1), sd_reboot_(true),
          last_renew_ms_(0) {}

    ~DisplaySinkClient() { close(0); }

    bool open(const char* cluster_ip, const char* producer_ip, const char* log_path) {
        if (tcp_fd_ >= 0) return true;
        cluster_ip_ = cluster_ip;
        if (!parseIpOctets(producer_ip, producer_octets_)) return false;

        tcp_fd_ = socket(AF_INET, SOCK_STREAM, 0);
        if (tcp_fd_ < 0) return false;

        struct sockaddr_in loc;
        fill_sockaddr(loc, producer_ip, 0);
        if (bind(tcp_fd_, (struct sockaddr*)&loc, sizeof(loc)) != 0) {
            hg_log(log_path, "sink: bind(producer_ip) TCP failed");
            close(0);
            return false;
        }

        int fl = fcntl(tcp_fd_, F_GETFL, 0);
        fcntl(tcp_fd_, F_SETFL, fl | O_NONBLOCK);

        struct sockaddr_in rem;
        fill_sockaddr(rem, cluster_ip, 30503);
        int rc = connect(tcp_fd_, (struct sockaddr*)&rem, sizeof(rem));
        if (rc < 0 && errno != EINPROGRESS) {
            hg_log(log_path, "sink: connect(:30503) failed immediately");
            close(0);
            return false;
        }
        if (rc < 0) {
            struct pollfd pf;
            pf.fd = tcp_fd_; pf.events = POLLOUT; pf.revents = 0;
            int pr = poll(&pf, 1, 2000);
            int err = 0;
            socklen_t el = sizeof(err);
            if (pr <= 0 || getsockopt(tcp_fd_, SOL_SOCKET, SO_ERROR, &err, &el) < 0 || err != 0) {
                hg_log(log_path, "sink: connect(:30503) timed out or refused");
                close(0);
                return false;
            }
        }
        int one = 1;
        setsockopt(tcp_fd_, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));

        struct sockaddr_in bound;
        memset(&bound, 0, sizeof(bound));
        socklen_t blen = sizeof(bound);
        if (getsockname(tcp_fd_, (struct sockaddr*)&bound, &blen) != 0) {
            close(0);
            return false;
        }
        local_port_ = ntohs(bound.sin_port);

        udp_fd_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (udp_fd_ < 0) {
            close(0);
            return false;
        }
        struct sockaddr_in uloc;
        fill_sockaddr(uloc, producer_ip, 0);
        if (bind(udp_fd_, (struct sockaddr*)&uloc, sizeof(uloc)) != 0) {
            hg_log(log_path, "sink: bind(producer_ip) UDP failed");
            close(0);
            return false;
        }

        sendSubscribe(30);
        last_renew_ms_ = mono_ms();

        // Wait up to 2000 ms for initial 0xB009 / 0x8001 notification and send 0x0001 completion
        if (!readSinkMessage(true, 2000, log_path)) {
            hg_log(log_path, "sink: initial 0xB009/0x8001 handshake failed");
            close(0);
            return false;
        }
        return true;
    }

    // Services 10-second SOME/IP-SD renewal and incoming cookies / live HUD<->cluster sink switches.
    bool pump(bool& sink_changed, const char* log_path) {
        sink_changed = false;
        if (tcp_fd_ < 0) return false;
        int64_t now = mono_ms();
        if (udp_fd_ >= 0 && (now - last_renew_ms_) >= 10000) {
            sendSubscribe(30);
            last_renew_ms_ = now;
        }
        for (;;) {
            struct pollfd pf;
            pf.fd = tcp_fd_; pf.events = POLLIN; pf.revents = 0;
            int pr = poll(&pf, 1, 0);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (pr == 0) return true;
            if (pf.revents & (POLLERR | POLLHUP | POLLNVAL)) {
                hg_log(log_path, "sink: TCP socket hangup");
                return false;
            }
            cp::hg::SinkKind prev = sink_.kind;
            if (!readSinkMessage(false, 1000, log_path)) return false;
            if (sink_.kind != prev) sink_changed = true;
        }
    }

    void close(const char* log_path) {
        if (udp_fd_ >= 0 && local_port_ != 0) {
            sendSubscribe(0); // TTL=0 StopSubscribeEventgroup
        }
        if (udp_fd_ >= 0) { ::close(udp_fd_); udp_fd_ = -1; }
        if (tcp_fd_ >= 0) { ::close(tcp_fd_); tcp_fd_ = -1; }
        local_port_ = 0;
        sink_ = cp::hg::SinkInfo();
        if (log_path) hg_log(log_path, "sink: closed DisplaySink session");
    }

    bool isOpen() const { return tcp_fd_ >= 0 && sink_.kind != cp::hg::SINK_UNKNOWN; }
    const cp::hg::SinkInfo& sink() const { return sink_; }

private:
    static bool parseIpOctets(const char* ip, uint8_t out[4]) {
        struct in_addr ia;
        if (inet_pton(AF_INET, ip, &ia) != 1) return false;
        uint32_t net = ntohl(ia.s_addr);
        out[0] = (uint8_t)(net >> 24);
        out[1] = (uint8_t)(net >> 16);
        out[2] = (uint8_t)(net >> 8);
        out[3] = (uint8_t)net;
        return true;
    }

    void sendSubscribe(uint8_t ttl) {
        if (udp_fd_ < 0 || local_port_ == 0) return;
        uint8_t pkt[56];
        cp::hg::encodeDisplaySinkSdSubscribe(pkt, sd_session_, sd_reboot_,
                                             producer_octets_, local_port_, ttl);
        struct sockaddr_in dst;
        fill_sockaddr(dst, cluster_ip_.c_str(), 30490);
        sendto(udp_fd_, pkt, sizeof(pkt), 0, (struct sockaddr*)&dst, sizeof(dst));
    }

    bool recvTimed(uint8_t* dst, size_t n, int timeout_ms) {
        int64_t deadline = mono_ms() + timeout_ms;
        size_t done = 0;
        while (done < n && !g_quit) {
            int rem = (int)(deadline - mono_ms());
            if (rem <= 0) return false;
            struct pollfd pf;
            pf.fd = tcp_fd_; pf.events = POLLIN; pf.revents = 0;
            int pr = poll(&pf, 1, rem < 100 ? rem : 100);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (pr == 0) continue;
            ssize_t r = recv(tcp_fd_, dst + done, n - done, 0);
            if (r < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (r <= 0) return false;
            done += (size_t)r;
        }
        return done == n;
    }

    bool sendTimed(const uint8_t* src, size_t n, int timeout_ms) {
        int64_t deadline = mono_ms() + timeout_ms;
        size_t done = 0;
        while (done < n && !g_quit) {
            int rem = (int)(deadline - mono_ms());
            if (rem <= 0) return false;
            struct pollfd pf;
            pf.fd = tcp_fd_; pf.events = POLLOUT; pf.revents = 0;
            int pr = poll(&pf, 1, rem < 100 ? rem : 100);
            if (pr < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (pr == 0) continue;
#ifdef MSG_NOSIGNAL
            int flags = MSG_NOSIGNAL;
#else
            int flags = 0;
#endif
            ssize_t w = send(tcp_fd_, src + done, n - done, flags);
            if (w < 0 && (errno == EINTR || errno == EAGAIN)) continue;
            if (w <= 0) return false;
            done += (size_t)w;
        }
        return done == n;
    }

    bool readSinkMessage(bool skip_cookies, int timeout_ms, const char* log_path) {
        uint8_t pkt[64];
        for (int cookies = 0; cookies < 16; ++cookies) {
            if (!recvTimed(pkt, 16, timeout_ms)) return false;
            uint32_t len = cp::hg::getBE32(pkt + 4);
            if (len < 8 || len > sizeof(pkt) - 8) return false;
            if (len > 8 && !recvTimed(pkt + 16, len - 8, timeout_ms)) return false;

            bool is_cookie = (len == 8 && pkt[0] == 0xFF && pkt[1] == 0xFF &&
                              pkt[2] == 0x80 && pkt[3] == 0x00);
            if (is_cookie) {
                if (skip_cookies) continue;
                return true;
            }

            cp::hg::SinkInfo info;
            if (!cp::hg::parseDisplaySinkNotification(pkt, 8 + len, info)) {
                hg_log(log_path, "sink: unexpected DisplaySink message");
                return false;
            }
            sink_ = info;

            uint8_t comp[18];
            cp::hg::encodeDisplaySinkCompletion(comp, sink_.selection);
            if (!sendTimed(comp, sizeof(comp), 1000)) {
                hg_log(log_path, "sink: failed sending SinkSwitchCompleted");
                return false;
            }

            char b[128];
            snprintf(b, sizeof(b), "sink: active destination=%s (%ux%u sel=%u)",
                     sink_.kind == cp::hg::SINK_HUD ? "HUD" : "CLUSTER",
                     (unsigned)sink_.width, (unsigned)sink_.height, (unsigned)sink_.selection);
            hg_log(log_path, b);
            return true;
        }
        return false;
    }

    int tcp_fd_;
    int udp_fd_;
    uint16_t local_port_;
    uint16_t sd_session_;
    bool sd_reboot_;
    int64_t last_renew_ms_;
    std::string cluster_ip_;
    uint8_t producer_octets_[4];
    cp::hg::SinkInfo sink_;
};

// ---- Combined High-Guidance Runtime Controller -----------------------------------------------------

class HgRuntime {
public:
    HgRuntime(const char* cluster_ip, const char* log_path, long threshold_m)
        : graph_(0xC8u, 255), client_(cluster_ip, 30502),
          cluster_ip_(cluster_ip), log_path_(log_path), threshold_m_(threshold_m),
          route_shown_(false), inplace_ok_(true), pip_ready_(false), pip_failed_route_(false),
          pip_attached_on_graph_(false), in_gs3_mode_(false), in_gs3_display_(false),
          gs3_exit_ms_(0),
          last_dir_(-1), last_unit_(-1), last_pos_m_(-1.0),
          pic_seq_(0), last_posted_bar_(-1.0f),
          last_post_ms_(0), last_b006_dist_ms_(0) {}

    ~HgRuntime() { clearRoute(); }

    void stepManeuver(const cp_hg_state_t& st) {
        int64_t now = mono_ms();

        // 1. Bring up PiP session (alias + DisplaySink + Display 1 + 0xB006 resource 0x02000000) once per route
        if (!pip_ready_ && !pip_failed_route_) {
            if (!openPipPipeline()) {
                pip_failed_route_ = true;
                hg_log(log_path_, "hg: PiP unavailable for this route -> using stock GS 2 arrows");
            }
        }

        // 2. Service DisplaySink keepalives & live HUD <-> cluster switch
        bool sink_switched = false;
        if (pip_ready_) {
            if (!sink_.pump(sink_switched, log_path_)) {
                hg_log(log_path_, "hg: DisplaySink dropped -> falling back to GS 2 for remainder of route");
                closePipOnly();
                pip_failed_route_ = true;
            }
        }

        std::string rawRoad = cp::kombi::formatRoundaboutRoad(
            (st.road[0] != '\0') ? std::string(st.road) : std::string(),
            st.roundabout_exit);
        std::string road = !rawRoad.empty() ? nbt::kombinav::utf8Prefix(rawRoad, 40) : std::string(" ");
        std::string dist = (st.dist_text[0] != '\0')
                               ? nbt::kombinav::utf8Prefix(std::string(st.dist_text), 8)
                               : std::string();
        int unit = st.unit;
        if (dist.empty()) {
            if (route_shown_ && !last_dist_.empty() && last_dist_ != "-") {
                dist = last_dist_;
                unit = last_unit_;
            } else {
                dist = "-";
                if (unit != cp::kombi::U_KM && unit != cp::kombi::U_MI &&
                    unit != cp::kombi::U_M  && unit != cp::kombi::U_YD && unit != cp::kombi::U_FT) {
                    unit = cp::kombi::U_M;
                }
            }
        }
        bool same_maneuver = route_shown_ && (st.direction == last_dir_) && (road == last_road_);

        // 3. Deterministic GS 3 gate with +40 m exit hysteresis and initial "0 m" placeholder guard:
        //   - Enter GS 3 only when distance is in [10..threshold_m_] (or arrival in [0..threshold_m_]),
        //     so a brand-new Waze maneuver starting at "0 m" before jumping to "2.5 km" stays in GS 2.
        //   - Once in GS 3 on the same maneuver, stay in GS 3 across [0..threshold_m_ + 40] so GPS/OCR
        //     jitter around 220 m never oscillates between GS 2 and GS 3.
        bool want_gs3 = false;
        if (pip_ready_ && st.has_distance != 0 && st.distance_m >= 0) {
            if (in_gs3_mode_ && same_maneuver) {
                want_gs3 = (st.distance_m <= threshold_m_ + 40);
            } else {
                want_gs3 = (st.distance_m <= threshold_m_) &&
                           (st.distance_m >= 10 || st.arrival != 0);
            }
        }

        cp::kombi::Lanes overlay;
        if (want_gs3 && !st.arrival && st.lane_count > 0 && st.lane_count <= 8) {
            for (int i=0; i<st.lane_count; ++i)
                overlay.push_back(cp::kombi::Lane(st.lane_kind[i], st.lane_arrow[i], st.lane_extra[i]));
            if (!cp::hg::canDrawLanes(overlay)) overlay.clear();
        }
        // When entering/updating GS 3, render & post the arrow to Display 1 BEFORE telling 0xB006
        // to attach 0x02000000 so Display 1 is never blank when KOMBI switches into GS 3.
        if (want_gs3) {
            gs3_exit_ms_ = 0;
            const float target_bar = cp::hg::turnBarFill(st.distance_m, threshold_m_);
            const float shown = bar_.update(target_bar, now, in_gs3_mode_ && same_maneuver);

            bool bar_changed = fabsf(shown - last_posted_bar_) >= 0.004f ||
                               (shown != last_posted_bar_ && !bar_.moving(now));
            bool cadence_due = (now - last_post_ms_) >= 250;
            if (!in_gs3_display_ || !in_gs3_mode_ || !same_maneuver || sink_switched || bar_changed || cadence_due || overlay != posted_lanes_) {
                cp::hg::RenderParams rp;
                rp.direction       = st.direction;
                rp.roundabout_exit = st.roundabout_exit;
                rp.has_exit_angle  = (st.has_exit_angle != 0);
                rp.exit_angle      = st.exit_angle;
                rp.arrival         = (st.arrival != 0);
                rp.bar_ratio       = shown;
                rp.lanes           = overlay;

                unsigned meta = (sink_.sink().kind == cp::hg::SINK_HUD)
                                    ? cp::hg::META_HUD_MAP
                                    : cp::hg::META_CLUSTER_MAP;
                uint16_t seq = (uint16_t)((0x5678u + (++pic_seq_)) & 0xFFFFu);
                if (!screen_.present(seq, meta, (int)sink_.sink().width, (int)sink_.sink().height,
                                     rp, false, log_path_)) {
                    hg_log(log_path_, "hg: Display 1 present failed -> falling back to GS 2");
                    closePipOnly();
                    pip_failed_route_ = true;
                    want_gs3 = false;
                } else {
                    in_gs3_display_ = true;
                    last_posted_bar_ = shown;
                    last_post_ms_ = now;
                }
            }
        } else if (in_gs3_mode_) {
            // Mark exit timestamp; DO NOT blank Display 1 yet — send 0xB006 (0x07=0xFFFFFFFF) FIRST,
            // and keep the arrow visible on Display 1 during KOMBI's ~400 ms GS 3 -> GS 2 transition!
            gs3_exit_ms_ = now;
        }
        in_gs3_mode_ = want_gs3;

        // Suppress the native row only after the PiP was successfully posted.
        if (!want_gs3) overlay.clear();
        if (overlay != posted_lanes_) {
            char msg[96];
            unsigned combined = 0;
            for (size_t i=0; i<overlay.size(); ++i) if (overlay[i].extra) ++combined;
            snprintf(msg, sizeof(msg), "hg: PiP lanes %u -> %u, combined=%u",
                     (unsigned)posted_lanes_.size(), (unsigned)overlay.size(), combined);
            hg_log(log_path_, msg);
            posted_lanes_ = overlay;
        }

        // 4. Push 0xB006 Guidance graph / surgical PiP toggle / distance + route position update.
        // Only attach 0x02000000 while want_gs3 is true (with KOMBI thr[2] = threshold_m_ + 60 so KOMBI
        // never hovers on its internal threshold edge); in GS 2, 0x07 carries 0xFFFFFFFF so KOMBI stays
        // 100% locked onto its native GS 2 arrow.
        double pos_m = cp::hg::computeRoutePositionM(st.has_distance != 0, st.distance_m, threshold_m_);
        bool attach_pip = want_gs3;
        double kombi_thr_m = (double)(threshold_m_ + 60);
        nbt::kombinav::KombiLanes lanes;
        for (int i = 0; overlay.empty() && i < st.lane_count && i < 8; ++i) {
            lanes.push_back(nbt::kombinav::KombiLane(st.lane_kind[i], st.lane_arrow[i]));
        }
        const nbt::kombinav::KombiLanes* lp = lanes.empty() ? 0 : &lanes;
        bool lanes_same = (lanes == last_lanes_);
        std::string detail;

        if (same_maneuver && lanes_same && attach_pip != pip_attached_on_graph_) {
            std::vector<nbt::kombinav::Frame> tframes;
            if (cp::hg::buildPipToggleUpdateFrames(graph_, attach_pip, kombi_thr_m, dist, unit, pos_m, tframes) &&
                client_.send(tframes, &detail) == nbt::kombinav::KombiClient::kOk) {
                pip_attached_on_graph_ = attach_pip;
                lane_refresh_.graphSent(!lanes.empty());
                last_dist_ = dist;
                last_unit_ = unit;
                last_pos_m_ = pos_m;
                last_b006_dist_ms_ = now;
                blankAfterGs2Settled(now);
                return;
            }
        }

        if (same_maneuver && lanes_same && attach_pip == pip_attached_on_graph_) {
            blankAfterGs2Settled(now);
            bool text_same = (dist == last_dist_ && unit == last_unit_);
            bool pos_same  = fabs(pos_m - last_pos_m_) < 0.5;
            bool lane_keepalive_due = lane_refresh_.due(!lanes.empty(), now - last_b006_dist_ms_);
            if (text_same && pos_same && !lane_keepalive_due) return;
            // Throttle pure sub-text position updates to 250 ms
            if (text_same && !lane_keepalive_due && (now - last_b006_dist_ms_) < 220) return;

            std::vector<nbt::kombinav::Frame> frames;
            if (text_same && pos_same && lane_keepalive_due) {
                // Refresh only the lane evaluator, without replaying distance and state.
                if (!graph_.position(pos_m, frames)) return;
            } else if (!cp::hg::buildDistanceUpdateFrames(graph_, dist, unit, pos_m, frames)) return;
            if (client_.send(frames, &detail) == nbt::kombinav::KombiClient::kOk) {
                lane_refresh_.positionSent();
                last_dist_ = dist;
                last_unit_ = unit;
                last_pos_m_ = pos_m;
                last_b006_dist_ms_ = now;
            }
            return;
        }

        const int glyph = cp::kombi::nativeManeuverGlyph(st.direction);
        if (route_shown_ && inplace_ok_) {
            std::vector<nbt::kombinav::Frame> frames;
            if (graph_.maneuver(glyph, road, dist, unit, frames, lp)) {
                cp::hg::patchGraphForHg(graph_, frames, attach_pip, kombi_thr_m, pos_m, true);
                nbt::kombinav::KombiClient::Result r = client_.send(frames, &detail);
                if (r == nbt::kombinav::KombiClient::kOk) {
                    last_dir_ = st.direction;
                    last_road_ = road;
                    last_dist_ = dist;
                    last_unit_ = unit;
                    last_pos_m_ = pos_m;
                    recordLaneGraph(lanes);
                    pip_attached_on_graph_ = attach_pip;
                    last_b006_dist_ms_ = now;
                    blankAfterGs2Settled(now);
                    return;
                }
                if (r == nbt::kombinav::KombiClient::kRejected) {
                    hg_log(log_path_, "hg: in-place maneuver rejected, using full start()");
                    inplace_ok_ = false;
                } else {
                    return;
                }
            }
        }

        std::vector<nbt::kombinav::Frame> frames;
        if (!graph_.start(glyph, road, dist, unit, frames, lp)) return;
        cp::hg::patchGraphForHg(graph_, frames, attach_pip, kombi_thr_m, pos_m, false);
        if (client_.send(frames, &detail) == nbt::kombinav::KombiClient::kOk) {
            route_shown_ = true;
            last_dir_ = st.direction;
            last_road_ = road;
            last_dist_ = dist;
            last_unit_ = unit;
            last_pos_m_ = pos_m;
            recordLaneGraph(lanes);
            pip_attached_on_graph_ = attach_pip;
            last_b006_dist_ms_ = now;
            blankAfterGs2Settled(now);
        }
    }

    // Steps aside for BMW factory navigation WITHOUT sending 0xB006 cancel/detach (which would cancel
    // the driver's factory route on shared handle 0xC8), while releasing Display 1, 0xB009, and .120.
    void yieldRoute() {
        bool had_any = route_shown_ || pip_ready_;
        client_.close();
        closePipOnly();
        route_shown_ = false;
        inplace_ok_ = true;
        pip_failed_route_ = false;
        pip_attached_on_graph_ = false;
        in_gs3_mode_ = false;
        in_gs3_display_ = false;
        gs3_exit_ms_ = 0;
        last_dir_ = -1;
        last_unit_ = -1;
        last_pos_m_ = -1.0;
        last_road_.clear();
        last_dist_.clear();
        last_lanes_.clear();
        posted_lanes_.clear();
        if (had_any) {
            hg_log(log_path_, "hg: yielded to BMW factory navigation (PiP released, 0xB006 untouched)");
        }
    }

    void clearRoute() {
        if (route_shown_) {
            if (pip_attached_on_graph_) {
                std::vector<nbt::kombinav::Frame> det;
                cp::hg::buildPipDetachFrames(graph_.handle(), det);
                std::string detail;
                if (!det.empty()) client_.send(det, &detail);
            }
            client_.cancel(graph_);
            hg_log(log_path_, "hg: route cleared on 0xB006");
        }
        closePipOnly();
        route_shown_ = false;
        inplace_ok_ = true;
        pip_failed_route_ = false;
        pip_attached_on_graph_ = false;
        in_gs3_mode_ = false;
        in_gs3_display_ = false;
        gs3_exit_ms_ = 0;
        last_dir_ = -1;
        last_unit_ = -1;
        last_pos_m_ = -1.0;
        last_road_.clear();
        last_dist_.clear();
        last_lanes_.clear();
        posted_lanes_.clear();
    }

    bool isRouteShown() const { return route_shown_; }
    int nextPollMs() const { return in_gs3_mode_ && bar_.moving(mono_ms()) ? 60 : 120; }

private:
    void recordLaneGraph(const nbt::kombinav::KombiLanes& lanes) {
        if (!lanes.empty() || !last_lanes_.empty()) {
            char msg[80];
            snprintf(msg, sizeof(msg), "hg: lane graph %u -> %u, GS %d",
                     (unsigned)last_lanes_.size(), (unsigned)lanes.size(), in_gs3_mode_ ? 3 : 2);
            hg_log(log_path_, msg);
        }
        last_lanes_ = lanes;
        lane_refresh_.graphSent(!lanes.empty());
    }

    // Blanks Display 1 only AFTER 0xB006 has detached 0x02000000 and KOMBI has had >= 600 ms to
    // finish transitioning back to its native GS 2 arrow (prevents any blank-arrow gap).
    void blankAfterGs2Settled(int64_t now) {
        if (!in_gs3_mode_ && in_gs3_display_ && !pip_attached_on_graph_ && pip_ready_ &&
            gs3_exit_ms_ > 0 && (now - gs3_exit_ms_) >= 600) {
            cp::hg::RenderParams rp;
            unsigned meta = (sink_.sink().kind == cp::hg::SINK_HUD)
                                ? cp::hg::META_HUD_MAP
                                : cp::hg::META_CLUSTER_MAP;
            uint16_t seq = (uint16_t)((0x5678u + (++pic_seq_)) & 0xFFFFu);
            screen_.present(seq, meta, (int)sink_.sink().width, (int)sink_.sink().height,
                            rp, true, log_path_);
            in_gs3_display_ = false;
            gs3_exit_ms_ = 0;
        }
    }
    bool openPipPipeline() {
        if (!alias_.acquire(log_path_)) return false;
        if (!sink_.open(cluster_ip_.c_str(), "160.48.199.120", log_path_)) {
            alias_.release(log_path_);
            return false;
        }
        if (!screen_.open(log_path_)) {
            sink_.close(log_path_);
            alias_.release(log_path_);
            return false;
        }

        // Post initial blank frame with valid G30 metadata so Display 1 window is live & transparent
        cp::hg::RenderParams blank_rp;
        unsigned meta = (sink_.sink().kind == cp::hg::SINK_HUD)
                            ? cp::hg::META_HUD_MAP
                            : cp::hg::META_CLUSTER_MAP;
        uint16_t seq = (uint16_t)((0x5678u + (++pic_seq_)) & 0xFFFFu);
        if (!screen_.present(seq, meta, (int)sink_.sink().width, (int)sink_.sink().height,
                             blank_rp, true, log_path_)) {
            screen_.close();
            sink_.close(log_path_);
            alias_.release(log_path_);
            return false;
        }

        // Register PiP resource 0x02000000 on 0xB006 (methods 0x0002, 0x0003, 0x0004)
        std::vector<nbt::kombinav::Frame> setup;
        cp::hg::buildPipSetupFrames(graph_.handle(), setup);
        std::string detail;
        if (client_.send(setup, &detail) != nbt::kombinav::KombiClient::kOk) {
            std::string msg = "hg: 0xB006 PiP setup failed: " + detail;
            hg_log(log_path_, msg.c_str());
            screen_.close();
            sink_.close(log_path_);
            alias_.release(log_path_);
            return false;
        }

        pip_ready_ = true;
        last_posted_bar_ = -1.0f;
        hg_log(log_path_, "hg: PiP pipeline READY (Display 1 + DisplaySink + 0x02000000)");
        return true;
    }

    void closePipOnly() {
        screen_.close();
        sink_.close(pip_ready_ ? log_path_ : 0);
        alias_.release(pip_ready_ ? log_path_ : 0);
        pip_ready_ = false;
        in_gs3_mode_ = false;
        in_gs3_display_ = false;
        gs3_exit_ms_ = 0;
    }

    nbt::kombinav::Graph graph_;
    nbt::kombinav::KombiClient client_;
    VlanAliasLease alias_;
    DisplaySinkClient sink_;
    SecondaryScreenOutput screen_;

    std::string cluster_ip_;
    const char* log_path_;
    long threshold_m_;

    bool route_shown_;
    bool inplace_ok_;
    bool pip_ready_;
    bool pip_failed_route_;
    bool pip_attached_on_graph_;
    bool in_gs3_mode_;
    bool in_gs3_display_;
    int64_t gs3_exit_ms_;

    int last_dir_;
    int last_unit_;
    double last_pos_m_;
    std::string last_road_;
    std::string last_dist_;
    nbt::kombinav::KombiLanes last_lanes_;
    cp::kombi::Lanes posted_lanes_;
    cp::hg::LaneRefresh lane_refresh_;

    unsigned pic_seq_;
    cp::hg::TurnBar bar_;
    float last_posted_bar_;
    int64_t last_post_ms_;
    int64_t last_b006_dist_ms_;
};

static bool read_hg_state(cp_hg_state_t& out) {
    int fd = open(CP_HG_STATE_PATH, O_RDONLY);
    if (fd < 0) return false;
    bool ok = false;
    for (int attempt = 0; attempt < 3; ++attempt) {
        cp_hg_state_t tmp;
        memset(&tmp, 0, sizeof(tmp));
        ssize_t n = pread(fd, &tmp, sizeof(tmp), 0);
        const size_t prefix = offsetof(cp_hg_state_t, lane_extra);
        if ((n == (ssize_t)sizeof(tmp) || n == (ssize_t)prefix ||
             n == (ssize_t)((prefix+7u) & ~(size_t)7u)) &&
            tmp.magic == CP_HG_STATE_MAGIC &&
            tmp.version == CP_HG_STATE_VERSION &&
            tmp.seq_begin != 0 &&
            tmp.seq_begin == tmp.seq_end) {
            if (n != (ssize_t)sizeof(tmp) || tmp.extra_seq != tmp.seq_begin)
                memset(tmp.lane_extra, 0, sizeof(tmp.lane_extra));
            out = tmp;
            ok = true;
            break;
        }
        usleep(1000);
    }
    close(fd);
    return ok;
}

static bool check_hu_node(const char* log_path) {
    const char* skip = getenv("NBT_HG_SKIP_NODE");
    if (skip && skip[0] == '1') return true;
    struct utsname u;
    if (uname(&u) != 0) return false;
    if (strcmp(u.nodename, "hu-omap") != 0) {
        char b[384];
        snprintf(b, sizeof(b), "preflight: nodename='%.128s' (expected 'hu-omap'), exiting", u.nodename);
        hg_log(log_path, b);
        return false;
    }
    return true;
}

static int run_inspect(void) {
    struct utsname u;
    memset(&u, 0, sizeof(u));
    uname(&u);
    printf("NODE: %s\n", u.nodename);

    const char* q_args[] = {"/sbin/ifconfig", "vlan73", 0};
    std::string ifc;
    int irc = run_cmd_capture("/sbin/ifconfig", q_args, ifc, 1500);
    bool has_119 = (irc == 0 && text_has_inet(ifc, "160.48.199.119"));
    bool has_120 = (irc == 0 && text_has_inet(ifc, "160.48.199.120"));
    printf("VLAN73: rc=%d has_119=%d has_120=%d\n", irc, (int)has_119, (int)has_120);

    SecondaryScreenOutput scr;
    bool disp_ok = scr.probeSecondaryDisplay(0);
    printf("DISPLAY_1_800x480: %s\n", disp_ok ? "OK" : "FAIL");
    return (strcmp(u.nodename, "hu-omap") == 0 && has_119 && disp_ok) ? 0 : 1;
}

static int run_demo(int seconds) {
    if (seconds < 4) seconds = 4;
    if (seconds > 60) seconds = 60;
    const char* host = getenv("NBT_KOMBI_HOST");
    const char* cluster_ip = (host && host[0]) ? host : "160.48.199.96";
    long thr = configured_threshold_m();

    printf("cphud-hg demo: %d s simulated approach (threshold=%ld m) -> %s\n", seconds, thr, cluster_ip);
    HgRuntime rt(cluster_ip, CP_HG_LOG_PATH, thr);

    int total_steps = (seconds * 1000) / 200;
    int half = total_steps / 2;
    if (half < 1) half = 1;

    for (int i = 0; i < total_steps && !g_quit; ++i) {
        cp_hg_state_t st;
        memset(&st, 0, sizeof(st));
        st.magic = CP_HG_STATE_MAGIC;
        st.version = CP_HG_STATE_VERSION;
        st.active = 1;
        st.has_distance = 1;

        bool second_leg = (i >= half);
        int leg_i = second_leg ? (i - half) : i;
        int leg_n = second_leg ? (total_steps - half) : half;
        if (leg_n < 2) leg_n = 2;

        long d_m = (long)((250 * (leg_n - 1 - leg_i)) / (leg_n - 1));
        st.distance_m = (int32_t)d_m;
        std::string dtxt;
        int u = cp::kombi::U_M;
        cp::kombi::metricDisplay(d_m, dtxt, u);
        st.unit = u;
        strncpy(st.dist_text, dtxt.c_str(), sizeof(st.dist_text) - 1);

        if (!second_leg) {
            st.direction = cp::kombi::DIR_RIGHT;
            strncpy(st.road, "Omladinskih brigada", sizeof(st.road) - 1);
        } else {
            st.direction = cp::kombi::DIR_ROUNDABOUT_CCW_STR;
            st.roundabout_exit = 2;
            strncpy(st.road, "Bulevar Mihajla Pupina", sizeof(st.road) - 1);
        }

        rt.stepManeuver(st);
        sleep_ms(200);
    }

    rt.clearRoute();
    printf("cphud-hg demo: finished and cleaned up\n");
    return 0;
}

#endif // !_WIN32

int main(int argc, char** argv) {
    if (argc >= 2 && strcmp(argv[1], "--selftest") == 0) {
        return run_selftest();
    }
    if (argc >= 3 && strcmp(argv[1], "--dump-ppm") == 0) {
        cp::hg::RenderParams rp;
        rp.direction = (argc >= 4) ? atoi(argv[3]) : (int)cp::kombi::DIR_RIGHT;
        long dm = (argc >= 5) ? atol(argv[4]) : 90L;
        rp.roundabout_exit = (argc >= 6) ? atoi(argv[5]) : 0;
        rp.bar_ratio = cp::hg::turnBarFill(dm, cp::hg::kDefaultHgThresholdM);
        std::vector<uint8_t> inset((size_t)277 * 160 * 4, 0);
        cp::hg::renderInsetBgra(&inset[0], 277, 160, 277 * 4, rp);
        return save_ppm_from_bgra(argv[2], &inset[0], 277, 160, 277 * 4) ? 0 : 1;
    }

#ifdef _WIN32
    fprintf(stderr, "cphud-hg: live daemon mode requires QNX Neutrino\n");
    return 1;
#else
    signal(SIGTERM, on_quit_signal);
    signal(SIGINT,  on_quit_signal);
    signal(SIGHUP,  on_quit_signal);
    signal(SIGPIPE, SIG_IGN);
    signal(SIGALRM, on_alarm_watchdog);
    unsetenv("LD_PRELOAD");
    unsetenv("NBT_CARPLAY_HUD");

    if (argc >= 2 && strcmp(argv[1], "--inspect") == 0) {
        return run_inspect();
    }
    if (argc >= 2 && strcmp(argv[1], "--demo") == 0) {
        int secs = (argc >= 3) ? atoi(argv[2]) : 16;
        return run_demo(secs);
    }

    // Singleton guard
    long existing_pid = read_pid_file(CP_HG_PID_PATH);
    if (existing_pid > 1 && existing_pid != (long)getpid() && pid_is_alive(existing_pid)) {
        return 0;
    }
    write_pid_file(CP_HG_PID_PATH, (long)getpid());

    if (!check_hu_node(CP_HG_LOG_PATH)) {
        unlink(CP_HG_PID_PATH);
        return 0; // graceful exit on unsupported board -> hook uses stock GS 2
    }
    {
        SecondaryScreenOutput probe;
        if (!probe.probeSecondaryDisplay(CP_HG_LOG_PATH)) {
            unlink(CP_HG_PID_PATH);
            return 0; // graceful exit on non-800x480 Display 1 -> hook uses stock GS 2
        }
    }

    const char* host = getenv("NBT_KOMBI_HOST");
    const char* cluster_ip = (host && host[0]) ? host : "160.48.199.96";
    long thr = configured_threshold_m();
    HgRuntime rt(cluster_ip, CP_HG_LOG_PATH, thr);

    bool advertised_ready = false;
    if (!hg_disabled_by_flag()) {
        write_ready_file(true);
        advertised_ready = true;
    }
    hg_log(CP_HG_LOG_PATH, "cphud-hg: daemon started and standing by");

    while (!g_quit) {
        if (hg_disabled_by_flag()) {
            if (rt.isRouteShown()) rt.clearRoute();
            if (advertised_ready) {
                write_ready_file(false);
                advertised_ready = false;
                hg_log(CP_HG_LOG_PATH, "cphud-hg: paused by disable flag, yielding to GS 2");
            }
            sleep_ms(500);
            continue;
        }
        if (!advertised_ready) {
            write_ready_file(true);
            advertised_ready = true;
            hg_log(CP_HG_LOG_PATH, "cphud-hg: resumed");
        }

        cp_hg_state_t st;
        bool have = read_hg_state(st);
        bool owner_alive = have && (st.owner_pid <= 1 || pid_is_alive((long)st.owner_pid));

        if (owner_alive && st.active == CP_HG_ACTIVE_GUIDING) {
            rt.stepManeuver(st);
            sleep_ms(rt.nextPollMs());
        } else if (have && st.active == CP_HG_ACTIVE_YIELD) {
            rt.yieldRoute();
            sleep_ms(150);
        } else {
            if (rt.isRouteShown()) {
                if (!have) {
                    hg_log(CP_HG_LOG_PATH, "hg: guidance state unavailable");
                } else if (!owner_alive) {
                    char msg[96];
                    snprintf(msg, sizeof(msg), "hg: guidance owner pid=%ld no longer running", (long)st.owner_pid);
                    hg_log(CP_HG_LOG_PATH, msg);
                } else {
                    hg_log(CP_HG_LOG_PATH, "hg: guidance cleared by owner");
                }
                rt.clearRoute();
            }
            sleep_ms(150);
        }
    }

    rt.clearRoute();
    write_ready_file(false);
    unlink(CP_HG_PID_PATH);
    hg_log(CP_HG_LOG_PATH, "cphud-hg: daemon stopped cleanly");
    return 0;
#endif
}
