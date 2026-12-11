#include "kernel.h"
#include "net.h"
#include "socket.h"
#include "sysnum.h"

static void group_quiesce(void);

#define AT_FDCWD (-100)
#define AT_SYMLINK_NOFOLLOW 0x100
#define AT_REMOVEDIR 0x200
#define AT_EMPTY_PATH 0x1000
#define AT_SYMLINK_FOLLOW 0x400
#define STATX_SIZE 256

/* ---- membarrier ---- */
#define MEMBARRIER_CMD_QUERY                 0
#define MEMBARRIER_CMD_GLOBAL                (1 << 0)
#define MEMBARRIER_CMD_SHARED                MEMBARRIER_CMD_GLOBAL
#define MEMBARRIER_CMD_PRIVATE_EXPEDITED     (1 << 3)

/* ---- prctl ---- */
#define PR_SET_PDEATHSIG    1
#define PR_GET_PDEATHSIG    2
#define PR_GET_DUMPABLE     3
#define PR_SET_DUMPABLE     4
#define PR_SET_NAME        15
#define PR_GET_NAME        16
#define PR_GET_TIMERSLACK  29
#define PR_SET_TIMERSLACK  30
#define PR_SET_NO_NEW_PRIVS 38
#define PR_GET_NO_NEW_PRIVS 39

static uint64_t realtime_us = 1700000000ULL * 1000000;  /* fallback without a usable RTC */
static uint64_t realtime_ticks;
static int32_t timezone[2];
static char hostname[65];
static int hostname_set;

void clock_set_boot_epoch(uint64_t seconds) {
    if (seconds && seconds <= INT64_MAX / 1000000) {
        realtime_us = seconds * 1000000;
        realtime_ticks = ticks;
    }
}

static uint64_t clock_realtime_us(void) {
    return realtime_us + (ticks - realtime_ticks) * (1000000UL / HZ);
}

uint64_t clock_realtime_seconds(void) {
    return clock_realtime_us() / 1000000;
}

uint64_t clock_boot_seconds(void) {
    uint64_t elapsed = realtime_ticks * (1000000UL / HZ);
    return realtime_us > elapsed ? (realtime_us - elapsed) / 1000000 : 0;
}

static struct file *getfd(long fd) { return (fd < 0 || fd >= NOFILE) ? 0 : cur->ft->f[fd]; }
static int fd_install(struct file *f, int minfd, int cloexec) {
    for (int i = minfd; i < NOFILE; i++)
        if (!cur->ft->f[i]) { cur->ft->f[i] = f; cur->cloexec = (cur->cloexec & ~(1u << i)) | (cloexec ? 1u << i : 0); return i; }
    return -EMFILE;
}
static int upath(uintptr_t u, char *buf) { return ustrcpy(buf, u, PATH_MAX); }
static int upathat(long dirfd, uintptr_t up, char *path) {
    int r = upath(up, path);
    if (r || dirfd == AT_FDCWD || path[0] == '/' || !path[0]) return r;
    struct file *dir = getfd(dirfd);
    if (!dir) return -EBADF;
    if (dir->type != F_NODE || !S_ISDIR(dir->node->mode)) return -ENOTDIR;
    if (dir->node->unlinked || dir->node->covered) return -ENOENT;
    const char *base = dir->node->path;
    size_t len = strlen(base);
    size_t sep = len > 1;
    size_t tail = strlen(path) + 1;
    if (len + sep + tail > PATH_MAX) return -ENAMETOOLONG;
    memmove(path + len + sep, path, tail);
    memcpy(path, base, len);
    if (sep) path[len] = '/';
    return 0;
}
static struct proc *find_proc(int pid) {
    for (int i = 0; i < NPROC; i++) if (ptable[i].state != P_UNUSED && ptable[i].pid == pid) return &ptable[i];
    return 0;
}

static long sys_sched_getaffinity(int pid, unsigned len, uintptr_t buf) {
    unsigned long mask = 0;
    _Static_assert(MAX_CPUS <= sizeof mask * 8, "CPU affinity mask is too small");
    if (len < sizeof mask || len % sizeof mask) return -EINVAL;
    struct proc *p = pid ? find_proc(pid) : cur;
    if (!p || p->state == P_EMBRYO) return -ESRCH;
    if (!uwok(buf, sizeof mask)) return -EFAULT;
    for (int i = 0; i < MAX_CPUS; i++)
        if (cpus[i].online) mask |= 1UL << i;
    memcpy((void *)buf, &mask, sizeof mask);
    return sizeof mask;
}

/* ---- stat ---- */
static void put_stat(uintptr_t u, uint32_t mode, uint64_t size, uint64_t ino, uint32_t mtime) {
    uint8_t *b = (uint8_t *)u;
    memset(b, 0, STAT_SIZE);
    *(uint64_t *)(b + 8) = ino;
#ifdef ARCH_X86_64
    *(uint64_t *)(b + 16) = 1;            /* nlink */
    *(uint32_t *)(b + 24) = mode;
    *(uint64_t *)(b + 56) = 4096;         /* blksize */
#else
    *(uint32_t *)(b + 16) = mode;
    *(uint32_t *)(b + 20) = 1;
    *(uint32_t *)(b + 56) = 4096;
#endif
    *(uint64_t *)(b + 48) = size;
    *(uint64_t *)(b + 64) = (size + 511) / 512;
    *(uint64_t *)(b + 72) = *(uint64_t *)(b + 88) = *(uint64_t *)(b + 104) = mtime;
}
static long stat_file(struct file *f, uintptr_t ub) {
    if (!uwok(ub, STAT_SIZE)) return -EFAULT;
    if (f->type == F_SOCKET) { put_stat(ub, S_IFSOCK | 0666, 0, 1, clock_realtime_seconds()); return 0; }
    if (f->type != F_NODE) { put_stat(ub, S_IFIFO | 0600, 0, 1, clock_realtime_seconds()); return 0; }
    put_stat(ub, f->node->mode, f->node->size, f->node->ino, f->node->mtime);
    return 0;
}
static long stat_path(const char *path, int follow, uintptr_t ub) {
    char abs[PATH_MAX];
    int r = vfs_resolve(path, follow, abs);
    if (r) return r;
    struct node *n = node_find(abs);
    if (!n) return -ENOENT;
    if (!uwok(ub, STAT_SIZE)) return -EFAULT;
    put_stat(ub, n->mode, n->size, n->ino, n->mtime);
    return 0;
}

static long __attribute__((unused)) stat_path_u(uintptr_t up, int follow, uintptr_t ub) {
    char p[PATH_MAX];
    int r = upath(up, p);
    return r ? r : stat_path(p, follow, ub);
}

/* ---- io ---- */
/* File operations may sleep while another thread changes the user's mappings. */
static long user_io(struct file *f, uintptr_t buf, size_t n, int wr) {
    if (f->type == F_EVENTFD) {
        if (n < sizeof(uint64_t)) return -EINVAL;
        n = sizeof(uint64_t);
    }
    if (f->type == F_NODE && f->node->proc_kind) {
        int access = f->flags & O_ACCMODE;
        if ((f->flags & O_PATH) || (wr ? !access : access == 1)) return -EBADF;
        if (wr && f->node->proc_kind == PROCFS_TRIGGER && n > PAGE_SIZE) return -E2BIG;
    }
    if (!(wr ? uok(buf, n) : uwok(buf, n))) return -EFAULT;
    if (!n) return 0;
    size_t cap = n < PAGE_SIZE ? n : PAGE_SIZE;
    uint8_t *tmp = kmalloc(cap);
    if (!tmp) return -ENOMEM;
    size_t done = 0;
    long r = 0;
    while (done < n) {
        size_t chunk = n - done < cap ? n - done : cap;
        if (wr) {
            if (!uok(buf + done, chunk)) { r = -EFAULT; break; }
            memcpy(tmp, (const void *)(buf + done), chunk);
            r = file_write(f, tmp, chunk);
        } else {
            r = file_read(f, tmp, chunk);
            if (r > 0) {
                if (!uwok(buf + done, r)) { r = -EFAULT; break; }
                memcpy((void *)(buf + done), tmp, r);
            }
        }
        if (r <= 0) break;
        done += (size_t)r;
        if ((size_t)r < chunk || (!wr && (f->type != F_NODE || f->node->dev))) break;
    }
    kfree(tmp);
    return done ? (long)done : r;
}
/* ---- sendfile / mount / umount2 / rseq ---- */

/* sendfile(out, in, *offset, count).  With an offset the input's file position is left alone and
 * *offset is advanced; without one the position advances as read(2) would.  Data moves through a
 * page-sized kernel buffer.  On a short write the input position reflects only what was written. */
static long sys_sendfile(long out_fd, long in_fd, uintptr_t uoff, size_t count) {
    struct file *in = getfd(in_fd), *out = getfd(out_fd);
    if (!in || !out) return -EBADF;
    if (in->type != F_NODE || S_ISDIR(in->node->mode)) return -EINVAL;   /* input must be a regular file */
    if (out->type == F_NODE && out->node->proc_kind == PROCFS_TRIGGER) return -EINVAL;
    uint64_t start = 0;
    if (uoff) {
        if (!uwok(uoff, sizeof start)) return -EFAULT;
        memcpy(&start, (const void *)uoff, sizeof start);
        if ((int64_t)start < 0) return -EINVAL;
    }
    uint8_t *tmp = kmalloc(PAGE_SIZE);
    if (!tmp) return -ENOMEM;
    size_t saved = in->off;
    if (uoff) in->off = (size_t)start;
    file_dup(in); file_dup(out);
    size_t done = 0;
    long err = 0;
    while (done < count) {
        size_t chunk = count - done < PAGE_SIZE ? count - done : PAGE_SIZE;
        ssize_t r = file_read(in, tmp, chunk);
        if (r <= 0) { if (r < 0) err = r; break; }
        ssize_t w = 0;
        while (w < r) {
            ssize_t k = file_write(out, tmp + w, (size_t)(r - w));
            if (k <= 0) { err = k < 0 ? k : -EIO; break; }
            w += k;
        }
        done += (size_t)w;
        if (w < r) break;
    }
    if (uoff) {
        uint64_t next = start + done;
        memcpy((void *)uoff, &next, sizeof next);
        in->off = saved;
    } else {
        in->off = saved + done;
    }
    file_close(in); file_close(out);
    kfree(tmp);
    if (done) return (long)done;
    return err;
}

