#include "kernel.h"
#include "socket.h"

#ifndef MAXNODES
#ifdef CHI_TINY
#define MAXNODES 4096                      /* max files+dirs in the whole tree */
#else
#define MAXNODES 16384                     /* desktop rootfs plus runtime files */
#endif
#endif
static struct node **nodes;
static uint32_t next_ino = 1;
static const char *root_fstype = "rootfs";
static unsigned long root_flags;
static unsigned long proc_flags = VFS_MS_NOSUID | VFS_MS_NODEV | VFS_MS_NOEXEC;
static char proc_source[PATH_MAX] = "proc";

/* Only idle, clean disk buffers are on this list, oldest first. The VFS and
 * heap use the kernel lock. Reclaim only frees heap blocks and never does I/O. */
static struct node *cache_first, *cache_last;
static size_t cache_bytes;

static void cache_remove(struct node *n) {
    if (n->cache_prev) n->cache_prev->cache_next = n->cache_next;
    else cache_first = n->cache_next;
    if (n->cache_next) n->cache_next->cache_prev = n->cache_prev;
    else cache_last = n->cache_prev;
    n->cache_prev = n->cache_next = 0;
    cache_bytes -= n->cap;
}

size_t vfs_cache_bytes(void) { return cache_bytes; }

size_t vfs_cache_reclaim(size_t bytes) {
    size_t freed = 0;
    while (cache_first && freed < bytes) {
        struct node *n = cache_first;
        cache_remove(n);
        freed += n->cap;
        kfree(n->data);
        n->data = 0;
        n->cap = 0;
        n->data_state = NODE_DATA_UNLOADED;
    }
    return freed;
}

static void node_free_data(struct node *n) {
    if (n->data_refs) panic("vfs: freeing file data in use");
    if (n->data_state == NODE_DATA_CLEAN) cache_remove(n);
    if (!n->is_static) kfree(n->data);
    n->data = 0;
    n->cap = 0;
    n->is_static = 0;
    n->data_state = NODE_DATA_MEMORY;
}

/* The flat VFS supports disjoint tmpfs overlays. Covered nodes keep their slots
 * so unmount never needs to allocate and journal compaction can still see them. */
static struct tmp_mount {
    char target[PATH_MAX], source[PATH_MAX];
    struct node *root;
    unsigned long flags;
    size_t size_limit, inode_limit, bytes, inodes, open_files;
} mounts[8];

static int at_or_under(const char *path, const char *target) {
    size_t len = strlen(target);
    return !strncmp(path, target, len) && (!path[len] || path[len] == '/');
}

static struct tmp_mount *tmp_mount_for(const char *path) {
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; i++)
        if (mounts[i].target[0] && at_or_under(path, mounts[i].target)) return &mounts[i];
    return 0;
}

int vfs_readonly(const struct node *n) {
    return n->readonly || (!n->mount && (root_flags & VFS_MS_RDONLY));
}

int vfs_emergency_remount(void) {
    int r = persist_sync_all();
    if (!r && !strcmp(root_fstype, "ext4")) root_flags |= VFS_MS_RDONLY;
    return r;
}

int vfs_readlink(const struct node *n, char *target) {
    if (!S_ISLNK(n->mode)) return -EINVAL;
    if (n->proc_kind) return procfs_readlink(n, target);
    if (n->size >= PATH_MAX) return -ENAMETOOLONG;
    memcpy(target, n->data, n->size);
    target[n->size] = 0;
    return n->size;
}

int vfs_proc_access(const struct node *n, int mode) {
    if (mode & 2) {
        if (proc_flags & VFS_MS_RDONLY) return -EROFS;
        if (n->proc_kind != PROCFS_TRIGGER || !sysrq_allowed()) return -EACCES;
    }
    return (mode & ~(n->mode >> 6) & 7) ? -EACCES : 0;
}

int vfs_ready(void) { return nodes != 0; }

struct node *node_find(const char *abs) {
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i] && !nodes[i]->covered && !strcmp(nodes[i]->path, abs)) return nodes[i];
    return 0;
}
struct node *node_create(const char *abs, uint32_t mode) {
    struct tmp_mount *mount = tmp_mount_for(abs);
    if (mount && mount->inodes >= mount->inode_limit) return 0;
    int slot = -1;
    for (int i = 0; i < MAXNODES; i++) if (!nodes[i]) { slot = i; break; }
    if (slot < 0) return 0;
    struct node *n = kmalloc(sizeof *n);
    char *p = kmalloc(strlen(abs) + 1);
    if (!n || !p) { kfree(n); kfree(p); return 0; }
    memset(n, 0, sizeof *n);
    strlcpy(p, abs, strlen(abs) + 1);
    n->path = p; n->mode = mode; n->ino = next_ino++; n->mtime = clock_realtime_seconds();
    if (mount) {
        n->mount = mount;
        n->readonly = !!(mount->flags & VFS_MS_RDONLY);
        mount->inodes++;
    }
    nodes[slot] = n;
    return n;
}
static void node_free(struct node *n) {
    if (n->mount) {
        n->mount->bytes -= n->cap;
        n->mount->inodes--;
    }
    node_free_data(n);
    kfree(n->path);
    kfree(n);
}

/* Root mounting runs before the VFS is exposed to processes. */
struct vfs_mount_snapshot {
    uint32_t next_ino;
    uint32_t count;
    struct { uint32_t slot; struct node *original; struct node saved; } entries[];
};

struct vfs_mount_snapshot *vfs_mount_snapshot(void) {
    uint32_t count = 0;
    for (int i = 0; i < MAXNODES; i++) if (nodes[i]) count++;
    struct vfs_mount_snapshot *s = kmalloc(sizeof *s + count * sizeof s->entries[0]);
    if (!s) return 0;
    s->next_ino = next_ino;
    s->count = 0;
    for (int i = 0; i < MAXNODES; i++) {
        if (!nodes[i]) continue;
        uint32_t j = s->count++;
        s->entries[j].slot = i;
        s->entries[j].original = nodes[i];
        s->entries[j].saved = *nodes[i];
    }
    return s;
}

void vfs_mount_finish(struct vfs_mount_snapshot *s, int rollback) {
    if (rollback) {
        uint32_t j = 0;
        for (int i = 0; i < MAXNODES; i++)
            if (j < s->count && s->entries[j].slot == (uint32_t)i) {
                nodes[i] = s->entries[j].original;
                *nodes[i] = s->entries[j++].saved;
            } else if (nodes[i]) { node_free(nodes[i]); nodes[i] = 0; }
        next_ino = s->next_ino;
    }
    kfree(s);
}

