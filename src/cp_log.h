/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Bounded, best-effort diagnostics for QNX /dev/shmem. C99 and C++98.
 * Each log has one owner process. All threads in that process share a sink.
 */
#ifndef CP_LOG_H
#define CP_LOG_H

#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#define CP_MAIN_LOG_PATH "/dev/shmem/cphud.log"
#define CP_MAIN_LOG_MAX (256 * 1024)
#define CP_WAZE_LOG_MAX (256 * 1024)
#define CP_HG_LOG_MAX   (128 * 1024)
#define CP_LOG_REPEAT_MS 5000

typedef struct {
    pthread_mutex_t lock;
    int64_t last_ms;
    char last[512];
} cp_log_sink_t;
#define CP_LOG_INIT { PTHREAD_MUTEX_INITIALIZER, 0, {0} }

/* Use a bounded offset even if two processes briefly overlap during restart.
 * O_APPEND would race the size check. Keep a single file with no backup.
 * Only recycle our own paths, never truncate a user-specified --log file. */
static inline int cp_log_store(const char* path, int recycle, int limit,
                               const char* line, int len) {
    int ok = 0;
    if (len <= 0 || len > limit) return 0;
#ifdef _WIN32
    int fd = _open(path, _O_WRONLY | _O_CREAT | _O_BINARY, _S_IREAD | _S_IWRITE);
    if (fd < 0) return 0;
    __int64 end = _lseeki64(fd, 0, SEEK_END);
    if (end > limit - len && recycle && _chsize_s(fd, 0) == 0)
        end = _lseeki64(fd, 0, SEEK_SET);
    if (end >= 0 && end <= limit - len) ok = (_write(fd, line, len) == len);
    _close(fd);
#else
    int flags = O_WRONLY | O_CREAT | O_NONBLOCK;
#ifdef O_NOFOLLOW
    flags |= O_NOFOLLOW;
#endif
    int fd = open(path, flags, 0600);
    struct stat st;
    if (fd < 0) return 0;
    if (fstat(fd, &st) == 0 && st.st_size >= 0) {
        off_t end = st.st_size;
        if (end > limit - len && recycle && ftruncate(fd, 0) == 0) end = 0;
        if (end <= limit - len) ok = (pwrite(fd, line, len, end) == len);
    }
    close(fd);
#endif
    return ok;
}

static inline int cp_log_write(cp_log_sink_t* sink, const char* path, const char* owned_path,
                               int limit, int64_t now_ms, int timestamp, const char* msg) {
    int saved = errno;
    int ok = 0;
    if (!path || !*path || !msg || !*msg) return 0;
    /* Never wait on another logger from the CarPlay driver thread. */
    if (pthread_mutex_trylock(&sink->lock) == 0) {
        if (now_ms <= 0 || sink->last_ms <= 0 || now_ms < sink->last_ms ||
            now_ms - sink->last_ms >= CP_LOG_REPEAT_MS || strcmp(msg, sink->last) != 0) {
            char line[512];
            int n = timestamp ? snprintf(line, sizeof(line), "[%lld] %s", (long long)now_ms, msg)
                              : snprintf(line, sizeof(line), "%s", msg);
            if (n > 0) {
                if (n >= (int)sizeof(line)) n = (int)sizeof(line) - 1;
                line[n++] = '\n';
                ok = cp_log_store(path, strcmp(path, owned_path) == 0, limit, line, n);
                if (ok) {
                    sink->last_ms = now_ms;
                    snprintf(sink->last, sizeof(sink->last), "%s", msg);
                }
            }
        }
        pthread_mutex_unlock(&sink->lock);
    }
    errno = saved;
    return ok;
}
#endif