static long sys_mount(uintptr_t usrc, uintptr_t utgt, uintptr_t ufstype,
                      unsigned long flags, uintptr_t udata) {
    char tgt[PATH_MAX], abs[PATH_MAX], source[PATH_MAX], fst[32], data[256] = "";
    int r = upath(utgt, tgt);
    if (r) return r;
    if ((flags & 0xffff0000UL) == 0xc0ed0000UL) flags &= 0xffffUL;
    if (flags & (4096UL | 8192UL | 16384UL | (15UL << 17)))
        return -EOPNOTSUPP; /* bind, move and propagation */
    if ((r = ustrcpy(fst, ufstype, sizeof fst))) return r;
    if (usrc) {
        if ((r = upath(usrc, source))) return r;
    } else {
        strlcpy(source, fst, sizeof source);
    }
    if (udata && (r = ustrcpy(data, udata, sizeof data))) return r;
    if ((r = vfs_resolve(tgt, 1, abs))) return r;
    return vfs_mount_pseudo(abs, fst, source, flags, data);
}
static long sys_umount2(uintptr_t utgt, int flags) {
    char tgt[PATH_MAX], abs[PATH_MAX];
    int r = upath(utgt, tgt);
    if (r) return r;
    r = vfs_resolve(tgt, !(flags & 8), abs);
    if (r) return r;
    if (!node_find(abs)) return -ENOENT;
    return vfs_unmount_pseudo(abs, flags);
}

/* rseq(2).  Registration stores the thread's area; the scheduler publishes the CPU id into it
 * (rseq_publish).  Restartable critical sections (rseq_cs) are not aborted on preemption yet, so
 * code that depends on that restart guarantee must not rely on this interface. */
#define RSEQ_FLAG_UNREGISTER 1u
#define RSEQ_MIN_LEN 32u
static long sys_rseq(uintptr_t area, uint32_t len, unsigned flags, uint32_t sig) {
    if (flags & ~RSEQ_FLAG_UNREGISTER) return -EINVAL;
    if (flags & RSEQ_FLAG_UNREGISTER) {
        if (!cur->rseq_area || area != cur->rseq_area || len != cur->rseq_len || sig != cur->rseq_sig)
            return -EINVAL;
        uint32_t v[2] = { 0, (uint32_t)-1 };               /* cpu_id = RSEQ_CPU_ID_UNINITIALIZED */
        memcpy((void *)area, v, sizeof v);
        cur->rseq_area = 0; cur->rseq_len = 0; cur->rseq_sig = 0;
        return 0;
    }
    if (cur->rseq_area) return -EBUSY;
    if (len < RSEQ_MIN_LEN || (area & (RSEQ_MIN_LEN - 1))) return -EINVAL;
    if (!uwok(area, len)) return -EFAULT;
    cur->rseq_area = area; cur->rseq_len = len; cur->rseq_sig = sig;
    rseq_publish(cur, this_cpu()->id);
    return 0;
}

static long sys_io(long fd, uintptr_t buf, size_t n, int wr) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    file_dup(f);
    long r = user_io(f, buf, n, wr);
    file_close(f);
    return r;
}
struct iovec { uintptr_t base; size_t len; };
static long sys_iov(long fd, uintptr_t uiov, long cnt, int wr) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    if (cnt < 0 || cnt > 1024 || !uok(uiov, cnt * sizeof(struct iovec))) return -EINVAL;
    if (!cnt) return 0;
    struct iovec *v = kmalloc(cnt * sizeof *v);
    if (!v) return -ENOMEM;
    memcpy(v, (const void *)uiov, cnt * sizeof *v);
    file_dup(f);
    long tot = 0;
    for (long i = 0; i < cnt; i++) {
        long r = user_io(f, v[i].base, v[i].len, wr);
        if (r < 0) { if (!tot) tot = r; break; }
        tot += r;
        if ((size_t)r < v[i].len) break;
    }
    file_close(f);
    kfree(v);
    return tot;
}
static long sys_lseek(long fd, long off, int whence) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    if (f->flags & O_PATH) return -EBADF;
    if (f->type != F_NODE || (f->node->dev && f->node->dev != DEV_FB)) return -ESPIPE;
    if (f->node->proc_kind == PROCFS_TRIGGER) return -ESPIPE;
    if (f->node->proc_kind && !S_ISDIR(f->node->mode) && whence == 2) return -EINVAL;
    long base = whence == 0 ? 0 : whence == 1 ? (long)f->off : whence == 2 ? (long)f->node->size : -1;
    if (base < 0 || off < -base || off > __LONG_MAX__ - base) return -EINVAL;
    f->off = base + off;
    if (!f->off && f->proc_data) {
        kfree(f->proc_data);
        f->proc_data = 0;
        f->proc_size = 0;
    }
    return f->off;
}
static long sys_openat(long dirfd, uintptr_t upathp, int flags, int mode) {
    char p[PATH_MAX]; struct file *f;
    int r = upathat(dirfd, upathp, p);
    if (r) return r;
    if ((r = vfs_open(p, flags, mode, &f))) return r;
    r = fd_install(f, 0, flags & O_CLOEXEC);
    if (r < 0) file_close(f);
    return r;
}
static long sys_close(long fd) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    cur->ft->f[fd] = 0;
    cur->cloexec &= ~(1u << fd);
    return file_close(f);
}
static long sys_dup2(long o, long n, int cloexec) {
    struct file *f = getfd(o);
    if (!f) return -EBADF;
    if (n < 0 || n >= NOFILE) return -EBADF;
    if (o == n) return n;
    if (cur->ft->f[n]) file_close(cur->ft->f[n]);
    cur->ft->f[n] = file_dup(f);
    cur->cloexec = (cur->cloexec & ~(1u << n)) | (cloexec ? 1u << n : 0);
    return n;
}
static long sys_fcntl(long fd, int cmd, long arg) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    switch (cmd) {
    case 0: case 1030: {
        if (arg < 0 || arg >= NOFILE) return -EINVAL;
        int r = fd_install(file_dup(f), arg, cmd == 1030);
        if (r < 0) file_close(f);
        return r; }
    case 1: return cur->cloexec >> fd & 1;
    case 2: cur->cloexec = (cur->cloexec & ~(1u << fd)) | (arg & 1 ? 1u << fd : 0); return 0;
    case 3: return f->flags;
    case 4: f->flags = (f->flags & ~O_NONBLOCK & ~O_APPEND) | (arg & (O_NONBLOCK | O_APPEND)); return 0;
    }
    return -EINVAL;
}
static long sys_pipe2(uintptr_t ufds, int flags) {
    struct file *r, *w;
    if (!uwok(ufds, 8)) return -EFAULT;
    int e = pipe_create(&r, &w);
    if (e) return e;
    int a = fd_install(r, 0, flags & O_CLOEXEC), b = a < 0 ? -1 : fd_install(w, 0, flags & O_CLOEXEC);
    if (a < 0 || b < 0) {
        if (a >= 0) cur->ft->f[a] = 0;
        file_close(r); file_close(w);
        return -EMFILE;
    }
    ((int *)ufds)[0] = a; ((int *)ufds)[1] = b;
    return 0;
}
static long sys_eventfd(unsigned int initial, int flags) {
    if (flags & ~(1 | O_NONBLOCK | O_CLOEXEC)) return -EINVAL;
    struct file *f = kmalloc(sizeof *f);
    if (!f) return -ENOMEM;
    memset(f, 0, sizeof *f);
    f->type = F_EVENTFD;
    f->refs = 1;
    f->flags = 2 | (flags & O_NONBLOCK); /* O_RDWR */
    f->eventfd_count = initial;
    f->eventfd_semaphore = !!(flags & 1);
    int fd = fd_install(f, 0, flags & O_CLOEXEC);
    if (fd < 0) file_close(f);
    return fd;
}
static long sys_ioctl(long fd, unsigned long cmd, uintptr_t arg) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    if (f->type == F_SOCKET) {
        file_dup(f);
        long r = sock_ioctl(f, cmd, arg);
        file_close(f);
        return r;
    }
    if (f->type == F_NODE && f->node->dev == DEV_PTMX) return pty_master_ioctl(f, cmd, arg);
    if (f->type == F_NODE && f->node->dev == DEV_TTY) {
        int m = f->pty_minor ? f->pty_minor : tty_resolve(f->node->minor);
        return m < 0 ? m : tty_ioctl(m, cmd, arg);
    }
    if (f->type == F_NODE && f->node->dev == DEV_FB) return fb_ioctl(cmd, arg);
    return -ENOTTY;
}

/* read-only trees (FAT volumes): namespace changes under a read-only directory fail with EROFS */
static int ro_parent(const char *abs) {
    char par[PATH_MAX];
    strlcpy(par, abs, sizeof par);
    char *s = strrchr(par, '/');
    if (!s) return 0;
    if (s == par) par[1] = 0; else *s = 0;
    struct node *p = node_find(par);
    return p && vfs_readonly(p);
}

/* ---- namespace ---- */
static long sys_getcwd(uintptr_t buf, size_t size) {
    size_t l = strlen(cur->cwd) + 1;
    if (l > size) return -ERANGE;
    if (!uwok(buf, l)) return -EFAULT;
    memcpy((void *)buf, cur->cwd, l);
    return l;
}

static long change_directory(struct node *n) {
    if (!n || n->covered || n->unlinked) return -ENOENT;
    if (!S_ISDIR(n->mode)) return -ENOTDIR;
    strlcpy(cur->cwd, n->path, sizeof cur->cwd);
    return 0;
}

static long sys_chdir(uintptr_t up) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upath(up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 1, abs))) return r;
    return change_directory(node_find(abs));
}
static long sys_access(long dirfd, uintptr_t up, int mode) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 1, abs))) return r;
    struct node *n = node_find(abs);
    if (!n) return -ENOENT;
    return n->proc_kind ? vfs_proc_access(n, mode) : 0;
}
static long sys_readlink(long dirfd, uintptr_t up, uintptr_t buf, size_t sz) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 0, abs))) return r;
    struct node *n = node_find(abs);
    if (!n) return -ENOENT;
    if (!sz) return -EINVAL;
    char target[PATH_MAX];
    r = vfs_readlink(n, target);
    if (r < 0) return r;
    size_t l = (size_t)r < sz ? (size_t)r : sz;
    if (!uwok(buf, l)) return -EFAULT;
    memcpy((void *)buf, target, l);
    return l;
}
static long sys_mkdir(long dirfd, uintptr_t up, int mode) {
    char p[PATH_MAX], abs[PATH_MAX], par[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 0, abs))) return r;
    if (node_find(abs)) return -EEXIST;
    strlcpy(par, abs, sizeof par);
    char *s = strrchr(par, '/'); if (s == par) par[1] = 0; else *s = 0;
    struct node *pn = node_find(par);
    if (!pn || !S_ISDIR(pn->mode)) return -ENOENT;
    if (ro_parent(abs)) return -EROFS;
    struct node *n = node_create(abs, S_IFDIR | (mode & ~cur->umask & 0777));
    if (!n) return -ENOMEM;
    persist_node_created(n);
    return 0;
}