/* Removes n from the tree.  An open file keeps the node alive until it is closed. */
int node_unlink(struct node *n) {
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i] == n) {
            nodes[i] = 0;
            n->unlinked = 1;
            if (n->refs == 0) node_free(n);
            else if (n->data_state == NODE_DATA_CLEAN) {
                /* Keep bytes already read from removable media after detach. */
                if (!n->data_refs) cache_remove(n);
                n->data_state = NODE_DATA_MEMORY;
            }
            return 0;
        }
    return -ENOENT;
}

int vfs_each_node(int (*fn)(struct node *, void *), void *ctx) {
    if (!nodes) return 0;
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i]) {
            int r = fn(nodes[i], ctx);
            if (r) return r;
        }
    return 0;
}

void vfs_mark_base(void) {
    if (!nodes) return;
    root_fstype = "ext4";    /* the disk root uses the ext2/3/4 reader */
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i]) nodes[i]->base = 1;
}

static void pop_comp(char *res) {
    char *s = strrchr(res, '/');
    if (s == res) res[1] = 0; else *s = 0;
}

/* Canonicalise a path (cwd-relative or absolute), following symlinks. */
int vfs_resolve(const char *in, int follow_last, char *out) {
    char work[PATH_MAX * 2], res[PATH_MAX], nw[PATH_MAX * 2];
    int links = 0, refreshed_proc = 0;
    if (!in[0]) return -ENOENT;
    if (in[0] == '/') {
        if (strlcpy(work, in, sizeof work) >= sizeof work) return -ENAMETOOLONG;
    }
    else {
        if (strlcpy(work, cur ? cur->cwd : "/", sizeof work) >= sizeof work ||
            strlcat(work, "/", sizeof work) >= sizeof work ||
            strlcat(work, in, sizeof work) >= sizeof work) return -ENAMETOOLONG;
    }
    strlcpy(res, "/", sizeof res);
    const char *p = work;
    while (*p) {
        while (*p == '/') p++;
        if (!*p) break;
        const char *e = p;
        while (*e && *e != '/') e++;
        size_t len = e - p;
        if (len == 1 && p[0] == '.') { p = e; continue; }
        if (len == 2 && p[0] == '.' && p[1] == '.') { pop_comp(res); p = e; continue; }
        size_t rl = strlen(res);
        if (rl + (rl > 1) + len >= PATH_MAX) return -ENAMETOOLONG;
        if (rl > 1) res[rl++] = '/';
        memcpy(res + rl, p, len); res[rl + len] = 0;
        p = e;
        if (!refreshed_proc && rl == sizeof("/proc/") - 1 &&
            !strncmp(res, "/proc/", rl) && res[rl] >= '0' && res[rl] <= '9') {
            procfs_refresh_pids();
            refreshed_proc = 1;
        }
        const char *q = p; while (*q == '/') q++;
        int last = (*q == 0);
        int trailing_slash = last && q != p;
        struct node *n = node_find(res);
        if (n && S_ISLNK(n->mode) && (!last || follow_last || trailing_slash)) {
            if (++links > 16) return -ELOOP;
            char tgt[PATH_MAX];
            int tl = vfs_readlink(n, tgt);
            if (tl < 0) return tl;
            if (!tl) return -ENOENT;
            if (tgt[0] == '/') strlcpy(res, "/", sizeof res); else pop_comp(res);
            strlcpy(nw, tgt, sizeof nw);
            if ((*q || trailing_slash) && strlcat(nw, "/", sizeof nw) >= sizeof nw)
                return -ENAMETOOLONG;
            if (strlcat(nw, q, sizeof nw) >= sizeof nw) return -ENAMETOOLONG;
            strlcpy(work, nw, sizeof work);
            p = work;
            continue;
        }
        if (!last) {
            if (!n) return -ENOENT;
            if (!S_ISDIR(n->mode)) return -ENOTDIR;
        } else if (trailing_slash) {
            if (!n && follow_last) return -ENOENT;
            if (n && !S_ISDIR(n->mode)) return -ENOTDIR;
        }
    }
    strlcpy(out, res, PATH_MAX);
    return 0;
}

/* ---- file contents ---- */
static int node_make_dynamic(struct node *n) {
    if (!n->is_static) return 0;
    if (n->size > (size_t)-1 - 256) return -ENOMEM;
    size_t cap = n->size + 256;
    uint8_t *d = kmalloc(cap);
    if (!d) return -ENOMEM;
    memcpy(d, n->data, n->size);
    n->data = d; n->cap = cap; n->is_static = 0;
    return 0;
}
static int node_grow_buffer(struct node *n, size_t size) {
    int r = node_make_dynamic(n);
    if (r) return r;
    if (size <= n->cap) return 0;
    size_t cap = size;
    if (cap <= (SIZE_MAX - 256) / 2) cap = cap * 2 + 256;
    if (n->mount) {
        size_t available = n->mount->size_limit - n->mount->bytes;
        if (size - n->cap > available) return -ENOSPC;
        if (cap - n->cap > available) cap = size;
    }
    uint8_t *d = krealloc(n->data, cap);
    if (!d) return -ENOMEM;
    if (n->mount) n->mount->bytes += cap - n->cap;
    n->data = d;
    n->cap = cap;
    return 0;
}

static int node_reserve(struct node *n, size_t size) {
    int r = node_data_get(n);
    if (r) return r;
    r = node_grow_buffer(n, size);
    /* Only a successful write reservation takes ownership of a clean buffer. */
    if (!r) n->data_state = NODE_DATA_MEMORY;
    node_data_put(n);
    return r;
}

int vfs_copy_contents(struct node *dst, struct node *src) {
    if (!src->size) return 0;
    if (node_data_get(src)) return -EIO;
    int r = node_reserve(dst, src->size);
    if (!r) {
        memcpy(dst->data, src->data, src->size);
        dst->size = src->size;
    }
    node_data_put(src);
    return r;
}

