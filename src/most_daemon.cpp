// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "cp_log.h"
#include "hg_ipc.h"
#include "kombi_defs.hpp"
#include <stdlib.h>
#include <signal.h>
#include <sys/socket.h>
#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include "most/hud.h"

static volatile sig_atomic_t stopping;
static void stop(int) { stopping = 1; }
static void logLine(const char *s) {
    static cp_log_sink_t sink = CP_LOG_INIT;
    cp_log_write(&sink, CP_HG_LOG_PATH, CP_HG_LOG_PATH, CP_HG_LOG_MAX,
                 hud::nowMs(), 1, s);
}

// Only the drawing worker reads this snapshot. Keep the BMW yield decision
// and the maneuver on the same generation of the hook's state.
namespace hud {
static cp_hg_state_t state;
bool factoryRoute() {
    memset(&state, 0, sizeof state);
    if (stopping) return false;
    int fd = open(CP_HG_STATE_PATH, O_RDONLY);
    if (fd < 0) return false;
    for (int i = 0; i < 3; ++i) {
        cp_hg_state_t s;
        if (pread(fd, &s, sizeof s, 0) == sizeof s &&
            s.magic == CP_HG_STATE_MAGIC && s.version == CP_HG_STATE_VERSION &&
            s.seq_begin && s.seq_begin == s.seq_end && s.owner_pid > 1 &&
            (kill(s.owner_pid, 0) == 0 || errno == EPERM)) {
            state = s;
            break;
        }
    }
    close(fd);
    return state.active == CP_HG_ACTIVE_YIELD;
}

bool readGuide(Guide &g) {
    using namespace cp::kombi;
    memset(&g, 0, sizeof g);
    const cp_hg_state_t &s = state;
    g_noFile = s.active != CP_HG_ACTIVE_GUIDING;
    if (g_noFile) return false;
    g.active = true;
    g.dist = s.distance_m > 0 ? s.distance_m : 0;
    g.units = s.unit >= U_M ? s.unit - 1 : s.unit;
    snprintf(g.distS, sizeof g.distS, "%.15s", s.dist_text);
    snprintf(g.road, sizeof g.road, "%.95s", s.road);
    g.angle = s.has_exit_angle ? s.exit_angle : 0;
    switch (s.arrival ? DIR_DESTINATION : s.direction) {
    case DIR_STRAIGHT: g.type = 51; break;
    case DIR_LEFT: g.type = 1; break;
    case DIR_RIGHT: g.type = 2; break;
    case DIR_HALF_LEFT: g.type = 49; break;
    case DIR_HALF_RIGHT: g.type = 50; break;
    case DIR_TIGHT_LEFT: g.type = 47; break;
    case DIR_TIGHT_RIGHT: g.type = 48; break;
    case DIR_UTURN_LEFT: case DIR_UTURN_RIGHT:
        g.type = 4; g.side = s.direction == DIR_UTURN_RIGHT; break;
    case DIR_DESTINATION: g.type = 12; break;
    case DIR_HIGHWAY_OUT_L: g.type = 22; break;
    case DIR_HIGHWAY_OUT_R: g.type = 23; break;
    case DIR_HIGHWAY_IN_L: case DIR_LANE_CHANGE_L: case DIR_FORK_LEFT: g.type = 13; break;
    case DIR_HIGHWAY_IN_R: case DIR_LANE_CHANGE_R: case DIR_FORK_RIGHT: g.type = 14; break;
    default:
        if (s.direction < DIR_ROUNDABOUT_CW || s.direction > DIR_ROUNDABOUT_CCW_HL)
            return false;
        g.side = s.direction == DIR_ROUNDABOUT_CW;
        g.type = s.roundabout_exit >= 1 && s.roundabout_exit <= 19 ? 27+s.roundabout_exit : 6;
        if (!s.has_exit_angle && s.direction >= DIR_ROUNDABOUT_CCW_STR) {
            static const int angles[] = {0,45,90,135,180,-135,-90,-45};
            g.angle = angles[s.direction-DIR_ROUNDABOUT_CCW_STR];
        }
    }
    static const int angles[] = {0,0,-45,45,-135,135,-90,90,-180,180};
    for (int i=0; i<s.lane_count && i<8; ++i) {
        if (!s.lane_arrow[i] || s.lane_arrow[i]>9) { g.nl=0; break; }
        Lane &l = g.lanes[g.nl++];
        l.status = s.lane_kind[i]==1;
        l.na = 1;
        l.hl = l.ang[0] = angles[s.lane_arrow[i]];
    }
    return true;
}
}