static long sys_mknodat(long dirfd, uintptr_t up, uint32_t mode, uint32_t device) {
    char path[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, path);
    if (r) return r;
    if ((r = vfs_resolve(path, 0, abs))) return r;
    if (path[strlen(path) - 1] == '/') return -ENOTDIR;
    if (ro_parent(abs)) return -EROFS;
    return vfs_mknod(abs, mode & ~cur->umask, device);
}
static long sys_unlink(long dirfd, uintptr_t up, int rmdir) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 0, abs))) return r;
    struct node *n = node_find(abs);
    if (!n || !strcmp(abs, "/")) return n ? -EPERM : -ENOENT;
    if (vfs_is_mountpoint(n)) return -EBUSY;
    if (vfs_readonly(n) || ro_parent(abs)) return -EROFS;
    if (S_ISDIR(n->mode)) {
        if (!rmdir) return -EISDIR;
        if (!node_is_empty_dir(n)) return -ENOTEMPTY;
    } else if (rmdir) return -ENOTDIR;
    int persistent = !n->mount;
    if ((r = node_unlink(n))) return r;
    if (persistent) persist_deleted(abs);
    return 0;
}
static long sys_rename(long fromfd, uintptr_t a, long tofd, uintptr_t b) {
    char p[PATH_MAX], q[PATH_MAX], x[PATH_MAX], y[PATH_MAX];
    int r;
    if ((r = upathat(fromfd, a, p)) || (r = upathat(tofd, b, q))) return r;
    if ((r = vfs_resolve(p, 0, x)) || (r = vfs_resolve(q, 0, y))) return r;
    struct node *src = node_find(x);
    size_t qlen = strlen(q);
    if (qlen && q[qlen - 1] == '/' && !node_find(y) &&
        (!src || !S_ISDIR(src->mode))) return -ENOENT;
    if ((src && vfs_readonly(src)) || ro_parent(x) || ro_parent(y)) return -EROFS;
    return vfs_rename(x, y);
}
static long sys_symlink(uintptr_t target, long dirfd, uintptr_t linkp) {
    char t[PATH_MAX], p[PATH_MAX], abs[PATH_MAX];
    int r;
    if ((r = upath(target, t)) || (r = upathat(dirfd, linkp, p))) return r;
    if ((r = vfs_resolve(p, 0, abs))) return r;
    size_t plen = strlen(p);
    if (plen && p[plen - 1] == '/' && !node_find(abs)) return -ENOENT;
    if (ro_parent(abs)) return -EROFS;
    return vfs_symlink(t, abs);
}
static long chmod_node(struct node *n, int mode) {
    if (vfs_readonly(n)) return -EROFS;
    n->mode = (n->mode & S_IFMT) | (mode & 07777);
    persist_chmod(n);
    return 0;
}

static long sys_chmod(long dirfd, uintptr_t up, int mode) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 1, abs))) return r;
    struct node *n = node_find(abs);
    if (!n) return -ENOENT;
    return chmod_node(n, mode);
}

static long sys_fsync(long fd) {
    struct file *f = getfd(fd);
    if (!f) return -EBADF;
    if (f->type == F_NODE && f->node && !f->node->unlinked) return persist_flush(f->node);
    return 0;
}