int vfs_truncate(struct node *n, size_t size) {
    if (vfs_readonly(n)) return -EROFS;
    if (S_ISDIR(n->mode)) return -EISDIR;
    if ((n->mode & S_IFMT) != S_IFREG) return -EINVAL;
    if (size > n->size) {
        int r = node_reserve(n, size);
        if (r) return r;
        memset(n->data + n->size, 0, size - n->size);
    } else if (!size) {
        if (n->mount) n->mount->bytes -= n->cap;
        node_free_data(n);
    } else if (size < n->size && n->data_state != NODE_DATA_MEMORY) {
        if (node_data_get(n)) return -EIO;
        n->data_state = NODE_DATA_MEMORY;
        node_data_put(n);
    }
    n->size = size;
    n->mtime = clock_realtime_seconds();
    persist_touch(n);
    return 0;
}

static ssize_t node_write(struct node *n, size_t off, const void *buf, size_t len) {
    if (len > SIZE_MAX - off) return -ENOMEM;
    int r = node_reserve(n, off + len);
    if (r) return r;
    if (off > n->size) memset(n->data + n->size, 0, off - n->size);
    memcpy(n->data + off, buf, len);
    if (off + len > n->size) n->size = off + len;
    return len;
}

/* ---- pipes ---- */
struct pipe { uint8_t buf[4096]; size_t rd, wr; int readers, writers; };

int pipe_create(struct file **r, struct file **w) {
    struct pipe *p = kmalloc(sizeof *p);
    struct file *a = kmalloc(sizeof *a), *b = kmalloc(sizeof *b);
    if (!p || !a || !b) { kfree(p); kfree(a); kfree(b); return -ENOMEM; }
    memset(p, 0, sizeof *p); memset(a, 0, sizeof *a); memset(b, 0, sizeof *b);
    p->readers = p->writers = 1;
    a->type = F_PIPE_R; a->refs = 1; a->pipe = p;
    b->type = F_PIPE_W; b->refs = 1; b->pipe = p; b->flags = 1;
    *r = a; *w = b;
    return 0;
}
static ssize_t pipe_read(struct pipe *p, void *buf, size_t n) {
    uint8_t *b = buf;
    while (p->wr == p->rd) {
        if (!p->writers) return 0;
        if (proc_signal_pending()) return -EINTR;
        sleep_on(p);
    }
    size_t got = 0;
    while (got < n && p->rd != p->wr) b[got++] = p->buf[p->rd++ % sizeof p->buf];
    wakeup(p);
    return got;
}
static ssize_t pipe_write(struct pipe *p, const void *buf, size_t n) {
    const uint8_t *b = buf; size_t put = 0;
    while (put < n) {
        if (!p->readers) { proc_signal(cur, 13); return put ? (ssize_t)put : -EPIPE; }
        if (p->wr - p->rd == sizeof p->buf) {
            if (proc_signal_pending()) return -EINTR;
            wakeup(p); sleep_on(p); continue;
        }
        p->buf[p->wr++ % sizeof p->buf] = b[put++];
    }
    wakeup(p);
    return put;
}

/* ---- open files ---- */
struct file *file_dup(struct file *f) { f->refs++; return f; }
int file_close(struct file *f) {
    if (--f->refs > 0) return 0;
    epoll_forget(f);
    int r = 0;
    if (f->type == F_NODE && f->node) {
        struct node *n = f->node;
        if (f->fb_writing) vt_graphics_put();
        pty_close(f);
        r = persist_flush(n);
        if (n->mount) n->mount->open_files--;
        if (--n->refs == 0 && n->unlinked) node_free(n);
    }
    if (f->type == F_SOCKET && f->sock) sock_close(f->sock);
    if (f->pipe) {
        if (f->type == F_PIPE_R) f->pipe->readers--; else f->pipe->writers--;
        wakeup(f->pipe);
        if (!f->pipe->readers && !f->pipe->writers) kfree(f->pipe);
    }
    kfree(f->proc_data);
    kfree(f);
    return r;
}

int vfs_open(const char *path, int flags, int mode, struct file **out) {
    char abs[PATH_MAX];
    if (flags & O_PATH) flags &= O_PATH | O_NOFOLLOW | O_DIRECTORY | O_CLOEXEC;
    int follow = !(flags & O_NOFOLLOW) && (flags & (O_CREAT | O_EXCL)) != (O_CREAT | O_EXCL);
    int r = vfs_resolve(path, follow, abs);
    if (r) return r;
    struct node *n = node_find(abs);
    int created = 0;
    if (!n) {
        size_t path_len = strlen(path);
        if (path_len && path[path_len - 1] == '/') return -ENOENT;
        if (!(flags & O_CREAT)) return -ENOENT;
        if (flags & O_DIRECTORY) return -EINVAL;
        char par[PATH_MAX];
        strlcpy(par, abs, sizeof par); pop_comp(par);
        struct node *pn = node_find(par);
        if (!pn || !S_ISDIR(pn->mode)) return -ENOENT;
        if (vfs_readonly(pn)) return -EROFS;
        n = node_create(abs, S_IFREG | (mode & ~(cur ? cur->umask : 022) & 0777));
        if (!n) return -ENOMEM;
        created = 1;
    } else if ((flags & O_CREAT) && (flags & O_EXCL)) return -EEXIST;
    if (S_ISLNK(n->mode) && !(flags & O_PATH)) return -ELOOP;
    if ((flags & O_DIRECTORY) && !S_ISDIR(n->mode)) return -ENOTDIR;
    if (S_ISDIR(n->mode) && (flags & O_ACCMODE)) return -EISDIR;
    if (n->proc_kind == PROCFS_TRIGGER && !(flags & O_PATH)) {
        if ((flags & O_ACCMODE) != 1) return -EACCES;
        r = vfs_proc_access(n, 2);
        if (r) return r;
    } else if ((n->readonly || (!n->dev && vfs_readonly(n))) &&
               ((flags & O_ACCMODE) || (flags & O_TRUNC))) return -EROFS;
    struct file *f = kmalloc(sizeof *f);
    if (!f) {
        if (created) node_unlink(n);
        return -ENOMEM;
    }
    if ((flags & O_TRUNC) && !n->proc_kind && (n->mode & S_IFMT) == S_IFREG) {
        vfs_truncate(n, 0);
    }
    memset(f, 0, sizeof *f);
    f->type = F_NODE; f->refs = 1; f->flags = flags; f->node = n;
    r = pty_open(f);
    if (r) { kfree(f); return r; }
    n->refs++;
    if (n->mount) n->mount->open_files++;
    *out = f;
    if (created) persist_node_created(n);
    return 0;
}

