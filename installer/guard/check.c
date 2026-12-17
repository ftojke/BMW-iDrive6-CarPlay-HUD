/* SPDX-License-Identifier: PolyForm-Noncommercial-1.0.0
 * Query only. No shell output parsing and no write probe on /fs/sda0. */
#include <sys/statvfs.h>
#include <stdio.h>
int main(void) {
    struct statvfs st;
    const char *path = "/fs/sda0";
    if (statvfs(path, &st) != 0) { perror("statvfs"); return 2; }
    puts((st.f_flag & ST_RDONLY) ? "RO" : "RW");
    return 0;
}