/* ---- memory ---- */
static long sys_brk(uintptr_t addr) {
    struct mm *m = cur->mm;
    if (!addr || addr < m->brk_start || addr >= MMAP_BASE) return m->brk_end;
    uintptr_t oe = (m->brk_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1), ne = (addr + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    if (ne > oe) { if (mm_map(m, oe, ne - oe)) return m->brk_end; }
    else if (ne < oe && mm_unmap(m, ne, oe - ne)) return m->brk_end;
    m->brk_end = addr;
    return addr;
}
static long sys_mmap(uintptr_t addr, size_t len, int prot, int flags, long fd, long off) {
    struct mm *m = cur->mm;
    if (!len || len > USER_TOP || (prot & ~(VM_READ | VM_WRITE | VM_EXEC))) return -EINVAL;
    if ((prot & (VM_WRITE | VM_EXEC)) == (VM_WRITE | VM_EXEC)) return -EACCES;
    len = (len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    struct file *f = 0;
    if (!(flags & 0x20)) {
        f = getfd(fd);
        if (!f || f->type != F_NODE || (f->flags & O_PATH)) return -EBADF;
        if (f->node->proc_kind) return -ENODEV;
        if (off < 0 || (off & (PAGE_SIZE - 1))) return -EINVAL;
    }
    int noexec = f && vfs_noexec(f->node);
    if ((prot & VM_EXEC) && noexec) return -EACCES;
    int is_fb = f && f->node->dev == DEV_FB;
    int fb_writable = 0;
    uintptr_t fb_phys = 0;
    if (is_fb) {
        if (prot & VM_EXEC) return -EACCES;
        struct fb_device *d = fb_primary();
        if (!d) return -ENODEV;
        /* The open framebuffer authorizes only whole pages inside its pixel buffer. */
        int access = f->flags & O_ACCMODE;
        fb_writable = access == 2; /* O_RDWR */
        if ((!fb_writable && access != 0) || ((prot & VM_WRITE) && !fb_writable))
            return -EACCES;
        uint64_t size = d->info.size;
        if ((uint64_t)off > size || len > size - (uint64_t)off) return -EINVAL;
        fb_phys = d->info.phys + off;
        if (fb_phys < d->info.phys || (fb_phys & (PAGE_SIZE - 1))) return -EINVAL;
    }
    struct node *source = f && !is_fb ? f->node : 0;
    if (source && node_data_get(source)) return -EIO;
    long result;
    if (flags & 0x10) {
        uintptr_t stack_base = USER_STACK_TOP - STACK_SIZE;
        result = -EINVAL;
        if ((addr & (PAGE_SIZE - 1)) || addr < PAGE_SIZE ||
            addr >= USER_TOP || len > USER_TOP - addr ||
            (addr < stack_base && addr + len > stack_base - PAGE_SIZE))
            goto out;
        result = mm_unmap(m, addr, len);
        if (result) goto out;
    } else {
        uintptr_t limit = USER_STACK_TOP - STACK_SIZE * 8;
        addr = m->mmap_next;
        for (;;) {
            if (addr >= limit || len > limit - addr) {
                result = -ENOMEM;
                goto out;
            }
            uintptr_t next = addr;
            for (int i = 0; i < m->nvma; i++) {
                const struct vma *v = &m->vma[i];
                if (v->start < addr + len && v->end > next) next = v->end;
            }
            if (next == addr) break;
            addr = next;
        }
    }
    int r;
    if (is_fb) r = mm_map_fb(m, addr, len, fb_phys, prot, fb_writable);
    else if (!f && (flags & 3) == 1) r = mm_map_anon(m, addr, len, prot, ANON_SHARED);
    else if (!f && (flags & 3) == 2) r = mm_map_anon(m, addr, len, prot, ANON_PRIVATE);
    else if (noexec) r = mm_map_noexec(m, addr, len, prot);
    else r = mm_map_prot(m, addr, len, prot);
    result = r;
    if (r) goto out;
    if (source && (size_t)off < source->size) {
        size_t n = source->size - off; if (n > len) n = len;
        result = mm_load_bytes(m, addr, source->data + off, n);
        if (result) { mm_unmap(m, addr, len); goto out; }
    }
    if (!(flags & 0x10)) m->mmap_next = addr + len;
    result = addr;
out:
    if (source) node_data_put(source);
    return result;
}

/* Reuse released mmap space instead of exhausting the monotonically growing hint. */
static long sys_munmap(uintptr_t addr, size_t len) {
    struct mm *m = cur->mm;
    int r = mm_unmap(m, addr, len);
    if (!r && addr >= MMAP_BASE && addr < m->mmap_next)
        m->mmap_next = addr;
    return r;
}

/* MADV_DONTNEED resets private anonymous contents; pages remain resident. */
static long sys_madvise(uintptr_t addr, size_t len, int advice) {
    struct mm *m = cur->mm;
    if ((addr & (PAGE_SIZE - 1)) || addr >= USER_TOP || len > USER_TOP - addr)
        return -EINVAL;
    if (advice < 0 || advice > 4) return -EINVAL;
    if (!len) return 0;
    uintptr_t end = (addr + len + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    for (uintptr_t a = addr; a < end; a += PAGE_SIZE) {
        const struct vma *v = 0;
        for (int i = 0; i < m->nvma; i++)
            if (m->vma[i].start <= a && a < m->vma[i].end) { v = &m->vma[i]; break; }
        if (!v || !arch_translate(m->root, a)) return -ENOMEM;
        if (advice == 4 && (v->dev != VMA_RAM || v->anon != ANON_PRIVATE))
            return -EOPNOTSUPP;
    }
    if (advice == 4) {
        for (uintptr_t a = addr; a < end; a += PAGE_SIZE) {
            uintptr_t pa = arch_translate(m->root, a);
            memset(P2V(pa), 0, PAGE_SIZE);
            if (arch_page_prot(m->root, a) & VM_EXEC)
                arch_sync_icache(P2V(pa), PAGE_SIZE);
        }
    }
    /* NORMAL, RANDOM, SEQUENTIAL and WILLNEED are optional access hints. */
    return 0;
}

static long sys_mremap(uintptr_t addr, size_t old, size_t size, unsigned long flags) {
    struct mm *m = cur->mm;
    if ((flags & ~1ul) || (addr & (PAGE_SIZE - 1)) || addr >= USER_TOP ||
        !old || old > USER_TOP - addr || !size || size > USER_TOP) return -EINVAL;
    old = (old + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    size = (size + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    int i;
    for (i = 0; i < m->nvma; i++) {
        struct vma *v = &m->vma[i];
        if (v->anon == ANON_PRIVATE && v->start <= addr && addr + old <= v->end) break;
    }
    if (i == m->nvma) return -EFAULT;
    if (size == old) return addr;
    if (size < old) {
        int r = sys_munmap(addr + size, old - size);
        return r ? (long)r : (long)addr;
    }
    int prot = arch_page_prot(m->root, addr);
    for (size_t off = PAGE_SIZE; off < old; off += PAGE_SIZE)
        if (arch_page_prot(m->root, addr + off) != prot) return -EFAULT;
    uintptr_t limit = USER_STACK_TOP - STACK_SIZE * 8;
    if (addr <= limit && size <= limit - addr &&
        !mm_map_anon(m, addr + old, size - old, prot, ANON_PRIVATE)) {
        if (m->mmap_next == addr + old) m->mmap_next = addr + size;
        return addr;
    }
    if (!(flags & 1)) return -ENOMEM;
    long dst = sys_mmap(0, size, prot, 0x22, -1, 0);
    if (dst < 0) return dst;
    for (size_t off = 0; off < old; off += PAGE_SIZE)
        mm_load_bytes(m, dst + off, P2V(arch_translate(m->root, addr + off)), PAGE_SIZE);
    int r = sys_munmap(addr, old);
    if (r) { mm_unmap(m, dst, size); return r; }
    return dst;
}

/* ---- processes ---- */
/* Length of a user string (without the NUL), up to max-1 bytes. */
static int ustr_len(uintptr_t usrc, size_t max, size_t *out) {
    for (size_t i = 0; i < max; i++) {
        if ((i == 0 || ((usrc + i) & (PAGE_SIZE - 1)) == 0) && !uok(usrc + i, 1)) return -EFAULT;
        if (!*(char *)(usrc + i)) { *out = i; return 0; }
    }
    return -ENAMETOOLONG;
}
static long copy_strv(uintptr_t uv, char ***out) {
    char **v = kmalloc(257 * sizeof(char *));
    int n = 0;
    if (!v) return -ENOMEM;
    memset(v, 0, 257 * sizeof(char *));
    while (uv) {
        if (!uok(uv, sizeof(uintptr_t))) { n = -EFAULT; break; }
        uintptr_t s = ((uintptr_t *)uv)[0];
        if (!s) break;
        if (n >= 256) { n = -ENAMETOOLONG; break; }
        /* Allocate each string at its own size: a fixed 4 KiB per argument or variable exhausts the
         * heap on small machines (the tiny profile has 160 KiB of heap). */
        size_t len;
        int r = ustr_len(s, 4096, &len);
        if (r) { n = r; break; }
        char *tmp = kmalloc(len + 1);
        if (!tmp) { n = -ENOMEM; break; }
        r = ustrcpy(tmp, s, len + 1);
        if (r) { kfree(tmp); n = r; break; }
        v[n++] = tmp;
        uv += sizeof(uintptr_t);
    }
    if (n < 0) { for (int i = 0; v[i]; i++) kfree(v[i]); kfree(v); return n; }
    *out = v;
    return n;
}
static void free_strv(char **v) { if (!v) return; for (int i = 0; v[i]; i++) kfree(v[i]); kfree(v); }
static long sys_execve(struct trapframe *tf, uintptr_t upathp, uintptr_t uargv, uintptr_t uenvp) {
    char p[PATH_MAX]; char **argv = 0, **envp = 0;
    int r = upath(upathp, p);
    if (r) return r;
    if ((r = copy_strv(uargv, &argv)) < 0) return r;
    if ((r = copy_strv(uenvp, &envp)) < 0) { free_strv(argv); return r; }
    group_quiesce();
    r = proc_exec(cur, p, argv, envp, tf);
    if (!r) { cur->rseq_area = 0; cur->rseq_len = cur->rseq_sig = 0; }   /* exec unregisters rseq */
    free_strv(argv); free_strv(envp);
    return r;
}
static long sys_clone(struct trapframe *tf, unsigned long flags, uintptr_t stack, uintptr_t ptid, uintptr_t tls, uintptr_t ctid) {
    /* musl uses this combination for posix_spawn, with its own child stack. */
    if (flags == (0x100 | 0x4000 | 17))     /* CLONE_VM | CLONE_VFORK | SIGCHLD */
        return proc_vfork(tf, stack);
    if (flags & 0x100) {                              /* CLONE_VM: a thread (CLONE_THREAD) or vfork-style sharing */
        if (!(flags & 0x10000)) return -ENOSYS;       /* bare CLONE_VM (vfork-style) not supported */
        int tid = proc_thread(tf, flags, stack, tls, ctid);
        if (tid < 0) return tid;
        if ((flags & 0x100000) && uwok(ptid, 4)) *(int *)ptid = tid;       /* CLONE_PARENT_SETTID */
        return tid;
    }
    int pid = proc_fork(tf);
    if (pid < 0) return pid;
    struct proc *c = find_proc(pid);
    if (stack) TF_SP(c->tf) = stack;
    if ((flags & 0x100000) && uwok(ptid, 4)) *(int *)ptid = pid;
    if (flags & 0x1000000) mm_copyout(c->mm, ctid, &pid, 4);
    return pid;
}

/* execve replaces the address space, so the other threads of the group must be gone first.  They are
 * killed and this thread yields until they have exited (they leave at their next kernel boundary). */
static void group_quiesce(void) {
    for (;;) {
        int others = 0;
        for (int i = 0; i < NPROC; i++) {
            struct proc *q = &ptable[i];
            if (q == cur || q->tgid != cur->tgid || q->state == P_UNUSED || q->state == P_ZOMBIE || q->state == P_EMBRYO) continue;
            others = 1;
            if (!q->killed) proc_signal(q, 9);
        }
        if (!others) break;
        yield();
    }
    if (cur->is_thread) {                             /* the exec'ing thread becomes the group leader */
        cur->is_thread = 0;
        cur->tgid = cur->pid;
    }
}

/* futex(uaddr, op, val, timeout): FUTEX_WAIT sleeps while *uaddr == val; FUTEX_WAKE wakes waiters. */
static long sys_futex(uintptr_t uaddr, int op, uint32_t val, uintptr_t timeout) {
    op &= ~128;                                       /* FUTEX_PRIVATE_FLAG: same behaviour here */
    if (uaddr & 3) return -EINVAL;
    if (!uok(uaddr, 4)) return -EFAULT;
    if (op == 0 || op == 9) {                         /* FUTEX_WAIT, FUTEX_WAIT_BITSET */
        uint64_t deadline = 0;
        if (timeout) {
            if (!uok(timeout, 16)) return -EFAULT;
            uint64_t ms = ((uint64_t *)timeout)[0] * 1000 + ((uint64_t *)timeout)[1] / 1000000;
            deadline = ticks + ms * HZ / 1000 + 1;
        }
        void *key = futex_key(cur->mm, uaddr);
        cur->futex_woken = 0;
        for (;;) {
            if (!uok(uaddr, 4)) return -EFAULT;
            if (*(volatile uint32_t *)uaddr != val) return -EAGAIN;
            if (proc_signal_pending()) return -EINTR;
            if (timeout && ticks >= deadline) return -ETIMEDOUT;
            cur->futex_deadline = timeout ? deadline : 0;
            sleep_on(key);
            cur->futex_deadline = 0;
            if (cur->futex_woken) { cur->futex_woken = 0; return 0; }
        }
    }
    if (op == 1 || op == 10)                          /* FUTEX_WAKE, FUTEX_WAKE_BITSET */
        return futex_wake_key(futex_key(cur->mm, uaddr), (int)val > 0 ? (int)val : 0);
    return -ENOSYS;
}
static long sys_sigaction(int sig, uintptr_t act, uintptr_t oact, size_t mask_size) {
    struct signal_action action;
    if (sig <= 0 || sig > 64 || (act && (SIG_UNMASKABLE & SIG_BIT(sig))) ||
        mask_size != sizeof action.mask) return -EINVAL;
    if (oact && !uwok(oact, sizeof action)) return -EFAULT;
    if (act) {
        if (!uok(act, sizeof action)) return -EFAULT;
        memcpy(&action, (const void *)act, sizeof action);
        action.mask &= ~SIG_UNMASKABLE;
        if (action.handler > 1 &&
            (!(action.flags & SA_RESTORER) || !action.restorer ||
             (action.flags & (SA_SIGINFO | SA_ONSTACK))))
            return -EOPNOTSUPP;
    }
    if (oact) memcpy((void *)oact, &cur->sigactions[sig], sizeof action);
    if (act) {
        cur->sigactions[sig] = action;
        if (action.handler == 1 || (sig == 17 && !action.handler))
            cur->sigpending &= ~SIG_BIT(sig);
    }
    return 0;
}

static int supported_id(uint32_t id) {
    return id == 0 || id == (uint32_t)-1;
}

static long sys_sigsuspend(uintptr_t set, size_t size) {
    if (size != sizeof cur->sigmask) return -EINVAL;
    if (!uok(set, size)) return -EFAULT;
    cur->suspend_saved_mask = cur->sigmask;
    cur->sigsuspended = 1;
    memcpy(&cur->sigmask, (const void *)set, size);
    cur->sigmask &= ~SIG_UNMASKABLE;
    while (!proc_signal_pending()) sleep_on((void *)&ticks);
    return -EINTR;
}

static long sys_sigprocmask(int how, uintptr_t set, uintptr_t old, size_t size) {
    uint64_t mask, previous = cur->sigmask;
    if (size != sizeof mask) return -EINVAL;
    if (old && !uwok(old, sizeof previous)) return -EFAULT;
    if (set) {
        if (!uok(set, sizeof mask)) return -EFAULT;
        memcpy(&mask, (const void *)set, sizeof mask);
        mask &= ~SIG_UNMASKABLE;
        if (how == 0) cur->sigmask |= mask;       /* SIG_BLOCK */
        else if (how == 1) cur->sigmask &= ~mask; /* SIG_UNBLOCK */
        else if (how == 2) cur->sigmask = mask;   /* SIG_SETMASK */
        else return -EINVAL;
    }
    if (old) memcpy((void *)old, &previous, sizeof previous);
    return 0;
}

// Stub here: glibc aint starting if kernel is old af
const char *kernel_hostname(void) {
    return hostname_set ? hostname : cfg_get("system", "hostname", "chiffon");
}

static long sys_uname(uintptr_t u) {
    if (!uwok(u, 390)) return -EFAULT;

    char *b = (char *)u;
    memset(b, 0, 390);

    strlcpy(b, "Chiffon", 65);
    strlcpy(b + 65, kernel_hostname(), 65);

    strlcpy(b + 130, VERSION, 65);
    strlcpy(b + 130 + strlen(b + 130), "-", 65 - strlen(b + 130));
    strlcpy(b + 130 + strlen(b + 130), VERNAME,
            65 - strlen(b + 130));

    strlcpy(b + 195, "#1", 65);
    strlcpy(b + 260, ARCH_NAME, 65);

    return 0;
}

static long sys_sethostname(uintptr_t src, size_t len) {
    if (len >= sizeof hostname) return -EINVAL;
    if (len && !uok(src, len)) return -EFAULT;
    if (len) memcpy(hostname, (const void *)src, len);
    hostname[len] = 0;
    hostname_set = 1;
    return 0;
}

static long sys_syslog(int type, uintptr_t buf, int len) {
    switch (type) {
    case 0: case 1: return 0; /* close or open the log */
    case 3: case 4: {        /* read all, optionally clearing the user-visible log */
        if (len < 0) return -EINVAL;
        size_t count = console_log_read(0, 0, 0, 0);
        if (count > (size_t)len) count = len;
        if (count && !uwok(buf, count)) return -EFAULT;
        if (count) console_log_read((void *)buf, count, 0, 1);
        if (type == 4) console_log_clear();
        return count;
    }
    case 5: console_log_clear(); return 0;
    case 9: return console_log_read(0, 0, 0, 0);
    case 10: return KLOG_SIZE;
    default: return -EINVAL;
    }
}

struct timer_value { long sec, usec; };
struct real_timer { struct timer_value interval, value; };

static int timer_ticks(struct timer_value tv, uint64_t *out) {
    if (tv.sec < 0 || tv.usec < 0 || tv.usec >= 1000000 ||
        (uint64_t)tv.sec > (UINT64_MAX / 2) / HZ) return -EINVAL;
    *out = (uint64_t)tv.sec * HZ + (tv.usec * HZ + 999999) / 1000000;
    return 0;
}

static struct timer_value timer_remaining(uint64_t count) {
    return (struct timer_value){count / HZ, (count % HZ) * (1000000 / HZ)};
}

static long real_itimer(unsigned which, uintptr_t newval, uintptr_t oldval, int set) {
    if (which != 0) return -EINVAL;
    struct proc *p = find_proc(cur->tgid);
    if (!p) return -ESRCH;
    uint64_t interval = 0, value = 0;
    if (set && newval) {
        if (!uok(newval, sizeof(struct real_timer))) return -EFAULT;
        struct real_timer t = *(struct real_timer *)newval;
        if (timer_ticks(t.interval, &interval) || timer_ticks(t.value, &value)) return -EINVAL;
    }
    if (!set || oldval) {
        if (!uwok(oldval, sizeof(struct real_timer))) return -EFAULT;
        uint64_t now = ticks;
        *(struct real_timer *)oldval = (struct real_timer){
            timer_remaining(p->alarm_interval),
            timer_remaining(p->alarm_deadline > now ? p->alarm_deadline - now : 0)
        };
    }
    if (set) {
        p->alarm_deadline = value ? ticks + value : 0;
        p->alarm_interval = value ? interval : 0;
    }
    return 0;
}

static long sys_settimeofday(uintptr_t tv, uintptr_t tz) {
    int64_t time[2];
    int32_t new_timezone[2];
    if (tv) {
        if (!uok(tv, sizeof time)) return -EFAULT;
        memcpy(time, (const void *)tv, sizeof time);
        if (time[0] < 0 || time[1] < 0 || time[1] >= 1000000 ||
            time[0] > (INT64_MAX - time[1]) / 1000000) return -EINVAL;
    }
    if (tz) {
        if (!uok(tz, sizeof new_timezone)) return -EFAULT;
        memcpy(new_timezone, (const void *)tz, sizeof new_timezone);
        if (new_timezone[0] < -900 || new_timezone[0] > 900) return -EINVAL;
    }
    if (tv) {
        realtime_us = (uint64_t)time[0] * 1000000 + time[1];
        realtime_ticks = ticks;
    }
    if (tz) memcpy(timezone, new_timezone, sizeof timezone);
    return 0;
}

static long sys_clock_gettime(long clockid, uintptr_t u) {
    /* The tick-based clocks already have coarse resolution. */
    if (clockid == 5) clockid = 0;  /* CLOCK_REALTIME_COARSE */
    if (clockid == 6) clockid = 1;  /* CLOCK_MONOTONIC_COARSE */
    if (clockid != 0 && clockid != 1) return -EINVAL;
    if (!uwok(u, 16)) return -EFAULT;
    uint64_t us = clockid == 0 ? clock_realtime_us() : ticks * (1000000UL / HZ);
    uint64_t ts[2] = { us / 1000000, (us % 1000000) * 1000 };
    memcpy((void *)u, ts, sizeof ts);
    return 0;
}
static long sys_clock_getres(long clockid, uintptr_t u) {
    if (clockid != 0 && clockid != 1 && clockid != 5 && clockid != 6) return -EINVAL;
    if (u) {
        const int64_t resolution[2] = { 0, 1000000000L / HZ };
        if (!uwok(u, sizeof resolution)) return -EFAULT;
        memcpy((void *)u, resolution, sizeof resolution);
    }
    return 0;
}
static long sys_nanosleep(long clockid, long flags, uintptr_t req, uintptr_t rem) {
    if ((clockid != 0 && clockid != 1) || (flags != 0 && flags != 1)) return -EINVAL;
    if (!uok(req, 16)) return -EFAULT;
    int64_t ts[2];
    memcpy(ts, (const void *)req, sizeof ts);
    int64_t s = ts[0], ns = ts[1];
    if (s < 0 || ns < 0 || ns >= 1000000000L) return -EINVAL;
    if (flags && clockid == 0) {
        for (;;) {
            uint64_t us = clock_realtime_us(), seconds = us / 1000000;
            if ((uint64_t)s < seconds ||
                ((uint64_t)s == seconds && (uint64_t)ns <= (us % 1000000) * 1000)) return 0;
            if (proc_signal_pending()) return -EINTR;
            sleep_on((void *)&ticks);
        }
    }
    uint64_t max = ~(uint64_t)0;
    uint64_t fraction = ((uint64_t)ns * HZ + 999999999UL) / 1000000000UL;
    if ((uint64_t)s > (max - fraction) / HZ) return -EINVAL;
    uint64_t dl = (uint64_t)s * HZ + fraction;
    if (!flags) {
        uint64_t now = ticks;
        if (dl > max - now) return -EINVAL;
        dl += now;
    }
    while (ticks < dl) {
        if (proc_signal_pending()) {
            if (!flags && rem) {
                if (!uwok(rem, 16)) return -EFAULT;
                uint64_t now = ticks, left = now < dl ? dl - now : 0;
                uint64_t remaining[2] = { left / HZ, (left % HZ) * (1000000000UL / HZ) };
                memcpy((void *)rem, remaining, sizeof remaining);
            }
            return -EINTR;
        }
        sleep_on((void *)&ticks);
    }
    return 0;
}

/* ---- descriptor readiness ---- */
static long sys_select(int nfds, uintptr_t rd, uintptr_t wr, uintptr_t ex,
                       uintptr_t timeout, uint64_t units_per_second) {
    _Static_assert(NOFILE <= 64, "select requires a single-word descriptor table");
    if (nfds < 0) return -EINVAL;
    if (nfds > 64) nfds = 64;  /* Linux limits the scan to the allocated descriptor table. */
    uint64_t requested[3] = {0};
    uintptr_t sets[3] = {rd, wr, ex};
    for (int i = 0; nfds && i < 3; i++) {
        if (!sets[i]) continue;
        if (!uok(sets[i], sizeof requested[i]) || !uwok(sets[i], sizeof requested[i]))
            return -EFAULT;
        memcpy(&requested[i], (const void *)sets[i], sizeof requested[i]);
    }

    uint64_t start = ticks, duration = 0;
    int64_t ts[2] = {0};
    if (timeout) {
        if (!uok(timeout, sizeof ts) || !uwok(timeout, sizeof ts)) return -EFAULT;
        memcpy(ts, (const void *)timeout, sizeof ts);
        if (ts[0] < 0 || ts[1] < 0 || (uint64_t)ts[1] >= units_per_second) return -EINVAL;
        uint64_t fraction = ((uint64_t)ts[1] * HZ + units_per_second - 1) / units_per_second;
        if ((uint64_t)ts[0] > (UINT64_MAX - fraction) / HZ) return -EINVAL;
        duration = (uint64_t)ts[0] * HZ + fraction;
    }

    for (;;) {
        uint64_t result[3] = {0};
        long ready = 0;
        for (int fd = 0; fd < nfds; fd++) {
            uint64_t bit = 1ULL << fd;
            if (!((requested[0] | requested[1] | requested[2]) & bit)) continue;
            struct file *f = getfd(fd);
            if (!f) return -EBADF;
            if ((requested[0] & bit) && file_readable(f)) { result[0] |= bit; ready++; }
            if ((requested[1] & bit) && file_writable(f)) { result[1] |= bit; ready++; }
            /* Chiffon sockets do not implement out-of-band data. */
        }
        uint64_t elapsed = ticks - start;
        if (ready || (timeout && elapsed >= duration) || proc_signal_pending()) {
            if (timeout) {
                if (elapsed >= duration) {
                    ts[0] = ts[1] = 0;
                } else {
                    ts[0] -= (int64_t)(elapsed / HZ);
                    ts[1] -= (int64_t)((elapsed % HZ) * units_per_second / HZ);
                    if (ts[1] < 0) {
                        ts[0]--;
                        ts[1] += (int64_t)units_per_second;
                    }
                }
                if (!uwok(timeout, sizeof ts)) return -EFAULT;
                memcpy((void *)timeout, ts, sizeof ts);
            }
            if (!ready && proc_signal_pending()) return -EINTR;
            for (int i = 0; nfds && i < 3; i++) {
                if (!sets[i]) continue;
                if (!uwok(sets[i], sizeof result[i])) return -EFAULT;
                memcpy((void *)sets[i], &result[i], sizeof result[i]);
            }
            return ready;
        }
        sleep_on((void *)&ticks);
    }
}

static long do_poll(uintptr_t ufds, unsigned nfds, long tmo_ms) {
    if (nfds > NOFILE * 4) return -EINVAL;
    uint64_t dl = tmo_ms > 0 ? ticks + (tmo_ms * HZ + 999) / 1000 : 0;
    struct pfd { int fd; short ev, rev; } *p = (struct pfd *)ufds;
    for (;;) {
        if (!uwok(ufds, nfds * 8)) return -EFAULT;
        int ready = 0;
        for (unsigned i = 0; i < nfds; i++) {
            p[i].rev = 0;
            if (p[i].fd < 0) continue;
            struct file *f = getfd(p[i].fd);
            if (!f) p[i].rev = 0x20;
            else {
                if ((p[i].ev & 1) && file_readable(f)) p[i].rev |= 1;
                if ((p[i].ev & 4) && file_writable(f)) p[i].rev |= 4;
                if (f->type == F_SOCKET && sock_hangup(f)) p[i].rev |= 0x10;
            }
            if (p[i].rev) ready++;
        }
        if (ready || tmo_ms == 0) return ready;
        if (tmo_ms > 0 && ticks >= dl) return 0;
        if (proc_signal_pending()) return -EINTR;
        sleep_on((void *)&ticks);
    }
}

static long sys_flock(long fd, int operation) {
    struct file* f = getfd(fd);
    if (!f) return -EBADF;
    return 0;
}

static long sys_ftruncate(long fd, long length) {
    struct file* f = getfd(fd);
    if (!f) return -EBADF;
    if (length < 0) return -EINVAL;
    if (f->type != F_NODE) return -EINVAL;
    if (!(f->flags & O_ACCMODE)) return -EINVAL;
    return vfs_truncate(f->node, length);
}

static long sys_truncate(uintptr_t up, long length) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upath(up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 1, abs))) return r;
    struct node* n = node_find(abs);
    if (!n) return -ENOENT;
    if (vfs_readonly(n) || ro_parent(abs)) return -EROFS;
    if (length < 0) return -EINVAL;
    return vfs_truncate(n, length);
}

static long sys_link_common(const char* abs_o, const char* abs_n) {
    struct node* src = node_find(abs_o);
    if (!src) return -ENOENT;
    if (node_find(abs_n)) return -EEXIST;
    if (!vfs_same_mount(src, abs_n)) return -EXDEV;
    if (vfs_readonly(src) || ro_parent(abs_n)) return -EROFS;
    if (S_ISDIR(src->mode)) return -EPERM;
    struct node* n = node_create(abs_n, src->mode);
    if (!n) return -ENOMEM;
    int r = vfs_copy_contents(n, src);
    if (r) { node_unlink(n); return r; }
    persist_node_created(n);
    return 0;
}

static long sys_link(uintptr_t oldpath, uintptr_t newpath) {
    char o[PATH_MAX], n[PATH_MAX], abs_o[PATH_MAX], abs_n[PATH_MAX];
    int r;
    if ((r = upath(oldpath, o)) || (r = upath(newpath, n))) return r;
    if ((r = vfs_resolve(o, 1, abs_o)) || (r = vfs_resolve(n, 0, abs_n))) return r;
    return sys_link_common(abs_o, abs_n);
}

static long sys_linkat(long olddirfd, uintptr_t oldpath, long newdirfd, uintptr_t newpath, int flags) {
    char o[PATH_MAX], n[PATH_MAX], abs_o[PATH_MAX], abs_n[PATH_MAX];
    int r;
    if ((r = upathat(olddirfd, oldpath, o)) || (r = upathat(newdirfd, newpath, n))) return r;
    if ((r = vfs_resolve(o, flags & AT_SYMLINK_FOLLOW, abs_o)) ||
        (r = vfs_resolve(n, 0, abs_n))) return r;
    return sys_link_common(abs_o, abs_n);
}

static long sys_chown(uintptr_t up, uint32_t uid, uint32_t gid) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upath(up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 1, abs))) return r;
    struct node* n = node_find(abs);
    if (!n) return -ENOENT;
    if (vfs_readonly(n) || ro_parent(abs)) return -EROFS;
    return 0;
}