ssize_t file_read(struct file *f, void *buf, size_t n) {
    if (f->type == F_EVENTFD) {
        if (n < sizeof(uint64_t)) return -EINVAL;
        while (!f->eventfd_count) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            if (proc_signal_pending()) return -EINTR;
            sleep_on(f);
        }
        uint64_t value = f->eventfd_semaphore ? 1 : f->eventfd_count;
        f->eventfd_count -= value;
        memcpy(buf, &value, sizeof value);
        wakeup(f);
        return sizeof value;
    }
    if (f->type == F_PIPE_R) return pipe_read(f->pipe, buf, n);
    if (f->type == F_SOCKET) return sock_read(f, buf, n);
    if (f->type != F_NODE) return -EBADF;
    if (f->flags & O_PATH) return -EBADF;
    struct node *nd = f->node;
    if (S_ISDIR(nd->mode)) return -EISDIR;
    if (nd->proc_kind) {
        if ((f->flags & O_ACCMODE) == 1) return -EBADF;
        return procfs_read(f, buf, n);
    }
    switch (nd->dev) {
    case DEV_RANDOM: {
        kernel_random_fill(buf, n);
        return n;
    }
    case DEV_NULL: return 0;
    case DEV_KMSG: {
        size_t got = console_log_read(buf, n, f->off, 0);
        f->off += got;
        return got;
    }
    case DEV_ZERO: memset(buf, 0, n); return n;
    case DEV_PTMX: return pty_master_read(f, buf, n);
    case DEV_TTY: {
        int m = f->pty_minor ? f->pty_minor : tty_resolve(nd->minor);
        return m < 0 ? m : tty_read(m, buf, n, f->flags & O_NONBLOCK);
    }
    case DEV_FB: { ssize_t r = fb_read(f->off, buf, n); if (r > 0) f->off += r; return r; }
    case DEV_INPUT: return input_read(buf, n, f->flags & O_NONBLOCK);
    }
    if (!n || f->off >= nd->size) return 0;
    if (node_data_get(nd)) return -EIO;
    if (n > nd->size - f->off) n = nd->size - f->off;
    memcpy(buf, nd->data + f->off, n);
    f->off += n;
    node_data_put(nd);
    return n;
}
ssize_t file_write(struct file *f, const void *buf, size_t n) {
    if (f->type == F_EVENTFD) {
        if (n < sizeof(uint64_t)) return -EINVAL;
        uint64_t value;
        memcpy(&value, buf, sizeof value);
        if (value == UINT64_MAX) return -EINVAL;
        while (value > UINT64_MAX - 1 - f->eventfd_count) {
            if (f->flags & O_NONBLOCK) return -EAGAIN;
            if (proc_signal_pending()) return -EINTR;
            sleep_on(f);
        }
        f->eventfd_count += value;
        wakeup(f);
        return sizeof value;
    }
    if (f->type == F_PIPE_W) return pipe_write(f->pipe, buf, n);
    if (f->type == F_SOCKET) return sock_write(f, buf, n);
    if (f->type != F_NODE) return -EBADF;
    if (f->flags & O_PATH) return -EBADF;
    struct node *nd = f->node;
    if (S_ISDIR(nd->mode)) return -EISDIR;
    if (nd->proc_kind == PROCFS_TRIGGER) {
        if ((f->flags & O_ACCMODE) != 1) return -EBADF;
        if (proc_flags & VFS_MS_RDONLY) return -EROFS;
        return sysrq_write(buf, n);
    }
    if (nd->readonly || (!nd->dev && vfs_readonly(nd))) return -EROFS;
    switch (nd->dev) {
    case DEV_NULL: case DEV_ZERO: case DEV_RANDOM: return n;
    case DEV_PTMX: return pty_master_write(f, buf, n);
    case DEV_TTY: {
        int m = f->pty_minor ? f->pty_minor : tty_resolve(nd->minor);
        return m < 0 ? m : tty_write(m, buf, n);
    }
    case DEV_FB: return fb_write(f, buf, n);
    case DEV_INPUT: return -EINVAL;
    case DEV_KMSG: return -EPERM;
    }
    if (f->flags & O_APPEND) f->off = nd->size;
    ssize_t r = node_write(nd, f->off, buf, n);
    if (r > 0) {
        f->off += r;
        nd->mtime = clock_realtime_seconds();
        persist_touch(nd);
    }
    return r;
}
int pipe_hangup(struct file *f) { return f->type == F_PIPE_R && !f->pipe->writers; }
int file_readable(struct file *f) {
    if (f->type == F_EVENTFD) return f->eventfd_count != 0;
    if (f->type == F_EPOLL) return epoll_readable(f);
    if (f->type == F_PIPE_R) return f->pipe->rd != f->pipe->wr || !f->pipe->writers;
    if (f->type == F_SOCKET) return sock_readable(f);
    if (f->type == F_NODE && f->node->dev == DEV_TTY) {
        int m = f->pty_minor ? f->pty_minor : tty_resolve(f->node->minor);
        return m < 0 ? 1 : tty_readable(m);
    }
    if (f->type == F_NODE && f->node->dev == DEV_PTMX) return f->pty_minor && pty_master_ready(f);
    if (f->type == F_NODE && f->node->dev == DEV_INPUT) return input_readable();
    return 1;
}
int file_writable(struct file *f) {
    if (f->type == F_EVENTFD) return f->eventfd_count < UINT64_MAX - 1;
    if (f->type == F_PIPE_R || f->type == F_EPOLL) return 0;
    if (f->type == F_PIPE_W) return f->pipe->wr - f->pipe->rd < sizeof f->pipe->buf;
    if (f->type == F_SOCKET) return sock_writable(f);
    return 1;
}

