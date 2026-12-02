#define _XOPEN_SOURCE 600
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <unistd.h>

int main(void) {
    int master = posix_openpt(O_RDWR | O_NOCTTY);
    if (master < 0 || grantpt(master) || unlockpt(master)) goto fail;
    char *name = ptsname(master);
    int slave = name ? open(name, O_RDWR | O_NOCTTY) : -1;
    if (slave < 0) goto fail;
    pid_t child = fork();
    if (child < 0) goto fail;
    if (!child) {
        close(master);
        if (setsid() < 0 || ioctl(slave, TIOCSCTTY, 0)) _exit(125);
        for (int fd = 0; fd < 3; fd++) if (dup2(slave, fd) < 0) _exit(126);
        close(slave);
        execl("/bin/sh", "sh", (char *)0);
        _exit(127);
    }
    const char cmd[] = "echo hi\nexit\n";
    if (write(master, cmd, sizeof cmd - 1) != sizeof cmd - 1) goto fail;
    char output[1024] = {0};
    size_t used = 0;
    while (!strstr(output, "\nhi\r\n")) {
        ssize_t n = read(master, output + used, sizeof output - used - 1);
        if (n <= 0) goto fail;
        used += n;
    }
    int status;
    if (waitpid(child, &status, 0) != child || status) goto fail;
    close(master);
    if (read(slave, output, 1) != -1 || errno != EIO) goto fail;
    puts("PASS pty");
    return 0;
fail:
    perror("FAIL pty");
    return 1;
}