static long sys_lchown(uintptr_t up, uint32_t uid, uint32_t gid) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upath(up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 0, abs))) return r;
    struct node* n = node_find(abs);
    if (!n) return -ENOENT;
    if (vfs_readonly(n) || ro_parent(abs)) return -EROFS;
    return 0;
}

static long sys_fchown(long fd, uint32_t uid, uint32_t gid) {
    struct file* f = getfd(fd);
    if (!f) return -EBADF;
    if (f->type != F_NODE) return -EINVAL;
    if (vfs_readonly(f->node)) return -EROFS;
    return 0;
}

static long sys_fchownat(long dirfd, uintptr_t up, uint32_t uid, uint32_t gid, int flags) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, !(flags & AT_SYMLINK_NOFOLLOW), abs))) return r;
    struct node* n = node_find(abs);
    if (!n) return -ENOENT;
    if (vfs_readonly(n) || ro_parent(abs)) return -EROFS;
    return 0;
}

static long put_statfs(uintptr_t ub, struct node *n) {
    struct vfs_statfs info;
    _Static_assert(sizeof info == 120, "64-bit Linux statfs size");
    if (!uwok(ub, sizeof info)) return -EFAULT;
    vfs_statfs(n, &info);
    memcpy((void *)ub, &info, sizeof info);
    return 0;
}

