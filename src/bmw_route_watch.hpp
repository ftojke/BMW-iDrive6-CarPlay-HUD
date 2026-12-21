// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
// CarPlay -> BMW HUD/KOMBI (NBT Evo ID6). Factory BMW navigation route watcher (`sloginfo -w`).
//
// Watches QNX system log lines emitted by NavNBTEvoController / MapViewer so CarPlay / Waze guidance
// steps aside cleanly (without sending 0xB006 cancel, which would kill the driver's factory route)
// while BMW's built-in navigation guides, and resumes automatically once the factory route ends
// (or if the driver starts a new CarPlay route while the BMW route is active).
//
// Log protocol (car-verified on NBT Evo ID6):
//   - "RouteGuidanceStarted"                      -> factory route active
//   - "NaviRouteVisibleInMap sourceHandle = <N>"  -> records active route handle <N>
//   - "disable route: routeId <N>"                -> ends only when <N> matches the active handle
//     (starting a factory route disables the old preview route ~1 s later; ignoring mismatched IDs
//     prevents prematurely ending the yield).
//   - Initial backlog dump from `sloginfo -w` within settle_ms of stream open is ignored.
//
// Pure C++98 state machine (`BmwRouteWatch`) is header-only and host-testable; `BmwSlogReader` wraps
// the non-blocking `sloginfo -w` pipe on QNX/POSIX with a clean environment (never inheriting
// LD_PRELOAD or NBT_CARPLAY_HUD).
#ifndef CP_BMW_ROUTE_WATCH_HPP
#define CP_BMW_ROUTE_WATCH_HPP

#include <stdint.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <string>

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#ifdef __QNXNTO__
#include <process.h>
#include <spawn.h>
#endif
#include <sys/wait.h>
#include <unistd.h>
#endif

namespace cp {

class BmwRouteWatch {
public:
    BmwRouteWatch() : active_(false), started_(false), start_ms_(0), settle_ms_(2000) {}

    void reset(int64_t start_ms = 0, int64_t settle_ms = 2000) {
        active_    = false;
        started_   = (start_ms > 0);
        start_ms_  = start_ms;
        settle_ms_ = settle_ms >= 0 ? settle_ms : 0;
        route_id_.clear();
    }

    // Releases active yield (e.g. when the driver explicitly starts a new CarPlay route).
    void release() {
        active_ = false;
        route_id_.clear();
    }

    bool active() const { return active_; }
    const std::string& routeId() const { return route_id_; }

    void onLine(const char* s, int64_t now_ms) {
        if (!s) return;
        if (!started_) {
            started_  = true;
            start_ms_ = now_ms;
        }
        if ((now_ms - start_ms_) < settle_ms_) return;

        if (strstr(s, "RouteGuidanceStarted") != 0) {
            active_ = true;
            route_id_.clear();
            return;
        }

        static const char kVis[] = "NaviRouteVisibleInMap sourceHandle = ";
        const char* p = strstr(s, kVis);
        if (p && active_) {
            p += sizeof(kVis) - 1;
            std::string id;
            while (*p >= '0' && *p <= '9' && id.size() < 24) {
                id.push_back(*p++);
            }
            if (!id.empty()) route_id_ = id;
            return;
        }

        static const char kDis[] = "disable route: routeId ";
        p = strstr(s, kDis);
        if (p && active_ && !route_id_.empty()) {
            p += sizeof(kDis) - 1;
            size_t n = 0;
            while (n < route_id_.size() && p[n] == route_id_[n]) {
                ++n;
            }
            if (n == route_id_.size() && !(p[n] >= '0' && p[n] <= '9')) {
                release();
            }
        }
    }

private:
    bool        active_;
    bool        started_;
    int64_t     start_ms_;
    int64_t     settle_ms_;
    std::string route_id_;
};

#ifndef _WIN32
class BmwSlogReader {
public:
    typedef void (*LogFn)(const char*);

    BmwSlogReader()
        : fd_(-1), child_pid_(-1), is_file_(false), noted_missing_(false),
          next_try_ms_(0), settle_ms_(2000), line_len_(0), log_fn_(0) {
        line_buf_[0] = '\0';
    }

    ~BmwSlogReader() { stop(); }

    void init(LogFn log_fn = 0, int64_t settle_ms = 2000) {
        stop();
        log_fn_        = log_fn;
        settle_ms_     = settle_ms;
        noted_missing_ = false;
        next_try_ms_   = 0;
        line_len_      = 0;
        watch_.reset(0, settle_ms_);
    }