/* ---- directories ---- */
static const char *child_name(const char *dir, const char *path) {
    size_t dl = strlen(dir);
    const char *name;
    if (dl == 1) { if (path[0] != '/' || !path[1]) return 0; name = path + 1; }
    else {
        if (strncmp(path, dir, dl) || path[dl] != '/' || !path[dl + 1]) return 0;
        name = path + dl + 1;
    }
    for (const char *s = name; *s; s++) if (*s == '/') return 0;
    return name;
}
int file_getdents(struct file *f, void *buf, size_t n) {
    if (f->type != F_NODE || !S_ISDIR(f->node->mode)) return -ENOTDIR;
    if (f->flags & O_PATH) return -EBADF;
    if (f->node->proc_pid && !proc_find(f->node->proc_pid)) return -ESRCH;
    if (!strcmp(f->node->path, "/proc")) procfs_refresh_pids();
    uint8_t *out = buf; size_t used = 0;
    for (;;) {
        const char *name = 0; uint32_t mode = S_IFDIR, ino = 1;
        size_t idx = f->off;
        if (idx == 0) name = ".";
        else if (idx == 1) name = "..";
        else {
            size_t k = idx - 2;
            while (k < MAXNODES) {
                if (nodes[k] && nodes[k]->covered == f->node->covered &&
                    (name = child_name(f->node->path, nodes[k]->path))) {
                    mode = nodes[k]->mode; ino = nodes[k]->ino; break;
                }
                k++;
            }
            if (k >= MAXNODES) break;
            idx = k + 2;
        }
        size_t nl = strlen(name), reclen = (19 + nl + 1 + 7) & ~7UL;
        if (used + reclen > n) { if (!used) return -EINVAL; break; }
        uint8_t *d = out + used;
        memset(d, 0, reclen);
        *(uint64_t *)d = ino;
        *(int64_t *)(d + 8) = idx + 1;
        *(uint16_t *)(d + 16) = reclen;
        d[18] = S_ISDIR(mode) ? 4 : S_ISLNK(mode) ? 10 : (mode & S_IFMT) == S_IFCHR ? 2 : 8;
        memcpy(d + 19, name, nl);
        used += reclen;
        f->off = idx + 1;
    }
    return used;
}

/* ---- initramfs ---- */
static int hex8(const uint8_t *s, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 8; i++) {
        char c = s[i];
        unsigned digit;
        if (c >= '0' && c <= '9') digit = c - '0';
        else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
        else return -1;
        v = (v << 4) | digit;
    }
    *out = v;
    return 0;
}
static int mkparents(const char *abs) {
    char tmp[PATH_MAX];
    strlcpy(tmp, abs, sizeof tmp);
    for (char *s = tmp + 1; *s; s++)
        if (*s == '/') {
            *s = 0;
            struct node *dir = node_find(tmp);
            if (!dir) dir = node_create(tmp, S_IFDIR | 0755);
            if (!dir) return -ENOMEM;
            if (!S_ISDIR(dir->mode)) return -ENOTDIR;
            *s = '/';
        }
    return 0;
}
/* node_create returns NULL for either a full table or an allocation failure. */
static int node_create_error(void) {
    for (int i = 0; i < MAXNODES; i++) if (!nodes[i]) return -ENOMEM;
    return -ENOSPC;
}
static void mkdev(const char *path, int dev, int minor) {
    struct node *n = node_find(path);
    if (!n) n = node_create(path, S_IFCHR | 0666);
    if (n) { n->dev = dev; n->minor = minor; n->mode = S_IFCHR | 0666; }
}

void vfs_init(void) {
    nodes = kmalloc(MAXNODES * sizeof *nodes);
    if (!nodes) panic("vfs: out of memory");
    memset(nodes, 0, MAXNODES * sizeof *nodes);
    node_create("/", S_IFDIR | 0755);
}

struct node *vfs_add(const char *abs, uint32_t mode, uint64_t size, uint32_t fs_ino, const struct fs_driver *fs) {
    struct node *n = node_find(abs);
    if (n && (n->data || n->data_refs)) return 0;
    if (!n) n = node_create(abs, mode);
    if (!n) return 0;
    n->mode = mode; n->size = size; n->fs = fs; n->fs_ino = fs_ino;
    n->data_state = (mode & S_IFMT) == S_IFREG && size > 0 ? NODE_DATA_UNLOADED : NODE_DATA_MEMORY;
    return n;
}
int node_data_get(struct node *n) {
    if (n->data_state == NODE_DATA_UNLOADED) {
        uint8_t *b = kmalloc(n->size);
        if (!b) return -ENOMEM;
        if (n->fs->read(n, b)) { kfree(b); return -EIO; }
        n->data = b;
        n->cap = n->size;
        n->data_state = n->unlinked ? NODE_DATA_MEMORY : NODE_DATA_CLEAN;
    } else if (n->data_state == NODE_DATA_CLEAN && !n->data_refs) {
        cache_remove(n);
    }
    n->data_refs++;
    return 0;
}

void node_data_put(struct node *n) {
    if (--n->data_refs || n->data_state != NODE_DATA_CLEAN) return;
    n->cache_prev = cache_last;
    if (cache_last) cache_last->cache_next = n;
    else cache_first = n;
    cache_last = n;
    cache_bytes += n->cap;
    size_t limit = heap_total_bytes() / 4;
    /* Keep the newest buffer between reads of a file larger than the cache
     * target. The allocator can still reclaim it when it needs space. */
    if (n->cap > limit) limit = n->cap;
    if (cache_bytes > limit) vfs_cache_reclaim(cache_bytes - limit);
}

struct node *vfs_put_node(const char *abs, uint32_t mode, const uint8_t *data, size_t size) {
    uint8_t *d = 0;
    if (size) {
        d = kmalloc(size);
        if (!d) return 0;
        memcpy(d, data, size);
    }
    struct node *n = node_find(abs);
    if (!n) {
        if (mkparents(abs)) { kfree(d); return 0; }
        n = node_create(abs, mode);
        if (!n) { kfree(d); return 0; }
    }
    node_free_data(n);
    n->data = d; n->cap = size; n->size = size;
    n->fs = 0; n->fs_ino = 0;
    n->mode = mode;
    n->base = 0;
    return n;
}

/* An initramfs with a BusyBox but no shell gets /bin/sh -> busybox, as `busybox --install -s` would
 * make it.  Without the link the first command, init, cannot start and the kernel panics. */
static void initramfs_shell_link(void) {
    struct node *sh = node_find("/bin/sh");
    struct node *bb = node_find("/bin/busybox");
    if (sh || !bb || (bb->mode & S_IFMT) != S_IFREG) return;
    static const char target[] = "busybox";
    struct node *n = node_create("/bin/sh", S_IFLNK | 0777);
    if (!n) { kprintf("vfs: initramfs: cannot create /bin/sh\n"); return; }
    n->data = (uint8_t *)target; n->size = sizeof target - 1; n->is_static = 1;
    kprintf("vfs: initramfs: /bin/sh was missing, linked to /bin/busybox\n");
}