static long sys_statfs(uintptr_t up, uintptr_t ub) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upath(up, p);
    if (r) return r;
    if ((r = vfs_resolve(p, 1, abs))) return r;
    struct node *n = node_find(abs);
    if (!n) return -ENOENT;
    return put_statfs(ub, n);
}

static long sys_fstatfs(long fd, uintptr_t ub) {
    struct file* f = getfd(fd);
    if (!f) return -EBADF;
    return put_statfs(ub, f->type == F_NODE ? f->node : 0);
}

static long sys_utimensat(long dirfd, uintptr_t up, uintptr_t utimes, int flags) {
    struct node *n;
    if (flags & ~(AT_SYMLINK_NOFOLLOW | AT_EMPTY_PATH)) return -EINVAL;
    char p[PATH_MAX], abs[PATH_MAX];
    int r;
    if (up && (r = upathat(dirfd, up, p))) return r;
    if (!up || (!p[0] && (flags & AT_EMPTY_PATH))) {
        struct file *f = getfd(dirfd);
        if (!f) return -EBADF;
        if (f->type != F_NODE) return -EINVAL;
        n = f->node;
    } else {
        if ((r = vfs_resolve(p, !(flags & AT_SYMLINK_NOFOLLOW), abs))) return r;
        n = node_find(abs);
        if (!n) return -ENOENT;
    }
    const int64_t now = 0x3fffffff, omit = 0x3ffffffe;
    uint64_t mtime = clock_realtime_seconds();
    if (utimes) {
        int64_t ts[4];
        if (!uok(utimes, sizeof ts)) return -EFAULT;
        memcpy(ts, (const void *)utimes, sizeof ts);
        for (int i = 1; i < 4; i += 2)
            if (ts[i] != now && ts[i] != omit && (ts[i] < 0 || ts[i] >= 1000000000))
                return -EINVAL;
        if (ts[3] == omit) return 0;
        if (ts[3] != now) mtime = ts[2];
    }
    if (vfs_readonly(n)) return -EROFS;
    n->mtime = mtime;
    persist_chmod(n);
    return 0;
}

static long sys_getgroups(int size, uintptr_t list) {
    if (size < 0) return -EINVAL;
    if (size > 0) {
        if (!uwok(list, 4)) return -EFAULT;
        *(uint32_t*)list = 0;
    }
    return 1;
}

static long sys_setgroups(int size, uintptr_t list) {
    if (size < 0 || size > 32) return -EINVAL;
    return 0;
}

static void put_statx(uintptr_t u, uint32_t mode, uint64_t size, uint64_t ino, uint32_t mtime) {
    uint8_t* b = (uint8_t*)u;
    memset(b, 0, STATX_SIZE);

    /* stx_mask: STATX_BASIC_STATS (type, mode, nlink, uid, gid, rdev, size, blocks, atime, mtime, ctime) */
    *(uint32_t*)(b + 0) = 0x000007ffU;
    *(uint32_t*)(b + 4) = 4096;        /* stx_blksize */
    *(uint64_t*)(b + 8) = 0;           /* stx_attributes */
    *(uint32_t*)(b + 16) = 1;           /* stx_nlink */
    *(uint32_t*)(b + 20) = 0;           /* stx_uid */
    *(uint32_t*)(b + 24) = 0;           /* stx_gid */
    *(uint16_t*)(b + 28) = (uint16_t)mode; /* stx_mode */
    *(uint64_t*)(b + 32) = ino;         /* stx_ino */
    *(uint64_t*)(b + 40) = size;        /* stx_size */
    *(uint64_t*)(b + 48) = (size + 511) / 512; /* stx_blocks */
    *(uint64_t*)(b + 56) = 0x000007ffU; /* stx_attributes_mask */

    /* Timestamps (struct statx_timestamp: 8-byte seconds, 4-byte nsec, 4-byte reserved) */
    /* stx_atime (offset 64) */
    *(uint64_t*)(b + 64) = mtime;
    /* stx_btime (offset 80) */
    *(uint64_t*)(b + 80) = mtime;
    /* stx_ctime (offset 96) */
    *(uint64_t*)(b + 96) = mtime;
    /* stx_mtime (offset 112) */
    *(uint64_t*)(b + 112) = mtime;
}

static long statx_file(struct file* f, uintptr_t ub) {
    if (!uwok(ub, STATX_SIZE)) return -EFAULT;
    if (f->type == F_SOCKET) {
        put_statx(ub, S_IFSOCK | 0666, 0, 1, clock_realtime_seconds());
        return 0;
    }
    if (f->type != F_NODE) {
        put_statx(ub, S_IFIFO | 0600, 0, 1, clock_realtime_seconds());
        return 0;
    }
    put_statx(ub, f->node->mode, f->node->size, f->node->ino, f->node->mtime);
    return 0;
}

static long statx_path(long dirfd, uintptr_t up, int flags, uintptr_t ub) {
    char p[PATH_MAX], abs[PATH_MAX];
    int r = upathat(dirfd, up, p);
    if (r) return r;

    /* Handle AT_EMPTY_PATH case */
    if (!p[0] && (flags & AT_EMPTY_PATH)) {
        struct file* f = getfd(dirfd);
        return f ? statx_file(f, ub) : -EBADF;
    }

    int follow = !(flags & AT_SYMLINK_NOFOLLOW);
    r = vfs_resolve(p, follow, abs);
    if (r) return r;

    struct node* n = node_find(abs);
    if (!n) return -ENOENT;
    if (!uwok(ub, STATX_SIZE)) return -EFAULT;

    put_statx(ub, n->mode, n->size, n->ino, n->mtime);
    return 0;
}

static long sys_setfsuid(uint32_t uid) {
    /* Return the previous fsuid (defaulting to current proc uid, e.g., 0) */
    uint32_t old_fsuid = cur->fsuid;

    /* Allow setting if it matches permitted criteria or if running as root (uid 0) */
    /* For compatibility, we accept any valid UID or check privileges */
    if (uid != UINT32_MAX) cur->fsuid = uid;

    return (long)old_fsuid;
}

static long sys_setfsgid(uint32_t gid) {
    uint32_t old_fsgid = cur->fsgid;
    if (gid != UINT32_MAX) cur->fsgid = gid;
    return (long)old_fsgid;
}

#ifdef SYS_membarrier
/* A local fence covers the x86 targets, which run userspace on one CPU. */
static long sys_membarrier(int cmd, unsigned int flags, int cpu_id) {
    if (flags) return -EINVAL;
    switch (cmd) {
    case MEMBARRIER_CMD_QUERY:
        return MEMBARRIER_CMD_GLOBAL | MEMBARRIER_CMD_PRIVATE_EXPEDITED;
    case MEMBARRIER_CMD_GLOBAL:
    case MEMBARRIER_CMD_PRIVATE_EXPEDITED:
        /* Issue a full memory barrier / instruction sync */
        __asm__ __volatile__("mfence" ::: "memory");
        return 0;
    default:
        return -EINVAL;
    }
}
#endif

