/* memdump <pid> <hex addr> <len> <out file> */
#include <stdio.h>
#include <stdlib.h>
#include <fcntl.h>
#include <unistd.h>
int main(int c, char **v) {
    if (c < 5) return 1;
    char p[64]; snprintf(p, sizeof p, "/proc/%s/mem", v[1]);
    int fd = open(p, O_RDONLY); if (fd < 0) { perror("open"); return 1; }
    unsigned long long a = strtoull(v[2], 0, 16); size_t n = strtoull(v[3], 0, 0);
    char *b = malloc(n); ssize_t r = pread(fd, b, n, (off_t)a);
    FILE *o = fopen(v[4], "wb"); if (r > 0) fwrite(b, 1, (size_t)r, o); fclose(o);
    printf("read %zd\n", r); return 0;
}