    void poll(int64_t now_ms) {
        if (fd_ < 0) {
            if (now_ms >= next_try_ms_) start(now_ms);
            if (fd_ < 0) return;
        }
        for (int round = 0; round < 64; ++round) {
            char chunk[256];
            ssize_t r = ::read(fd_, chunk, sizeof(chunk));
            if (r == 0 && !is_file_) {
                closePipeAndReap(false);
                next_try_ms_ = now_ms + 10000;
                if (log_fn_) log_fn_("slog: sloginfo ended, restarting watch in 10s");
                return;
            }
            if (r <= 0) return;
            for (ssize_t i = 0; i < r; ++i) {
                if (chunk[i] == '\n') {
                    line_buf_[line_len_] = '\0';
                    watch_.onLine(line_buf_, now_ms);
                    line_len_ = 0;
                } else if (chunk[i] != '\r' && line_len_ + 1 < sizeof(line_buf_)) {
                    line_buf_[line_len_++] = chunk[i];
                }
            }
        }
    }

    bool active() const { return watch_.active(); }

    void release() { watch_.release(); }

    void stop() {
        closePipeAndReap(true);
        watch_.release();
        line_len_ = 0;
    }

private:
    void start(int64_t now_ms) {
        line_len_ = 0;
        const char* fpath = getenv("NBT_SLOG_FILE");
        if (fpath && fpath[0]) {
            fd_ = ::open(fpath, O_RDONLY);
            is_file_ = true;
            if (fd_ >= 0) {
                watch_.reset(now_ms, settle_ms_);
            } else {
                next_try_ms_ = now_ms + 2000;
            }
            return;
        }
        is_file_ = false;

        int pfd[2];
        if (::pipe(pfd) != 0) {
            next_try_ms_ = now_ms + 60000;
            return;
        }
        ::fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
        ::fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
        int fl = ::fcntl(pfd[0], F_GETFL, 0);
        ::fcntl(pfd[0], F_SETFL, fl | O_NONBLOCK);

        static char a0[] = "sloginfo";
        static char a1[] = "-w";
        static char* const argv[] = { a0, a1, 0 };
        // Clean environment: never propagate LD_PRELOAD or NBT_CARPLAY_HUD into sloginfo.
        static char e0[] = "PATH=/bin:/usr/bin:/proc/boot";
        static char* const envp[] = { e0, 0 };
        static const char* const kPaths[] = {
            "/usr/bin/sloginfo", "/bin/sloginfo", "/proc/boot/sloginfo"
        };

        pid_t pid = -1;
#ifdef __QNXNTO__
        int devnull = ::open("/dev/null", O_RDWR);
        int fd_map[3];
        fd_map[0] = devnull >= 0 ? devnull : -1;
        fd_map[1] = pfd[1];
        fd_map[2] = devnull >= 0 ? devnull : -1;
        struct inheritance inh;
        memset(&inh, 0, sizeof(inh));
        for (size_t i = 0; i < 3 && pid < 0; ++i) {
            if (::access(kPaths[i], X_OK) == 0) {
                pid = ::spawn(kPaths[i], 3, fd_map, &inh, argv, envp);
            }
        }
        if (devnull >= 0) ::close(devnull);
#else
        int found = -1;
        for (size_t i = 0; i < 3; ++i) {
            if (::access(kPaths[i], X_OK) == 0) { found = (int)i; break; }
        }
        if (found >= 0) {
            pid = ::fork();
            if (pid == 0) {
                int devnull = ::open("/dev/null", O_RDWR);
                if (devnull >= 0) {
                    ::dup2(devnull, 0);
                    ::dup2(devnull, 2);
                    if (devnull > 2) ::close(devnull);
                }
                ::dup2(pfd[1], 1);
                ::close(pfd[0]);
                ::close(pfd[1]);
                ::execve(kPaths[found], argv, envp);
                ::_exit(127);
            }
        }
#endif
        ::close(pfd[1]);
        if (pid < 0) {
            ::close(pfd[0]);
            if (!noted_missing_) {
                if (log_fn_) log_fn_("slog: sloginfo unavailable (BMW-route yield inactive)");
                noted_missing_ = true;
            }
            next_try_ms_ = now_ms + 60000;
            return;
        }
        fd_ = pfd[0];
        child_pid_ = pid;
        watch_.reset(now_ms, settle_ms_);
        if (log_fn_) log_fn_("slog: BMW factory-route watch active (sloginfo -w)");
    }

    void closePipeAndReap(bool terminate_child) {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
        if (child_pid_ > 1) {
            if (terminate_child) {
                ::kill(child_pid_, SIGTERM);
            }
            int st = 0;
            pid_t wr = ::waitpid(child_pid_, &st, WNOHANG);
            if (wr == 0 && terminate_child) {
                ::usleep(10000);
                wr = ::waitpid(child_pid_, &st, WNOHANG);
                if (wr == 0) {
                    ::kill(child_pid_, SIGKILL);
                    ::waitpid(child_pid_, &st, 0);
                }
            }
            child_pid_ = -1;
        }
    }

    int           fd_;
    pid_t         child_pid_;
    bool          is_file_;
    bool          noted_missing_;
    int64_t       next_try_ms_;
    int64_t       settle_ms_;
    size_t        line_len_;
    char          line_buf_[512];
    LogFn         log_fn_;
    BmwRouteWatch watch_;
};
#endif // !_WIN32

} // namespace cp

#endif
