/* Linux ABI desktop prerequisites: build unchanged against target musl. */
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>
#include <sys/epoll.h>
#include <sys/eventfd.h>
#include <sys/auxv.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

#define CHECK(expr, stage) do { if (!(expr)) { \
    fprintf(stderr, "FAIL %s (errno=%d: %s; may be stale for a value mismatch)\n", \
            stage, errno, strerror(errno)); return 1; \
} } while (0)

int main(int argc, char **argv) {
    int s[2], pipefd[2], received = -1, efd, ep;
    uint64_t count = 1, observed = 0;
    struct epoll_event event = { .events = EPOLLIN, .data.u32 = 42 }, ready;
    char byte = 'D', in = 0;
    struct pollfd p;
    struct iovec iov = { .iov_base = &byte, .iov_len = 1 };
    union { struct cmsghdr align; char bytes[CMSG_SPACE(sizeof(int))]; } control = {0};
    struct msghdr msg = {0};
    struct cmsghdr *c;
    const char *execfn = (const char *)getauxval(AT_EXECFN);
    CHECK(argc > 0 && execfn && strcmp(execfn, argv[0]) == 0, "AT_EXECFN");
    puts("PASS execfn");
    void *mem = mmap(NULL, 4096, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    CHECK(mem != MAP_FAILED, "mmap");
    memcpy(mem, "desktop", 8);
    CHECK(mprotect(mem, 4096, PROT_READ) == 0, "mprotect");
    CHECK(memcmp(mem, "desktop", 8) == 0, "memory contents");
    CHECK(madvise(mem, 4096, MADV_DONTNEED) == 0, "discard private page");
    for (size_t i = 0; i < 4096; i++)
        CHECK(((const unsigned char *)mem)[i] == 0, "discarded page contents");
    CHECK(munmap(mem, 4096) == 0, "munmap");
    puts("PASS memory");

    efd = eventfd(0, EFD_NONBLOCK | EFD_CLOEXEC);
    CHECK(efd >= 0, "eventfd");
    ep = epoll_create1(EPOLL_CLOEXEC);
    CHECK(ep >= 0, "epoll_create1");
    CHECK(epoll_ctl(ep, EPOLL_CTL_ADD, efd, &event) == 0, "epoll_ctl");
    CHECK(write(efd, &count, sizeof(count)) == sizeof(count), "eventfd write");
    CHECK(epoll_wait(ep, &ready, 1, 1000) == 1 &&
          (ready.events & EPOLLIN) && ready.data.u32 == 42, "epoll_wait");
    CHECK(read(efd, &observed, sizeof(observed)) == sizeof(observed) && observed == 1,
          "eventfd read");
    errno = 0;
    CHECK(read(efd, &observed, sizeof(observed)) == -1 && errno == EAGAIN,
          "eventfd empty nonblocking");
    close(ep); close(efd);
    efd = eventfd(2, EFD_SEMAPHORE | EFD_NONBLOCK);
    CHECK(efd >= 0, "eventfd semaphore create");
    CHECK(read(efd, &observed, sizeof(observed)) == sizeof(observed) && observed == 1,
          "eventfd semaphore first read");
    CHECK(read(efd, &observed, sizeof(observed)) == sizeof(observed) && observed == 1,
          "eventfd semaphore second read");
    close(efd);
    puts("PASS eventfd-epoll");

    CHECK(socketpair(AF_UNIX, SOCK_STREAM, 0, s) == 0, "socketpair");
    CHECK(write(s[0], &byte, 1) == 1, "socket write");
    p.fd = s[1]; p.events = POLLIN; p.revents = 0;
    CHECK(poll(&p, 1, 1000) == 1 && (p.revents & POLLIN), "socket poll");
    CHECK(read(s[1], &in, 1) == 1 && in == byte, "socket read");
    puts("PASS unix-poll");
    CHECK(pipe(pipefd) == 0, "pipe");
    msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = control.bytes; msg.msg_controllen = sizeof(control.bytes);
    c = CMSG_FIRSTHDR(&msg);
    c->cmsg_level = SOL_SOCKET; c->cmsg_type = SCM_RIGHTS;
    c->cmsg_len = CMSG_LEN(sizeof(int));
    memcpy(CMSG_DATA(c), &pipefd[1], sizeof(int));
    CHECK(sendmsg(s[0], &msg, 0) == 1, "sendmsg SCM_RIGHTS");
    p.fd = s[1]; p.events = POLLIN; p.revents = 0;
    CHECK(poll(&p, 1, 1000) == 1 && (p.revents & POLLIN), "poll readable");
    memset(&control, 0, sizeof(control));
    memset(&msg, 0, sizeof(msg));
    iov.iov_base = &in; msg.msg_iov = &iov; msg.msg_iovlen = 1;
    msg.msg_control = control.bytes; msg.msg_controllen = sizeof(control.bytes);
    CHECK(recvmsg(s[1], &msg, 0) == 1 && in == byte, "recvmsg data");
    c = CMSG_FIRSTHDR(&msg);
    CHECK(!(msg.msg_flags & MSG_CTRUNC) && c && c->cmsg_level == SOL_SOCKET &&
          c->cmsg_type == SCM_RIGHTS && c->cmsg_len >= CMSG_LEN(sizeof(int)),
          "recvmsg SCM_RIGHTS");
    memcpy(&received, CMSG_DATA(c), sizeof(received));
    CHECK(write(received, &byte, 1) == 1 && read(pipefd[0], &in, 1) == 1 && in == byte,
          "transferred descriptor");
    close(received); close(pipefd[0]); close(pipefd[1]); close(s[0]); close(s[1]);
    puts("PASS unix-poll-fd-passing");
    puts("PASS musl-desktop-probe");
    return 0;
}