static long sys_prctl(int option, unsigned long arg2, unsigned long arg3, unsigned long arg4, unsigned long arg5) {
    (void)arg3;
    (void)arg4;
    (void)arg5;
    switch (option) {
    case PR_SET_PDEATHSIG:
        if (arg2 > 64) return -EINVAL;
        cur->pdeathsig = (int)arg2;
        return 0;
    case PR_GET_PDEATHSIG:
        if (!uwok(arg2, sizeof(int))) return -EFAULT;
        *(int *)arg2 = cur->pdeathsig;
        return 0;
    case PR_SET_DUMPABLE:
        if (arg2 > 1) return -EINVAL;
        cur->dumpable = (int)arg2;
        return 0;
    case PR_GET_DUMPABLE:
        return cur->dumpable ? 1 : 0;
    case PR_SET_NAME: {
        char name[16];
        if (!uok(arg2, 16)) return -EFAULT;
        for (int i = 0; i < 16; i++) {
            name[i] = *(char *)(arg2 + i);
            if (!name[i]) break;
        }
        name[15] = 0;
        strlcpy(cur->name, name, sizeof(cur->name));
        return 0;
    }
    case PR_GET_NAME:
        if (!uwok(arg2, 16)) return -EFAULT;
        strlcpy((char *)arg2, cur->name[0] ? cur->name : "chiffon", 16);
        return 0;
    case PR_SET_TIMERSLACK:
        cur->timer_slack = arg2 ? arg2 : 50000;
        return 0;
    case PR_GET_TIMERSLACK:
        return cur->timer_slack ? cur->timer_slack : 50000;
    case PR_SET_NO_NEW_PRIVS:
        if (arg2 != 1) return -EINVAL;
        cur->no_new_privs = 1;
        return 0;
    case PR_GET_NO_NEW_PRIVS:
        return cur->no_new_privs ? 1 : 0;
    default:
        return -EINVAL;
    }
}

/* ---- dispatcher ---- */
#ifdef SYSCALL_TRACE
#define TRACE(...) kprintf(__VA_ARGS__)
#else
#define TRACE(...) ((void)0)
#endif

static long handle(struct trapframe *tf, long no, long a0, long a1, long a2, long a3, long a4, long a5) {
    switch (no) {
    case SYS_read: return sys_io(a0, a1, a2, 0);
    case SYS_write: return sys_io(a0, a1, a2, 1);
    case SYS_readv: return sys_iov(a0, a1, a2, 0);
    case SYS_writev: return sys_iov(a0, a1, a2, 1);
    case SYS_close: return sys_close(a0);
    case SYS_lseek: return sys_lseek(a0, a1, a2);
    case SYS_openat: return sys_openat(a0, a1, a2, a3);
    case SYS_fstat: { struct file *f = getfd(a0); return f ? stat_file(f, a1) : -EBADF; }
    case SYS_newfstatat: {
        char p[PATH_MAX]; int r = upathat(a0, a1, p);
        if (r) return r;
        if (!p[0] && (a3 & AT_EMPTY_PATH)) { struct file *f = getfd(a0); return f ? stat_file(f, a2) : -EBADF; }
        return stat_path(p, !(a3 & AT_SYMLINK_NOFOLLOW), a2); }
    case SYS_faccessat: return sys_access(a0, a1, a2);
    case SYS_readlinkat: return sys_readlink(a0, a1, a2, a3);
    case SYS_mkdirat: return sys_mkdir(a0, a1, a2);
    case SYS_mknodat: return sys_mknodat(a0, a1, a2, a3);
    case SYS_unlinkat: return sys_unlink(a0, a1, a2 & AT_REMOVEDIR);
    case SYS_dup: { struct file *f = getfd(a0); if (!f) return -EBADF; int r = fd_install(file_dup(f), 0, 0); if (r < 0) file_close(f); return r; }
    case SYS_dup3: if (a0 == a1) return -EINVAL; return sys_dup2(a0, a1, a2 & O_CLOEXEC);
    case SYS_fcntl: return sys_fcntl(a0, a1, a2);
    case SYS_pipe2: return sys_pipe2(a0, a1);
    case SYS_eventfd2: return sys_eventfd((unsigned int)a0, a1);
#ifdef SYS_eventfd
    case SYS_eventfd: return sys_eventfd((unsigned int)a0, 0);
#endif
    case SYS_ioctl: return sys_ioctl(a0, a1, a2);
    case SYS_getdents64: { struct file *f = getfd(a0); if (!f) return -EBADF; if (!uwok(a1, a2)) return -EFAULT; return file_getdents(f, (void *)a1, a2); }
    case SYS_getcwd: return sys_getcwd(a0, a1);
    case SYS_chdir: return sys_chdir(a0);
    case SYS_fchdir: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        return f->type == F_NODE ? change_directory(f->node) : -ENOTDIR;
    }
    case SYS_renameat: return sys_rename(a0, a1, a2, a3);
    case SYS_symlinkat: return sys_symlink(a0, a1, a2);
    case SYS_fchmodat: return sys_chmod(a0, a1, a2);
    case SYS_fchmod: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        return f->type == F_NODE ? chmod_node(f->node, a1) : -EINVAL;
    }
    case SYS_fsync: case SYS_fdatasync: return sys_fsync(a0);
    case SYS_sync: return persist_sync_all();
    case SYS_umask: { int o = cur->umask; cur->umask = a0 & 0777; return o; }
    case SYS_epoll_create1: {
        if (a0 & ~O_CLOEXEC) return -EINVAL;
        struct file *f = epoll_new();
        if (!f) return -ENOMEM;
        int fd = fd_install(f, 0, a0);
        if (fd < 0) file_close(f);
        return fd;
    }
    case SYS_epoll_ctl: return epoll_control(getfd(a0), a1, a2, getfd(a2), a3);
#ifndef __aarch64__
    case 232: return epoll_wait_events(getfd(a0), a1, a2, a3, 0, 0); /* epoll_wait */
#endif
    case SYS_epoll_pwait: return epoll_wait_events(getfd(a0), a1, a2, a3, a4, a5);
    case SYS_pselect6:  /* The optional temporary mask is currently ignored. */
        return sys_select(a0, a1, a2, a3, a4, 1000000000UL);
    case SYS_ppoll: {
        long ms = -1;
        if (a2) { if (!uok(a2, 16)) return -EFAULT; ms = ((long *)a2)[0] * 1000 + ((long *)a2)[1] / 1000000; }
        return do_poll(a0, a1, ms); }

    case SYS_brk: return sys_brk(a0);
    case SYS_mmap: return sys_mmap(a0, a1, a2, a3, a4, a5);
    case SYS_munmap: return sys_munmap(a0, a1);
    case SYS_mprotect: return mm_protect(cur->mm, a0, a1, a2);
    case SYS_madvise: return sys_madvise(a0, a1, a2);
    case SYS_mremap: return sys_mremap(a0, a1, a2, a3);

    case SYS_flock: return sys_flock(a0, a1);
    case SYS_truncate: return sys_truncate(a0, a1);
    case SYS_ftruncate: return sys_ftruncate(a0, a1);
    case SYS_linkat: return sys_linkat(a0, a1, a2, a3, a4);
    case SYS_fchown: return sys_fchown(a0, a1, a2);
    case SYS_fchownat: return sys_fchownat(a0, a1, a2, a3, a4);
    case SYS_statfs: return sys_statfs(a0, a1);
    case SYS_fstatfs: return sys_fstatfs(a0, a1);
    case SYS_utimensat: return sys_utimensat(a0, a1, a2, a3);
    case SYS_getgroups: return sys_getgroups(a0, a1);
    case SYS_setgroups: return sys_setgroups(a0, a1);
    case SYS_statx: return statx_path(a0, a1, a2, a3);
#ifdef SYS_membarrier
    case SYS_membarrier: return sys_membarrier(a0, a1, a2);