/* Validate the entire embedded archive before making any entry visible. */
static int cpio_walk(const uint8_t *p, size_t remaining, int install) {
    int count = 0;
    for (;;) {
        uint32_t mode, fsz, nsz;
        if (remaining < 110 || memcmp(p, "070701", 6) ||
            hex8(p + 14, &mode) || hex8(p + 54, &fsz) || hex8(p + 94, &nsz))
            return -EINVAL;
        uint64_t header = (110ULL + nsz + 3) & ~3ULL;
        uint64_t payload = ((uint64_t)fsz + 3) & ~3ULL;
        if (!nsz || header + payload > remaining) return -EINVAL;
        const char *name = (const char *)p + 110;
        if (name[nsz - 1] || strlen(name) != nsz - 1) return -EINVAL;
        const uint8_t *data = p + header;
        p = data + payload;
        remaining -= header + payload;
        if (!strcmp(name, "TRAILER!!!")) {
            if (fsz) return -EINVAL;
            break;
        }
        while (name[0] == '.' && name[1] == '/') name += 2;
        while (name[0] == '/') name++;
        if (!name[0] || !strcmp(name, ".")) continue;
        if (strlen(name) >= PATH_MAX - 1) return -EINVAL;
        if (S_ISLNK(mode)) {
            if (!fsz || fsz >= PATH_MAX) return -EINVAL;
            for (uint32_t i = 0; i < fsz; i++) if (!data[i]) return -EINVAL;
        }
        for (const char *part = name; *part;) {
            const char *end = part;
            while (*end && *end != '/') end++;
            size_t len = end - part;
            if (!len || (part[0] == '.' && (len == 1 || (len == 2 && part[1] == '.'))))
                return -EINVAL;
            if (*end && !end[1]) return -EINVAL;
            part = *end ? end + 1 : end;
        }
        if (!install) continue;
        char abs[PATH_MAX];
        abs[0] = '/'; strlcpy(abs + 1, name, sizeof abs - 1);
        int r = mkparents(abs);
        if (r) return r == -ENOMEM ? node_create_error() : r;
        struct node *n = node_find(abs);
        if (!n) n = node_create(abs, mode);
        if (!n) return node_create_error();
        if ((n->mode & S_IFMT) != (mode & S_IFMT)) return -EINVAL;
        n->mode = mode;
        if ((mode & S_IFMT) == S_IFREG || S_ISLNK(mode)) { n->data = (uint8_t *)data; n->size = fsz; n->is_static = 1; }
        count++;
    }
    if (!install) return 0;
    kprintf("vfs: initramfs: %d entries\n", count);
    initramfs_shell_link();
    return 0;
}

void vfs_load_cpio(const void *cpio, size_t size) {
    int r = cpio_walk(cpio, size, 0);
    if (!r) r = cpio_walk(cpio, size, 1);
    if (r) panic("vfs: cannot load embedded initramfs (%d)", r);
}

void vfs_finish(void) {
    /* procfs owns this namespace even if a root image supplied a /proc tree. */
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i] && at_or_under(nodes[i]->path, "/proc")) node_unlink(nodes[i]);
    procfs_init();
    mkdev("/dev/console", DEV_TTY, TTY_SERIAL_MINOR); mkdev("/dev/ttyS0", DEV_TTY, TTY_SERIAL_MINOR);
    mkdev("/dev/tty", DEV_TTY, TTY_CTTY_MINOR); mkdev("/dev/tty0", DEV_TTY, TTY_ACTIVE_MINOR);
    for (int m = 1; m <= VT_SCREENS; m++) {
        char name[16];
        ksnprintf(name, sizeof name, "/dev/tty%d", m);
        mkdev(name, DEV_TTY, m);
    }
    if (!node_find("/dev/pts")) node_create("/dev/pts", S_IFDIR | 0755);
    mkdev("/dev/ptmx", DEV_PTMX, 0);
    mkdev("/dev/null", DEV_NULL, 0); mkdev("/dev/zero", DEV_ZERO, 0);
    mkdev("/dev/urandom", DEV_RANDOM, 0); mkdev("/dev/random", DEV_RANDOM, 0);
    mkdev("/dev/kmsg", DEV_KMSG, 0);
    struct node *kmsg = node_find("/dev/kmsg");
    if (kmsg) kmsg->mode = S_IFCHR | 0440;
    if (fb_primary()) { mkdev("/dev/fb0", DEV_FB, 0); struct node *fn = node_find("/dev/fb0"); if (fn) fn->size = fb_primary()->info.size; }
    if (!node_find("/dev")) node_create("/dev", S_IFDIR | 0755);
    if (!node_find("/dev/input")) node_create("/dev/input", S_IFDIR | 0755);
    mkdev("/dev/input/event0", DEV_INPUT, 0);
    struct node *tmp = node_find("/tmp");
    if (!tmp) node_create("/tmp", S_IFDIR | 01777);
    else tmp->mode = S_IFDIR | 01777;
}

/* ---- extra namespace operations ---- */
int node_is_empty_dir(struct node *d) {
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i] && nodes[i]->covered == d->covered && child_name(d->path, nodes[i]->path)) return 0;
    return 1;
}
int vfs_rename(const char *from, const char *to) {
    struct node *n = node_find(from);
    if (!n) return -ENOENT;
    if (!strcmp(from, to)) return 0;
    struct node *t = node_find(to);
    size_t fl = strlen(from);
    if (vfs_is_mountpoint(n) || (t && vfs_is_mountpoint(t))) return -EBUSY;
    if (n->mount != tmp_mount_for(to)) return -EXDEV;
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; i++)
        if (mounts[i].root && at_or_under(mounts[i].target, from)) return -EBUSY;
    if (S_ISDIR(n->mode) && !strncmp(to, from, fl) && to[fl] == '/') return -EINVAL;
    if (t) {
        if (S_ISDIR(t->mode) != S_ISDIR(n->mode)) return S_ISDIR(t->mode) ? -EISDIR : -ENOTDIR;
        if (S_ISDIR(t->mode) && !node_is_empty_dir(t)) return -ENOTEMPTY;
    }
    struct rename_path {
        struct rename_path *next;
        struct node *node;
        char *path;
    } *paths = 0;
    int r = 0;
    size_t tl = strlen(to);
    for (int i = 0; i < MAXNODES; i++) {
        struct node *c = nodes[i];
        if (!c || c->covered || (c != n && !(S_ISDIR(n->mode) && !strncmp(c->path, from, fl) && c->path[fl] == '/'))) continue;
        size_t len = tl + strlen(c->path + fl) + 1;
        if (len > PATH_MAX) { r = -ENAMETOOLONG; break; }
        struct rename_path *move = kmalloc(sizeof *move);
        char *path = kmalloc(len);
        if (!move || !path) {
            kfree(move); kfree(path);
            r = -ENOMEM;
            break;
        }
        memcpy(path, to, tl);
        strlcpy(path + tl, c->path + fl, len - tl);
        move->node = c; move->path = path;
        move->next = paths;
        paths = move;
    }
    if (!r && t) node_unlink(t);
    while (paths) {
        struct rename_path *move = paths;
        paths = move->next;
        if (r) kfree(move->path);
        else {
            persist_moved(move->node);
            kfree(move->node->path);
            move->node->path = move->path;
        }
        kfree(move);
    }
    if (!r && !n->mount) persist_renamed(from, to);
    return r;
}
int vfs_symlink(const char *target, const char *abs) {
    if (node_find(abs)) return -EEXIST;
    struct node *n = node_create(abs, S_IFLNK | 0777);
    if (!n) return -ENOMEM;
    size_t l = strlen(target);
    int r = node_reserve(n, l + 1);
    if (r) { node_unlink(n); return r; }
    memcpy(n->data, target, l); n->size = l;
    persist_node_created(n);
    return 0;
}

