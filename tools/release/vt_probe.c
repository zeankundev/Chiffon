#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/ioctl.h>
#include <unistd.h>

#define CHECK(expr) do { if (!(expr)) { puts("FAIL vt " #expr); return 1; } } while (0)
int main(void) {
    int fd = open("/dev/tty0", O_RDWR);
    int mode, pg = getpgrp();
    uint16_t state[3], vt_mode[4];
    CHECK(fd >= 0);
    CHECK(ioctl(fd, 0x4b44, &mode) == 0 && mode == 3);
    CHECK(ioctl(fd, 0x4b45, 0) == 0);
    CHECK(ioctl(fd, 0x4b44, &mode) == 0 && mode == 0);
    CHECK(ioctl(fd, 0x4b45, 3) == 0);
    CHECK(ioctl(fd, 0x4b51, 1) == 0 && ioctl(fd, 0x4b51, 0) == 0);
    CHECK(ioctl(fd, 0x4b3b, &mode) == 0 && ioctl(fd, 0x4b3a, mode) == 0);
    CHECK(ioctl(fd, 0x5601, vt_mode) == 0 && ioctl(fd, 0x5602, vt_mode) == 0);
    CHECK(ioctl(fd, 0x5603, state) == 0 && state[0] >= 1);
    CHECK(ioctl(fd, 0x5606, state[0]) == 0 && ioctl(fd, 0x5607, state[0]) == 0);
    CHECK(ioctl(fd, 0x5605, 1) == 0);
    CHECK(ioctl(fd, TIOCSCTTY, 0) == 0 && ioctl(fd, TIOCSPGRP, &pg) == 0);
    CHECK(ioctl(fd, TIOCGPGRP, &mode) == 0 && mode == pg);
    puts("PASS vt");
    return 0;
}