#endif
    case SYS_prctl: return sys_prctl(a0, a1, a2, a3, a4);

    case SYS_clone: return sys_clone(tf, a0, a1, a2, CLONE_TLS_ARG(a3, a4), CLONE_CTID_ARG(a3, a4));
    case SYS_futex: return sys_futex(a0, a1, a2, a3);
    case SYS_getcpu: {
        uint32_t id = this_cpu()->id, node = 0;
        if ((a0 && !uwok(a0, sizeof id)) || (a1 && !uwok(a1, sizeof node))) return -EFAULT;
        if (a0) memcpy((void *)a0, &id, sizeof id);
        if (a1) memcpy((void *)a1, &node, sizeof node);
        return 0; }
    case SYS_execve: return sys_execve(tf, a0, a1, a2);
    case SYS_exit: proc_exit((a0 & 0xff) << 8);                 /* this thread only */
    case SYS_exit_group: proc_exit_group((a0 & 0xff) << 8);     /* the whole thread group */
    case SYS_wait4: return proc_wait(a0, a1, a2);
    case SYS_kill: return proc_kill(a0, a1);
    case SYS_tkill: return proc_kill_tid(0, a0, a1);
    case SYS_tgkill: return (int)a0 > 0 ? proc_kill_tid(a0, a1, a2) : -EINVAL;
    case SYS_rt_sigaction: return sys_sigaction(a0, a1, a2, a3);
    case SYS_rt_sigsuspend: return sys_sigsuspend(a0, a1);
    case SYS_rt_sigprocmask: return sys_sigprocmask(a0, a1, a2, a3);
    case SYS_sigaltstack: return 0;
    case SYS_getpid: return cur->tgid;
    case SYS_gettid: return cur->pid;
    case SYS_getppid: return cur->ppid;
    case SYS_setresuid: case SYS_setresgid:
        /* Chiffon's real, effective and saved IDs are all zero. */
        return (supported_id(a0) && supported_id(a1) && supported_id(a2)) ? 0 : -EPERM;
    case SYS_setuid: case SYS_setgid: return a0 == 0 ? 0 : -EPERM;
    case SYS_getuid: case SYS_geteuid: case SYS_getgid: case SYS_getegid: return 0;
    case SYS_setpgid: {
        struct proc *p = a0 ? find_proc(a0) : cur;
        if (!p) return -ESRCH;
        if (a1 < 0 || a1 > __INT_MAX__) return -EINVAL;
        if (!proc_may_control(p) || (p->tgid != cur->tgid && p->ppid != cur->tgid)) return -EPERM;
        p->pgid = a1 ? a1 : p->pid;
        return 0; }
    case SYS_getpgid: { struct proc *p = a0 ? find_proc(a0) : cur; return p ? p->pgid : -ESRCH; }
    case SYS_setfsuid: return sys_setfsuid((uint32_t)a0);
    case SYS_setfsgid: return sys_setfsgid((uint32_t)a0);
    case SYS_getsid: { struct proc *p = a0 ? find_proc(a0) : cur; return p ? p->sid : -ESRCH; }
    case SYS_setsid: cur->sid = cur->pgid = cur->pid; cur->ctty = 0; return cur->pid;
    case SYS_sched_yield: yield(); return 0;
    case SYS_sched_getaffinity: return sys_sched_getaffinity(a0, a1, a2);
    case SYS_set_tid_address: cur->clear_child_tid = a0; return cur->pid;
    case SYS_set_robust_list: return 0;
    case SYS_uname: return sys_uname(a0);
    case SYS_sethostname: return sys_sethostname(a0, a1);
    case SYS_syslog: return sys_syslog(a0, a1, a2);
    case SYS_settimeofday: return sys_settimeofday(a0, a1);
    case SYS_clock_getres: return sys_clock_getres(a0, a1);
    case SYS_clock_gettime: return sys_clock_gettime(a0, a1);
    case SYS_gettimeofday: {
        uint64_t us = clock_realtime_us();
        uint64_t tv[2] = { us / 1000000, us % 1000000 };
        if ((a0 && !uwok(a0, sizeof tv)) || (a1 && !uwok(a1, sizeof timezone))) return -EFAULT;
        if (a0) memcpy((void *)a0, tv, sizeof tv);
        if (a1) memcpy((void *)a1, timezone, sizeof timezone);
        return 0; }
    case SYS_nanosleep: return sys_nanosleep(1, 0, a0, a1);
    case SYS_clock_nanosleep: return sys_nanosleep(a0, a1, a2, a3);
    case SYS_prlimit64: {
        if (a3) {
            if (!uwok(a3, 16)) return -EFAULT;
            ((uint64_t *)a3)[0] = ((uint64_t *)a3)[1] = ~0UL;
            if (a1 == 3) ((uint64_t *)a3)[0] = 8 << 20;
            if (a1 == 7) ((uint64_t *)a3)[0] = ((uint64_t *)a3)[1] = NOFILE;
        }
        return 0; }
    case SYS_setitimer: return real_itimer(a0, a1, a2, 1);
    case SYS_getitimer: return real_itimer(a0, 0, a1, 0);
    case SYS_getrandom: {
        if (a2 & ~3UL) return -EINVAL;
        if (!uwok(a0, a1)) return -EFAULT;
        kernel_random_fill((void*)a0, (size_t)a1);
        return a1;
    }
    case SYS_sysinfo: {
        if (!uwok(a0, 112)) return -EFAULT;
        uint64_t s[14] = {0};
        s[0] = ticks / HZ; s[4] = pmm_total_count() * PAGE_SIZE; s[5] = pmm_free_count() * PAGE_SIZE;
        uint16_t tasks = 0;
        for (int i = 0; i < NPROC; i++)
            if (ptable[i].state != P_UNUSED && ptable[i].state != P_EMBRYO) tasks++;
        uint32_t mem_unit = 1;
        memcpy((char *)s + 80, &tasks, sizeof tasks);
        memcpy((char *)s + 104, &mem_unit, sizeof mem_unit);
        memcpy((void *)a0, s, sizeof s);
        return 0; }
    case SYS_reboot: kernel_poweroff();

    case CSYS_ipc_create: case CSYS_ipc_lookup: case CSYS_ipc_close: case CSYS_ipc_send:
    case CSYS_ipc_recv: case CSYS_ipc_call: case CSYS_ipc_reply:
        return ipc_syscall(no, a0, a1, a2);

    case CSYS_cap_grant:
        return cap_grant((int)a0, (uint32_t)a1, (uintptr_t)a2, (size_t)a3);
    case CSYS_dev_map:
        return dev_mmap_phys((uintptr_t)a0, (size_t)a1);
    case CSYS_irq_claim:
        return dev_irq_claim((unsigned)a0);
    case CSYS_irq_wait:
        return dev_irq_wait((unsigned)a0);
    case CSYS_dev_info:
        return dev_info_query((int)a0, (void *)a1);

    case CSYS_net_info: case CSYS_net_ping: case CSYS_net_resolve: case CSYS_net_connect:
    case CSYS_net_send: case CSYS_net_recv: case CSYS_net_close:
        return net_syscall(no, a0, a1, a2, a3);

    case SYS_socket: {
        struct file *f;
        long r = sock_create((int)a0, (int)a1, (int)a2, &f);
        if (r) return r;
        int fd = fd_install(f, 0, ((int)a1 & SOCK_CLOEXEC) != 0);
        if (fd < 0) file_close(f);
        return fd;
    }
    case SYS_socketpair: {
        if (!uwok(a3, 8)) return -EFAULT;
        struct file *f0, *f1;
        long r = sock_socketpair((int)a0, (int)a1, (int)a2, &f0, &f1);
        if (r) return r;
        int clo = ((int)a1 & SOCK_CLOEXEC) != 0;
        int d0 = fd_install(f0, 0, clo);
        int d1 = d0 < 0 ? -1 : fd_install(f1, 0, clo);
        if (d0 < 0 || d1 < 0) {
            if (d0 >= 0) cur->ft->f[d0] = 0;
            file_close(f0); file_close(f1);
            return -EMFILE;
        }
        ((int *)a3)[0] = d0; ((int *)a3)[1] = d1;
        return 0;
    }
    case SYS_bind: {
        struct file *f = getfd(a0);
        return f ? sock_bind(f, a1, (int)a2) : -EBADF;
    }
    case SYS_listen: {
        struct file *f = getfd(a0);
        return f ? sock_listen(f, (int)a1) : -EBADF;
    }
    case SYS_accept:
    case SYS_accept4: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        int fl = (no == SYS_accept4) ? (int)a3 : 0;
        struct file *cf;
        file_dup(f);
        long r = sock_accept(f, a1, a2, fl, &cf);
        file_close(f);
        if (r) return r;
        int fd = fd_install(cf, 0, (fl & SOCK_CLOEXEC) != 0);
        if (fd < 0) file_close(cf);
        return fd;
    }
    case SYS_connect: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        file_dup(f);
        long r = sock_connect(f, a1, (int)a2);
        file_close(f);
        return r;
    }
    case SYS_getsockname: {
        struct file *f = getfd(a0);
        return f ? sock_getsockname(f, a1, a2) : -EBADF;
    }
    case SYS_getpeername: {
        struct file *f = getfd(a0);
        return f ? sock_getpeername(f, a1, a2) : -EBADF;
    }
    case SYS_sendto: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        file_dup(f);
        long r = sock_sendto(f, a1, (size_t)a2, (int)a3, a4, (int)a5);
        file_close(f);
        return r;
    }
    case SYS_recvfrom: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        file_dup(f);
        long r = sock_recvfrom(f, a1, (size_t)a2, (int)a3, a4, a5);
        file_close(f);
        return r;
    }
    case SYS_sendmsg: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        file_dup(f);
        long r = sock_sendmsg(f, a1, (int)a2);
        file_close(f);
        return r;
    }
    case SYS_recvmsg: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        file_dup(f);
        long r = sock_recvmsg(f, a1, (int)a2);
        file_close(f);
        return r;
    }
    case SYS_shutdown: {
        struct file *f = getfd(a0);
        if (!f) return -EBADF;
        file_dup(f);
        long r = sock_shutdown(f, (int)a1);
        file_close(f);
        return r;
    }
    case SYS_setsockopt: {
        struct file *f = getfd(a0);
        return f ? sock_setsockopt(f, (int)a1, (int)a2, a3, (int)a4) : -EBADF;
    }
    case SYS_getsockopt: {
        struct file *f = getfd(a0);
        return f ? sock_getsockopt(f, (int)a1, (int)a2, a3, a4) : -EBADF;
    }
    case SYS_sendfile: return sys_sendfile(a0, a1, a2, a3);
    case SYS_mount: return sys_mount(a0, a1, a2, a3, a4);
    case SYS_umount2: return sys_umount2(a0, (int)a1);
    case SYS_rseq: return sys_rseq(a0, (uint32_t)a1, (unsigned)a2, (uint32_t)a3);

#ifdef SYS_arch_prctl
    case SYS_arch_prctl:
        if (a0 == 0x1002) { cur->uctx.fs_base = a1; arch_uctx_restore(&cur->uctx); return 0; }
        if (a0 == 0x1003) { if (!uwok(a1, 8)) return -EFAULT; *(uint64_t *)a1 = cur->uctx.fs_base; return 0; }
        return -EINVAL;
#endif
#ifdef SYS_open
    case SYS_link: return sys_link(a0, a1);
    case SYS_chown: return sys_chown(a0, a1, a2);
    case SYS_lchown: return sys_lchown(a0, a1, a2);
    case SYS_open: return sys_openat(AT_FDCWD, a0, a1, a2);
    case SYS_stat: return stat_path_u(a0, 1, a1);
    case SYS_lstat: return stat_path_u(a0, 0, a1);
    case SYS_access: return sys_access(AT_FDCWD, a0, a1);
    case SYS_pipe: return sys_pipe2(a0, 0);
    case SYS_dup2: return sys_dup2(a0, a1, 0);
    case SYS_fork: return proc_fork(tf);
    case SYS_vfork: return proc_vfork(tf, 0);
    case SYS_readlink: return sys_readlink(AT_FDCWD, a0, a1, a2);
    case SYS_mkdir: return sys_mkdir(AT_FDCWD, a0, a1);
    case SYS_mknod: return sys_mknodat(AT_FDCWD, a0, a1, a2);
    case SYS_rmdir: return sys_unlink(AT_FDCWD, a0, 1);
    case SYS_unlink: return sys_unlink(AT_FDCWD, a0, 0);
    case SYS_rename: return sys_rename(AT_FDCWD, a0, AT_FDCWD, a1);
    case SYS_symlink: return sys_symlink(a0, AT_FDCWD, a1);
    case SYS_chmod: return sys_chmod(AT_FDCWD, a0, a1);
    case SYS_poll: return do_poll(a0, a1, a2);
    case SYS_select: return sys_select(a0, a1, a2, a3, a4, 1000000UL);
    case SYS_getpgrp: return cur->pgid;
    case SYS_getrlimit: {
        if (!uwok(a1, 16)) return -EFAULT;
        ((uint64_t *)a1)[0] = ((uint64_t *)a1)[1] = a0 == 7 ? NOFILE : ~0UL;
        return 0; }
    case SYS_time: {
        uint64_t seconds = clock_realtime_seconds();
        if (a0) {
            if (!uwok(a0, sizeof seconds)) return -EFAULT;
            memcpy((void *)a0, &seconds, sizeof seconds);
        }
        return seconds; }
#endif
    }
    TRACE("[chiffon] unimplemented syscall: %ld (pid %d)\n", no, cur->pid);
    return -ENOSYS;
}

void syscall_dispatch(struct trapframe *tf) {
    cputime_kernel();
    long no = TF_SYSNO(tf);
    if (no == SYS_rt_sigreturn) {
        int r = proc_sigreturn(tf);
        if (r) TF_RET(tf) = r;
        proc_user_return(tf);
        return;
    }
    long r = handle(tf, no, TF_A0(tf), TF_A1(tf), TF_A2(tf), TF_A3(tf), TF_A4(tf), TF_A5(tf));
    epoll_refresh();
    if (r == -ENOSYS)
        kprintf("[chiffon] ENOSYS: syscall %ld (pid %d)\n", no, cur->pid);
    TF_RET(tf) = r;
    proc_user_return(tf);
}
void trap_user_fault(struct trapframe *tf, const char *why, uintptr_t addr, int sig) {
    cputime_kernel();
    kprintf("[chiffon] user fault: pid %d, %s at 0x%lx, rip 0x%lx\n", cur->pid, why, addr, TF_PC(tf));
    proc_exit(sig);
}
