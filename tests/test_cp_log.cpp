// SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
#include "../src/cp_log.h"
#include "test_util.hpp"
#include <unistd.h>

static char path[128];
static cp_log_sink_t sink = CP_LOG_INIT;

static long size_now() {
    struct stat s;
    return stat(path, &s) ? -1 : (long)s.st_size;
}

static bool seed(int bytes) {
    FILE* f = fopen(path, "wb");
    if (!f) return false;
    char block[4096];
    memset(block, 'x', sizeof(block));
    while (bytes > 0) {
        int n = bytes < (int)sizeof(block) ? bytes : (int)sizeof(block);
        if (fwrite(block, 1, n, f) != (size_t)n) { fclose(f); return false; }
        bytes -= n;
    }
    return fclose(f) == 0;
}

static std::string read_line() {
    char line[520] = "";
    FILE* f = fopen(path, "rb");
    if (f) { if (!fgets(line, sizeof(line), f)) line[0] = 0; fclose(f); }
    return line;
}

static void check_cap(int cap) {
    CHECK(seed(cap - 4));
    CHECK(cp_log_write(&sink, path, path, cap, 1000, 0, "abc"));
    CHECK_EQ(size_now(), cap);
    CHECK(cp_log_write(&sink, path, path, cap, 2000, 1, "new"));
    CHECK_STR(read_line(), "[2000] new\n");
    CHECK_EQ(size_now(), 11);
    CHECK(seed(cap + 1536)); // V4 log from a previous session
    CHECK(!cp_log_write(&sink, path, "other", cap, 3000, 0, "custom"));
    CHECK_EQ(size_now(), cap + 1536);
    CHECK(cp_log_write(&sink, path, path, cap, 3000, 0, "fresh"));
    CHECK_STR(read_line(), "fresh\n");
    CHECK_EQ(size_now(), 6);
}

struct Writer { int id; int count; int ok; };
static void* writer(void* p) {
    Writer* w = (Writer*)p;
    for (int i = 0; i < w->count; ++i) {
        char msg[128];
        snprintf(msg, sizeof(msg), "writer=%d tick=%d %080d", w->id, i, 1);
        w->ok += cp_log_write(&sink, path, path, 2048, 0, 0, msg);
    }
    return 0;
}

int main() {
#ifdef __QNXNTO__
    snprintf(path, sizeof(path), "/dev/shmem/test-cp-log-%ld", (long)getpid());
#else
    snprintf(path, sizeof(path), "test-cp-log-%ld.tmp", (long)getpid());
#endif
    CHECK_EQ(CP_MAIN_LOG_MAX + CP_WAZE_LOG_MAX + CP_HG_LOG_MAX, 640 * 1024);
    check_cap(CP_MAIN_LOG_MAX);
    check_cap(CP_WAZE_LOG_MAX);
    check_cap(CP_HG_LOG_MAX);
    CHECK(!cp_log_write(&sink, path, path, 64, 7999, 0, "fresh"));
    CHECK(cp_log_write(&sink, path, path, 64, 8000, 0, "fresh"));
    CHECK_EQ(size_now(), 12);
    CHECK(!cp_log_write(&sink, path, path, 3, 8010, 0, "long"));
    CHECK_EQ(size_now(), 12);
    CHECK(cp_log_write(&sink, path, path, 512, 9000, 1, std::string(1000, 'y').c_str()));
    CHECK_EQ(size_now(), 512);
    CHECK_EQ(read_line()[511], '\n');
    errno = EBUSY;
    CHECK(!cp_log_write(&sink, "missing-dir/no-log", path, 64, 0, 0, "skip"));
    CHECK_EQ(errno, EBUSY);
#ifdef __linux__
    CHECK(!cp_log_write(&sink, "/dev/full", path, 64, 0, 0, "full"));
#endif
    CHECK_EQ(pthread_mutex_lock(&sink.lock), 0);
    CHECK(!cp_log_write(&sink, path, path, 64, 0, 0, "busy"));
    CHECK_EQ(pthread_mutex_unlock(&sink.lock), 0);
    CHECK(seed(0));
    Writer a = {1, 120, 0}, b = {2, 120, 0};
    pthread_t t;
    int rc = pthread_create(&t, 0, writer, &a);
    CHECK_EQ(rc, 0);
    writer(&b);
    if (!rc) CHECK_EQ(pthread_join(t, 0), 0);
    CHECK(a.ok + b.ok > 30);
    CHECK(size_now() > 0 && size_now() <= 2048);
    CHECK(read_line().find("writer=") == 0);
#ifdef __linux__
    // Three consecutive 10-hour runs at 3 changed banners per second, no restart.
    int end = 0, wraps = 0;
    CHECK(seed(0));
    for (int i = 0; i < 324000; ++i) {
        char msg[128];
        int n = snprintf(msg, sizeof(msg), "%099d", i);
        if (end + n + 1 > CP_WAZE_LOG_MAX) { end = 0; ++wraps; }
        end += n + 1;
        if (!cp_log_write(&sink, path, path, CP_WAZE_LOG_MAX, 1LL+i*333, 0, msg) ||
            size_now() != end || end > CP_WAZE_LOG_MAX) { CHECK(false); break; }
    }
    CHECK_EQ(wraps, 123);
    printf("30 simulated hours, 324000 writes, %d rollovers\n", wraps);
#endif
    CHECK_EQ(remove(path), 0);
    TEST_RETURN();
}
