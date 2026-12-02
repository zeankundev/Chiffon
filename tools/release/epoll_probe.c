#define _GNU_SOURCE
#include <errno.h>
#include <stdio.h>
#include <unistd.h>
#include <sys/epoll.h>

#define CHECK(expr) do { if (!(expr)) { perror("FAIL epoll " #expr); return 1; } } while (0)
int main(void) {
    int ep = epoll_create1(EPOLL_CLOEXEC), p[2], copy;
    struct epoll_event e = { .events = EPOLLIN | EPOLLET, .data.u64 = 0x1234567887654321ULL }, out;
    char byte;
    CHECK(ep >= 0 && pipe(p) == 0);
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, p[0], &e) == 0);
    CHECK(epoll_wait(ep, &out, 1, 0) == 0);
    for (int i = 0; i < 2; i++) {
        CHECK(write(p[1], "x", 1) == 1);
        CHECK(epoll_wait(ep, &out, 1, 10) == 1 && out.events == EPOLLIN && out.data.u64 == e.data.u64);
        CHECK(epoll_wait(ep, &out, 1, 0) == 0);
        CHECK(read(p[0], &byte, 1) == 1);
    }
    e.events = EPOLLIN;
    CHECK(epoll_ctl(ep, EPOLL_CTL_MOD, p[0], &e) == 0);
    CHECK((copy = dup(p[0])) >= 0 && close(p[0]) == 0);
    CHECK(write(p[1], "a", 1) == 1 && epoll_wait(ep, &out, 1, 0) == 1);
    CHECK(epoll_wait(ep, &out, 1, 0) == 1);
    CHECK(close(copy) == 0 && epoll_wait(ep, &out, 1, 0) == 0);
    puts("PASS epoll");
    return 0;
}