// No guidance requests during detection. Only use the native guidance port.
static bool ethernet() {
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return false;
    struct sockaddr_in a = {};
    a.sin_len = sizeof a;
    a.sin_family = AF_INET;
    a.sin_port = htons(30502);
    inet_pton(AF_INET, "160.48.199.96", &a.sin_addr);
    bool ok = false;
    if (fcntl(fd, F_SETFL, O_NONBLOCK) == 0) {
        ok = connect(fd, (struct sockaddr *)&a, sizeof a) == 0;
        if (!ok && errno == EINPROGRESS) {
            struct pollfd p = {fd, POLLOUT, 0};
            int error = -1;
            socklen_t n = sizeof error;
            ok = poll(&p, 1, 2000)>0 && (p.revents & POLLOUT) &&
                 getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &n)==0 && !error;
        }
    }
    close(fd);
    return ok;
}

static bool marker(const char *path, const char *fmt) {
    FILE *f = fopen(path, "w");
    if (!f) return false;
    int written = fprintf(f, fmt, (long)getpid());
    return fclose(f)==0 && written>0;
}

// The DSI library finds its own dependencies through LD_LIBRARY_PATH. BMW's SSH
// sessions leave out /opt/sys/lib, and the loader reads the path only at startup.
static void useSystemLibraries(char **argv) {
    const char *old = getenv("LD_LIBRARY_PATH");
    char path[2048];
    if (!old) old = "";
    int n = snprintf(path, sizeof path, ":%s:", old);
    if (n < 0 || n >= (int)sizeof path || strstr(path, ":/opt/sys/lib:")) return;
    n = snprintf(path, sizeof path, "%s%s/opt/sys/lib", old, *old ? ":" : "");
    if (n < 0 || n >= (int)sizeof path || setenv("LD_LIBRARY_PATH", path, 1)) return;
    execv(argv[0], argv);
}

static int detect() {
    if (ethernet() || ethernet()) { puts("ETHERNET"); return 0; }
    if (!hud::dsiOpen()) {
        const char *why = dlerror();
        printf("UNKNOWN BMW MOST library could not be loaded: %s\n", why ? why : "no loader message");
        return 0;
    }
    // A sleeping cluster joins the MOST registry only after it wakes.
    for (int i=0; i<300; ++i) {
        if (hud::g_registered && hud::g_host) {
            puts(ethernet() ? "ETHERNET" : "MOST");
            return 0;
        }
        usleep(100000);
    }
    puts(!hud::g_attached ? "UNKNOWN BMW MOST service did not answer" :
         !hud::g_registered ? "UNKNOWN BMW MOST service did not accept registration" :
         "UNKNOWN MOST service works, but no HUDTerminal is registered");
    return 0;
}

int main(int argc, char **argv) {
    useSystemLibraries(argv);
    if (argc == 2 && !strcmp(argv[1], "--detect")) return detect();
    if (argc == 2 && !strcmp(argv[1], "--selftest"))
        return dlopen("/opt/sys/lib/libsys_dsi_colibry.gpp.so.8", RTLD_NOW) ? 0 : 1;
    if (argc != 1) return 2;
    signal(SIGTERM, stop);
    signal(SIGINT, stop);
    signal(SIGPIPE, SIG_IGN);
    hud::g_log = logLine;
    if (!marker(CP_HG_PID_PATH, "%ld\n")) return 1;
    if (!hud::startRenderer()) {
        logLine("MOST: DSI or renderer startup failed");
        unlink(CP_HG_PID_PATH);
        return 1;
    }
    if (!marker(CP_HG_READY_PATH, "1 %ld\n")) stopping = 1;
    while (!stopping) sleep(1);
    unlink(CP_HG_READY_PATH);
    hud::g_enabled = 0;
    usleep(800000);
    unlink(CP_HG_PID_PATH);
    return 0;
}