int vfs_mknod(const char *path, uint32_t mode, uint32_t device) {
    if (node_find(path)) return -EEXIST;
    unsigned type = mode & S_IFMT;
    int dev = DEV_NONE, tty_minor = 0;
    if (type == S_IFCHR) {
        if (!at_or_under(path, "/dev") || tmp_mount_for(path)) return -EPERM;
        unsigned major = (device >> 8) & 0xfff;
        unsigned minor = (device & 0xff) | ((device >> 12) & 0xfff00);
        if (major == 1 && minor == 3) dev = DEV_NULL;
        if (major == 1 && minor == 5) dev = DEV_ZERO;
        if (major == 1 && (minor == 8 || minor == 9)) dev = DEV_RANDOM;
        if (major == 1 && minor == 11) dev = DEV_KMSG;
        if (major == 5 && minor == 0) { dev = DEV_TTY; tty_minor = TTY_CTTY_MINOR; }
        if (major == 5 && minor == 1) { dev = DEV_TTY; tty_minor = TTY_SERIAL_MINOR; }
        if (major == 4 && minor <= VT_SCREENS) {
            dev = DEV_TTY;
            tty_minor = minor ? minor : TTY_ACTIVE_MINOR;
        }
        if (!dev) return -ENODEV;
    } else if (type && type != S_IFREG) {
        return -EOPNOTSUPP;
    }
    struct node *n = node_create(path, (dev ? S_IFCHR : S_IFREG) | (mode & 07777));
    if (!n) return -ENOMEM;
    n->dev = dev;
    n->minor = tty_minor;
    persist_node_created(n);
    return 0;
}

/* ---- runtime mounts ---- */
static int mount_number(const char *s, unsigned base, size_t *out, int size_option) {
    size_t value = 0, scale = 1;
    const char *start = s;
    while (*s >= '0' && (unsigned)(*s - '0') < base) {
        unsigned digit = *s++ - '0';
        if (value > (SIZE_MAX - digit) / base) return -EINVAL;
        value = value * base + digit;
    }
    if (s == start) return -EINVAL;
    if (*s) {
        if (base != 10 || s[1]) return -EINVAL;
        switch (*s) {
        case 'k': case 'K': scale = 1024; break;
        case 'm': case 'M': scale = 1024 * 1024; break;
        case 'g': case 'G': scale = 1024 * 1024 * 1024; break;
        case '%':
            if (!size_option || value > 100) return -EINVAL;
            *out = pmm_total_count() * PAGE_SIZE / 100 * value;
            return 0;
        default: return -EINVAL;
        }
    }
    if (value > SIZE_MAX / scale) return -EINVAL;
    *out = value * scale;
    return 0;
}

static int tmpfs_options(char *data, size_t *mode, size_t *bytes, size_t *inodes) {
    for (char *option = data; *option;) {
        char *next = option;
        while (*next && *next != ',') next++;
        if (*next) *next++ = 0;
        int r;
        if (!strncmp(option, "mode=", 5)) {
            r = mount_number(option + 5, 8, mode, 0);
            if (*mode > 07777) return -EINVAL;
        } else if (!strncmp(option, "size=", 5)) {
            r = mount_number(option + 5, 10, bytes, 1);
        } else if (!strncmp(option, "nr_inodes=", 10)) {
            r = mount_number(option + 10, 10, inodes, 0);
        } else {
            return -EINVAL;
        }
        if (r) return r;
        option = next;
    }
    return 0;
}

int vfs_mount_pseudo(const char *target, const char *type, const char *source,
                     unsigned long flags, char *data) {
    const unsigned long supported = VFS_MS_RDONLY | VFS_MS_NOSUID | VFS_MS_NODEV |
        VFS_MS_NOEXEC | VFS_MS_REMOUNT | VFS_MS_NOATIME | VFS_MS_NODIRATIME | VFS_MS_SILENT |
        VFS_MS_RELATIME | VFS_MS_STRICTATIME;
    if (flags & ~supported) return -EOPNOTSUPP;
    struct node *dir = node_find(target);
    if (!dir) return -ENOENT;
    if (!S_ISDIR(dir->mode)) return -ENOTDIR;
    if (!strcmp(type, "proc")) {
        if (strcmp(target, "/proc") || *data) return -EINVAL;
        proc_flags = (flags & ~VFS_MS_REMOUNT) | VFS_MS_NOSUID | VFS_MS_NODEV | VFS_MS_NOEXEC;
        strlcpy(proc_source, source, sizeof proc_source);
        return 0;
    }
    if (flags & VFS_MS_REMOUNT) return -EOPNOTSUPP;
    if (strcmp(type, "tmpfs")) return -ENODEV;
    if (!strcmp(target, "/") || !strcmp(target, "/dev") ||
        at_or_under(target, "/proc")) return -EBUSY;

    struct tmp_mount *mount = 0;
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; i++) {
        if (!mounts[i].root) {
            if (!mount) mount = &mounts[i];
        } else if (at_or_under(target, mounts[i].target) ||
                   at_or_under(mounts[i].target, target)) {
            return -EBUSY;
        }
    }
    if (!mount) return -ENOSPC;
    size_t mode = 01777, bytes = pmm_total_count() * PAGE_SIZE / 2, inodes = MAXNODES;
    int r = tmpfs_options(data, &mode, &bytes, &inodes);
    if (r) return r;
    strlcpy(mount->target, target, sizeof mount->target);
    strlcpy(mount->source, source, sizeof mount->source);
    mount->flags = flags;
    mount->size_limit = bytes ? bytes : SIZE_MAX;
    mount->inode_limit = inodes ? inodes : MAXNODES;
    mount->root = node_create(target, S_IFDIR | mode);
    if (!mount->root) {
        memset(mount, 0, sizeof *mount);
        return -ENOSPC;
    }
    for (int i = 0; i < MAXNODES; i++)
        if (nodes[i] && nodes[i] != mount->root && at_or_under(nodes[i]->path, target))
            nodes[i]->covered = 1;
    return 0;
}

