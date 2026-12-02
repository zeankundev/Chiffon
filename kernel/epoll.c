#include "kernel.h"
#include "socket.h"

#define EPOLLIN 1u
#define EPOLLOUT 4u
#define EPOLLHUP 16u
#define EPOLLONESHOT (1u << 30)
#define EPOLLET (1u << 31)

struct event {
    uint32_t mask;
    uint64_t data;
}
#ifdef __x86_64__
__attribute__((packed))
#endif
;

struct watch {
    struct file *file;
    int fd, disabled;
    uint32_t previous, pending;
    struct event event;
};
struct epoll {
    struct epoll *next;
    unsigned cursor;
    struct watch watch[NOFILE];
};
static struct epoll *instances;

struct file *epoll_new(void) {
    struct epoll *ep = kmalloc(sizeof *ep);
    if (!ep) return 0;
    struct file *f = kmalloc(sizeof *f);
    if (!f) { kfree(ep); return 0; }
    memset(ep, 0, sizeof *ep);
    memset(f, 0, sizeof *f);
    ep->next = instances;
    instances = ep;
    f->type = F_EPOLL;
    f->refs = 1;
    f->epoll = ep;
    return f;
}

/* Weak watches track open file descriptions across fork/dup and vanish on final close. */
void epoll_forget(struct file *f) {
    for (struct epoll **link = &instances; *link; link = &(*link)->next) {
        struct epoll *ep = *link;
        if (ep == f->epoll) {
            *link = ep->next;
            kfree(ep);
            return;
        }
        for (unsigned i = 0; i < NOFILE; i++)
            if (ep->watch[i].file == f) ep->watch[i].file = 0;
    }
}

long epoll_control(struct file *epfd, int op, int fd, struct file *f, uintptr_t arg) {
    if (!epfd || !f) return -EBADF;
    if (epfd->type != F_EPOLL || epfd == f) return -EINVAL;
    if (f->type == F_EPOLL || (f->type == F_NODE && !f->node->dev)) return -EPERM;
    struct watch *slot = 0, *existing = 0;
    for (unsigned i = 0; i < NOFILE; i++) {
        struct watch *w = &epfd->epoll->watch[i];
        if (!w->file) slot = w;
        if (w->file == f && w->fd == fd) existing = w;
    }
    if (op == 2) {
        if (!existing) return -ENOENT;
        existing->file = 0;
        return 0;
    }
    if (op != 1 && op != 3) return -EINVAL;
    if (op == 1 && existing) return -EEXIST;
    if (op == 3 && !existing) return -ENOENT;
    if (!uok(arg, sizeof(struct event))) return -EFAULT;
    if (existing) slot = existing;
    if (!slot) return -ENOSPC;
    *slot = (struct watch){ .file = f, .fd = fd };
    memcpy(&slot->event, (void *)arg, sizeof slot->event);
    return 0;
}

static uint32_t ready(struct watch *w) {
    uint32_t mask = 0;
    if ((w->event.mask & EPOLLIN) && file_readable(w->file)) mask |= EPOLLIN;
    if ((w->event.mask & EPOLLOUT) && file_writable(w->file)) mask |= EPOLLOUT;
    if ((w->file->type == F_SOCKET && sock_hangup(w->file)) ||
        pipe_hangup(w->file)) mask |= EPOLLHUP;
    if (!(w->event.mask & EPOLLET)) return mask;
    w->pending = (w->pending | (mask & ~w->previous)) & mask;
    w->previous = mask;
    return w->pending;
}

/* Observe edge transitions after system calls that consume or produce I/O. */
void epoll_refresh(void) {
    for (struct epoll *ep = instances; ep; ep = ep->next)
        for (unsigned i = 0; i < NOFILE; i++) {
            struct watch *w = &ep->watch[i];
            if (w->file && !w->disabled && (w->event.mask & EPOLLET)) ready(w);
        }
}

static int collect(struct epoll *ep, struct event *out, int max) {
    unsigned start = ep->cursor;
    int n = 0;
    for (unsigned i = 0; i < NOFILE && n < max; i++) {
        unsigned slot = (start + i) % NOFILE;
        struct watch *w = &ep->watch[slot];
        if (!w->file || w->disabled) continue;
        uint32_t mask = ready(w);
        if (!mask) continue;
        if (!out) return 1;
        struct event e = { .mask = mask, .data = w->event.data };
        memcpy(&out[n++], &e, sizeof e);
        w->pending = 0;
        w->disabled = !!(w->event.mask & EPOLLONESHOT);
        ep->cursor = (slot + 1) % NOFILE;
    }
    return n;
}

int epoll_readable(struct file *f) { return collect(f->epoll, 0, 1); }

long epoll_wait_events(struct file *f, uintptr_t out, int max, int ms, uintptr_t mask, size_t size) {
    if (!f) return -EBADF;
    if (f->type != F_EPOLL || max <= 0 || max > 0x7fffffff / (int)sizeof(struct event)) return -EINVAL;
    if (mask && size != sizeof(uint64_t)) return -EINVAL;
    if (mask && !uok(mask, size)) return -EFAULT;
    uint64_t saved = cur->sigmask;
    if (mask) cur->sigmask = *(uint64_t *)mask & ~SIG_UNMASKABLE;
    uint64_t end = ticks + ((uint64_t)(ms > 0 ? ms : 0) * HZ + 999) / 1000;
    file_dup(f);
    int n;
    do {
        if (!uwok(out, max * sizeof(struct event))) { n = -EFAULT; break; }
        n = collect(f->epoll, (struct event *)out, max);
        if (n || (ms >= 0 && ticks >= end)) break;
        if (proc_signal_pending()) { n = -EINTR; break; }
        sleep_on((void *)&ticks);
    } while (1);
    file_close(f);
    cur->sigmask = saved;
    return n;
}
