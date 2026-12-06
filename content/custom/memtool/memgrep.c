/* memgrep <pid> <min region size> <needle>... : search a process's rw memory for byte strings,
   print region start + offset of every hit (max 20 per needle). Root only. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <unistd.h>
int main(int argc, char **argv) {
    if (argc < 4) return 1;
    char path[64]; snprintf(path, sizeof path, "/proc/%s/maps", argv[1]);
    FILE *m = fopen(path, "r"); snprintf(path, sizeof path, "/proc/%s/mem", argv[1]);
    int fd = open(path, O_RDONLY); if (!m || fd < 0) { perror("open"); return 1; }
    unsigned long long minsz = strtoull(argv[2], 0, 0);
    char line[512]; static char buf[1 << 24];
    int hits[64] = {0};
    while (fgets(line, sizeof line, m)) {
        unsigned long long a, b; char perm[8];
        if (sscanf(line, "%llx-%llx %7s", &a, &b, perm) != 3 || perm[0] != 'r') continue;
        if (b - a < minsz || strstr(line, "/dev/") || strstr(line, ".so")) continue;
        for (unsigned long long p = a; p < b; p += sizeof buf - 256) {
            size_t n = (b - p) < sizeof buf ? (size_t)(b - p) : sizeof buf;
            ssize_t r = pread(fd, buf, n, (off_t)p); if (r <= 0) break;
            for (int k = 3; k < argc; k++) {
                size_t L = strlen(argv[k]);
                for (char *q = buf; (q = memmem(q, (size_t)(buf + r - q), argv[k], L)); q++)
                    if (hits[k]++ < 20) printf("%s @ 0x%llx (region %llx)\n", argv[k], p + (q - buf), a);
            }
        }
    }
    for (int k = 3; k < argc; k++) printf("%s: %d hits\n", argv[k], hits[k]);
    return 0;
}