int vfs_unmount_pseudo(const char *target, int flags) {
    if (flags & ~8) return -EOPNOTSUPP;  /* UMOUNT_NOFOLLOW is handled during lookup */
    if (!strcmp(target, "/") || !strcmp(target, "/proc")) return -EBUSY;
    struct tmp_mount *mount = tmp_mount_for(target);
    if (!mount || strcmp(target, mount->target)) return -EINVAL;
    if (mount->open_files) return -EBUSY;
    for (int i = 0; i < NPROC; i++)
        if (ptable[i].state != P_UNUSED && ptable[i].state != P_ZOMBIE &&
            at_or_under(ptable[i].cwd, target)) return -EBUSY;
    for (int i = 0; i < MAXNODES; i++) {
        struct node *n = nodes[i];
        if (!n) continue;
        if (n->mount == mount) {
            nodes[i] = 0;
            node_free(n);
        } else if (n->covered && at_or_under(n->path, target)) {
            n->covered = 0;
        }
    }
    memset(mount, 0, sizeof *mount);
    return 0;
}

int vfs_is_mountpoint(const struct node *n) {
    return (n->mount && n->mount->root == n) ||
           !strcmp(n->path, "/proc") || !strcmp(n->path, "/");
}

int vfs_same_mount(const struct node *n, const char *path) {
    return n->mount == tmp_mount_for(path);
}

int vfs_noexec(const struct node *n) {
    if (n->mount) return !!(n->mount->flags & VFS_MS_NOEXEC);
    return at_or_under(n->path, "/proc");
}

void vfs_statfs(const struct node *n, struct vfs_statfs *info) {
    memset(info, 0, sizeof *info);
    info->block_size = info->fragment_size = PAGE_SIZE;
    info->name_max = PATH_MAX - 1;
    const unsigned long stat_flags = VFS_MS_RDONLY | VFS_MS_NOSUID | VFS_MS_NODEV | VFS_MS_NOEXEC;
    if (n && n->mount) {
        const struct tmp_mount *mount = n->mount;
        size_t bytes = mount->size_limit;
        if (bytes == SIZE_MAX) bytes = pmm_total_count() * PAGE_SIZE;
        info->type = 0x01021994; /* TMPFS_MAGIC */
        info->blocks = bytes / PAGE_SIZE + (bytes % PAGE_SIZE != 0);
        info->blocks_free = info->blocks_available =
            mount->bytes < bytes ? (bytes - mount->bytes) / PAGE_SIZE : 0;
        info->files = mount->inode_limit > MAXNODES ? MAXNODES : mount->inode_limit;
        info->files_free = info->files - mount->inodes;
        info->flags = mount->flags & stat_flags;
    } else if (n && at_or_under(n->path, "/proc")) {
        info->type = 0x9fa0; /* PROC_SUPER_MAGIC */
        info->flags = proc_flags & stat_flags;
    } else {
        info->type = root_fstype[0] == 'e' ? 0xef53 : 0x858458f6;
        info->blocks = 262144;
        info->blocks_free = info->blocks_available = 200000;
        info->files = 100000;
        info->files_free = 80000;
        info->flags = root_flags & stat_flags;
    }
}

static void mount_escape(char *out, const char *in) {
    for (; *in; in++) {
        switch (*in) {
        case ' ':   memcpy(out, "\\040", 4); out += 4; break;
        case '\t':  memcpy(out, "\\011", 4); out += 4; break;
        case '\n':  memcpy(out, "\\012", 4); out += 4; break;
        case '\\': memcpy(out, "\\134", 4); out += 4; break;
        default: *out++ = *in; break;
        }
    }
    *out = 0;
}

static size_t mount_line(char *out, size_t len, int detailed, unsigned id,
                         const char *source, const char *path, const char *type,
                         unsigned long flags) {
    char src[PATH_MAX * 4], target[PATH_MAX * 4], options[80];
    mount_escape(src, source);
    mount_escape(target, path);
    ksnprintf(options, sizeof options, "%s%s%s%s%s%s%s%s",
              flags & VFS_MS_RDONLY ? "ro" : "rw",
              flags & VFS_MS_NOSUID ? ",nosuid" : "", flags & VFS_MS_NODEV ? ",nodev" : "",
              flags & VFS_MS_NOEXEC ? ",noexec" : "", flags & VFS_MS_NOATIME ? ",noatime" : "",
              flags & VFS_MS_NODIRATIME ? ",nodiratime" : "",
              flags & VFS_MS_RELATIME ? ",relatime" : "",
              flags & VFS_MS_STRICTATIME ? ",strictatime" : "");
    if (detailed)
        return ksnprintf(out, len, "%u 1 0:%u / %s %s - %s %s %s\n",
                         id, id, target, options, type, src, options);
    return ksnprintf(out, len, "%s %s %s %s 0 0\n", src, target, type, options);
}

char *vfs_mount_report(int detailed) {
    size_t cap = 512;
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; i++)
        if (mounts[i].root)
            cap += 4 * (strlen(mounts[i].source) + strlen(mounts[i].target)) + 224;
    cap += 4 * strlen(proc_source);
    char *buf = kmalloc(cap);
    if (!buf) return 0;
    size_t n = mount_line(buf, cap, detailed, 1, root_fstype, "/", root_fstype, root_flags);
    n += mount_line(buf + n, cap - n, detailed, 2, proc_source, "/proc", "proc", proc_flags);
    for (size_t i = 0; i < sizeof mounts / sizeof mounts[0]; i++)
        if (mounts[i].root)
            n += mount_line(buf + n, cap - n, detailed, i + 3, mounts[i].source,
                            mounts[i].target, "tmpfs", mounts[i].flags);
    return buf;
}
