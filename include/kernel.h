#pragma once
#include <stdint.h>
#include <stddef.h>
#include <stdarg.h>
#include "arch.h"
#include "board.h"
#include "smp.h"
#include "ipc.h"

typedef long ssize_t;
typedef long off_t;

#define HZ 100
#define VERSION "0.7"
#define VERNAME "ras"

#define EPERM 1
#define ENOENT 2
#define ESRCH 3
#define EINTR 4
#define EIO 5
#define E2BIG 7
#define ENOEXEC 8
#define EBADF 9
#define ECHILD 10
#define EAGAIN 11
#define ENOMEM 12
#define EACCES 13
#define EFAULT 14
#define EBUSY 16
#define EEXIST 17
#define EXDEV 18
#define ENODEV 19
#define ENOTDIR 20
#define EISDIR 21
#define EINVAL 22
#define EMFILE 24
#define ENOTTY 25
#define ENXIO 6
#define ESPIPE 29
#define EPIPE 32
#define ERANGE 34
#define ENAMETOOLONG 36
#define ENOSYS 38
#define ENOTEMPTY 39
#define ENOSPC 28
#define EROFS 30
#define ELOOP 40
#define ENOTSOCK 88
#define EDESTADDRREQ 89
#define EMSGSIZE 90
#define EPROTOTYPE 91
#define ENOPROTOOPT 92
#define EPROTONOSUPPORT 93
#define ESOCKTNOSUPPORT 94
#define EOPNOTSUPP 95
#define EAFNOSUPPORT 97
#define EADDRINUSE 98
#define EADDRNOTAVAIL 99
#define ENETDOWN 100
#define ENETUNREACH 101
#define ECONNABORTED 103
#define ECONNRESET 104
#define ENOBUFS 105
#define EISCONN 106
#define ENOTCONN 107
#define ESHUTDOWN 108
#define ECONNREFUSED 111
#define EHOSTUNREACH 113
#define EALREADY 114
#define EINPROGRESS 115

#define S_IFMT  0170000
#define S_IFSOCK 0140000
#define S_IFDIR 0040000
#define S_IFREG 0100000
#define S_IFLNK 0120000
#define S_IFCHR 0020000
#define S_IFIFO 0010000
#define S_ISDIR(m) (((m) & S_IFMT) == S_IFDIR)
#define S_ISLNK(m) (((m) & S_IFMT) == S_IFLNK)

#define O_ACCMODE 3
#define O_RDWR    2
#define O_CREAT   0x40
#define O_EXCL    0x80
#define O_TRUNC   0x200
#if ARCH_AARCH64
#define O_DIRECTORY 0x4000
#define O_NOFOLLOW  0x8000
#else
#define O_DIRECTORY 0x10000
#define O_NOFOLLOW  0x20000
#endif
#define O_PATH 0x200000
#define O_CLOEXEC 0x80000
#define O_APPEND  0x400
#define O_NOCTTY 0x100
#define O_NONBLOCK 0x800

#define PATH_MAX 256

/* Resource budgets.  The default is the full profile (desktop-sized limits).  Build with
 * PROFILE=tiny (env/tiny) to fit a 1 MiB machine: every static table below shrinks, and the
 * physical frame bitmap, kernel heap and kernel log are sized from these numbers. */
#ifdef CHI_TINY
#define NPROC 8
#define NOFILE 16
#define NVMA 24
#define KSTACK_SIZE 8192
#define STACK_SIZE (24 * 1024)
#define KLOG_SIZE 4096
#define NPORT 12
#define EVQ 64
#define CHI_HEAP_MAX (160UL << 10)
#else
#define NPROC 64
#define NOFILE 32
#define NVMA 256                           /* shared libraries and desktop clients */
#define KSTACK_SIZE 16384
#define STACK_SIZE (128 * 1024)
#define KLOG_SIZE 16384
#define NPORT 32
#define EVQ 256
#define CHI_HEAP_MAX (128UL << 20)
#endif
#if ARCH_X86
#define USER_STACK_TOP 0xBFFFF000UL
#define MMAP_BASE      0x40000000UL
#elif ARCH_X86_64
#define USER_STACK_TOP 0x00007FFFFFFFF000UL
#define MMAP_BASE      0x0000002000000000UL
#else
#define USER_STACK_TOP 0x00007FFFFFFFF000UL
#define MMAP_BASE      0x0000002000000000UL
#endif

#define MAX_PROC_CAPS 8
struct proc_cap {
    uint32_t type;
    uintptr_t base;
    size_t size;
};

void *memset(void *, int, size_t);
void *memcpy(void *, const void *, size_t);
void *memmove(void *, const void *, size_t);
int memcmp(const void *, const void *, size_t);
size_t strlen(const char *);
int strcmp(const char *, const char *);
int strncmp(const char *, const char *, size_t);
size_t strlcpy(char *, const char *, size_t);
size_t strlcat(char *, const char *, size_t);
char *strrchr(const char *, int);
void kprintf(const char *fmt, ...);
void kvprintf(const char *fmt, __builtin_va_list ap);
int ksnprintf(char *buf, size_t n, const char *fmt, ...);
int kvsnprintf(char *buf, size_t n, const char *fmt, va_list ap);
void panic(const char *fmt, ...) __attribute__((noreturn));
int hardware_random_word(uint64_t *out);
void kernel_random_fill(void* buf, size_t n);
void stack_guard_init(void);

int kstrcasecmp(const char *a, const char *b);
void cfg_load(const char *text, size_t len);
const char *cfg_get(const char *section, const char *key, const char *def);
int cfg_foreach(const char *section, void (*cb)(const char *key, const char *val, void *ctx), void *ctx);
void cmdline_set(const char *s);
const char *cmdline_get(const char *key);
const char *cmdline_raw(void);
const char *kernel_hostname(void);

void pmm_init(uintptr_t start, uintptr_t end);
size_t pmm_add_range(uintptr_t start, uintptr_t end);   /* more usable RAM, e.g. PSRAM: frames added */
uintptr_t pmm_alloc(void);
int pmm_retain(uintptr_t pa);
void pmm_free(uintptr_t pa);
size_t pmm_free_count(void);
size_t pmm_total_count(void);
extern uint64_t pmm_allocated_pages, pmm_freed_pages;
void heap_init(void *base, size_t size);
void heap_add_region(void *base, size_t size);          /* a second kernel-heap region */
size_t heap_total_bytes(void);
size_t heap_free_bytes(void);
void *kmalloc(size_t n);
void kfree(void *p);
void *krealloc(void *p, size_t n);

enum { P_UNUSED, P_EMBRYO, P_RUNNABLE, P_RUNNING, P_SLEEPING, P_ZOMBIE };

enum { VMA_RAM, VMA_DEVICE_RW, VMA_DEVICE_RO, VMA_FB_RW };
enum anon_kind { ANON_NONE, ANON_PRIVATE, ANON_SHARED };
struct vma { uintptr_t start, end; int dev, noexec, anon; };   /* device pages are never freed to the PMM */
struct mm {
    int refs;
    uintptr_t root;
    struct vma vma[NVMA];
    int nvma;
    uintptr_t brk_start, brk_end, mmap_next;
    uintptr_t arg_start, arg_end, env_end;
    uintptr_t code_start, code_end, data_start, data_end, stack_start;
};
struct file;
struct filetab { int refs; struct file *f[NOFILE]; };

struct signal_action {
    uintptr_t handler;
    unsigned long flags;
    uintptr_t restorer;
    uint64_t mask;
};
struct signal_frame;
#define SIG_BIT(sig) (1ULL << ((sig) - 1))
#define SIG_UNMASKABLE (SIG_BIT(9) | SIG_BIT(19))
#define SA_SIGINFO 0x00000004UL
#define SA_RESTORER 0x04000000UL
#define SA_ONSTACK 0x08000000UL
#define SA_NODEFER 0x40000000UL
#define SA_RESETHAND 0x80000000UL

struct proc {
    int pid, ppid, pgid, sid, state, killed, exit_status, umask;
    int last_cpu;
    uint64_t start_tick, user_time, system_time, child_user_time, child_system_time;
    int vfork_waiting;
    uint64_t alarm_deadline, alarm_interval;
    int tgid;                /* thread group: the pid of the group leader (getpid) */
    int is_thread;           /* a clone(CLONE_THREAD) thread: not a child for wait4 */
    uintptr_t clear_child_tid;   /* CLONE_CHILD_CLEARTID / set_tid_address: zeroed and woken on exit */
    uintptr_t rseq_area;     /* rseq(2) registration: the thread's struct rseq, 0 = not registered */
    uint32_t rseq_len, rseq_sig;
    uint64_t futex_deadline; /* timed FUTEX_WAIT: wake at this tick */
    int futex_woken;         /* set by FUTEX_WAKE */
    int ctty;                /* controlling terminal: minor + 1, 0 = none */
    uint32_t cloexec;
    void *chan;
    struct mm *mm;           /* shared by the threads of a group */
    uint8_t *kstack;
    uintptr_t ksp;
    struct trapframe *tf;
    struct filetab *ft;      /* open files, shared by the threads of a group */
    char cwd[PATH_MAX];
    char exe[PATH_MAX];
    struct signal_action sigactions[65];
    uint64_t sigmask, sigpending, suspend_saved_mask;
    int sigsuspended;
    struct signal_frame *sigframe;
    unsigned sigdepth;
    struct arch_uctx uctx;
    char name[16];
    /* IPC: a blocked ipc_call() waits for its reply here */
    int ipc_waiting, ipc_have_reply, ipc_wait_port;
    struct chi_ipc_msg ipc_rep;
    /* Hybrid driver capabilities */
    int is_driver_loader;
    int driver_bootstrap;
    int is_fb_server;
    int ncaps;
    struct proc_cap caps[MAX_PROC_CAPS];
    uint32_t fsuid;
    uint32_t fsgid;
    int pdeathsig;          /* Parent death signal */
    int dumpable;           /* Core dump / ptrace security flag */
    int no_new_privs;       /* No new privileges flag */
    uint64_t timer_slack;   /* Timer slack in nanoseconds/microseconds */
};
extern struct proc ptable[NPROC];
extern volatile uint64_t ticks;
void clock_set_boot_epoch(uint64_t seconds);
uint64_t clock_realtime_seconds(void);
uint64_t clock_boot_seconds(void);
uint64_t cputime_counter(void);
uint64_t cputime_ticks(uint64_t time);
uint64_t uptime_ticks(void);
void cputime_init(uint64_t frequency);
void cputime_kernel(void);
void cputime_idle(void);
void cputime_return(void);
void cputime_sample(int from_user);

/* Hybrid driver subsystem */
int  cap_check(struct proc *p, uint32_t type, uintptr_t val1, size_t val2);
long cap_grant(int pid, uint32_t type, uintptr_t val1, size_t val2);
long dev_mmap_phys(uintptr_t phys, size_t len);
long dev_irq_claim(unsigned irq);
long dev_irq_wait(unsigned irq);
long dev_info_query(int type, void *uinfo);
void dev_driver_cleanup(struct proc *p);
void rseq_publish(struct proc *p, int cpu);     /* called when p is scheduled in on CPU cpu */

void sched_init(void);
void scheduler(void) __attribute__((noreturn));
void yield(void);
void sleep_on(void *chan);
void wakeup(void *chan);
struct proc *proc_alloc(void);
void proc_exit(int wstatus) __attribute__((noreturn));
int  proc_fork(struct trapframe *tf);
int  proc_vfork(struct trapframe *tf, uintptr_t stack);
int  proc_exec(struct proc *p, const char *path, char **kargv, char **kenvp, struct trapframe *tf);
int  proc_wait(int pid, uintptr_t ustatus, int options);
int  proc_kill(int pid, int sig);
void proc_signal(struct proc *p, int sig);
void timer_tick(int from_user);
extern int init_pid;
int  proc_spawn_init(const char *path, char **argv, char **envp, const char *console);
int  proc_spawn_driver_loader(const char *console);
void init_exited(int wstatus);
int  proc_signal_pending(void);
void proc_user_return(struct trapframe *tf);
int  proc_sigreturn(struct trapframe *tf);
int  proc_spawn_console(const char *path, char **argv, char **envp, const char *console);
int  proc_thread(struct trapframe *tf, unsigned long flags, uintptr_t stack, uintptr_t tls, uintptr_t ctid);
void proc_exit_group(int wstatus) __attribute__((noreturn));
int  proc_kill_tid(int tgid, int tid, int sig);
int  proc_may_control(const struct proc *target);
int  proc_visible(const struct proc *p);
struct proc *proc_find(int pid);
struct proc_counts { unsigned running, total; };
struct proc_counts proc_counts(void);
extern unsigned proc_loadavg[3];  /* units of 1/2048 */
extern unsigned proc_last_pid;
extern uint64_t proc_created, sched_switches;
void mm_put(struct mm *m);
void *futex_key(struct mm *m, uintptr_t uaddr);
int  futex_wake_key(void *key, int n);
#ifndef ETIMEDOUT
#define ETIMEDOUT 110
#endif

int mm_map_anon(struct mm *mm, uintptr_t va, size_t len, int prot, int kind);
int  mm_map(struct mm *mm, uintptr_t va, size_t len);
int  mm_map_prot(struct mm *mm, uintptr_t va, size_t len, int prot);
int  mm_map_noexec(struct mm *mm, uintptr_t va, size_t len, int prot);
int  mm_map_dev(struct mm *mm, uintptr_t va, size_t len, uintptr_t pa);
int  mm_map_fb(struct mm *mm, uintptr_t va, size_t len, uintptr_t pa, int prot, int writable);
int  mm_protect(struct mm *mm, uintptr_t va, size_t len, int prot);
void mm_free(struct mm *mm);
int  mm_unmap(struct mm *mm, uintptr_t va, size_t len);
int mm_detach_empty_tables(uintptr_t root, uintptr_t va, unsigned levels, uint64_t address_mask,
                           uintptr_t detached[3]);
int  mm_copyout(struct mm *mm, uintptr_t va, const void *src, size_t len);
int  mm_load_bytes(struct mm *mm, uintptr_t va, const void *src, size_t len);
int  mm_user_write(struct mm *mm, uintptr_t va, size_t len);
size_t mm_read_ram(const struct mm *mm, uintptr_t va, void *dst, size_t len);
int  uok(uintptr_t va, size_t len);
int  uwok(uintptr_t va, size_t len);
int  ustrcpy(char *dst, uintptr_t usrc, size_t max);

enum { DEV_NONE, DEV_NULL, DEV_ZERO, DEV_TTY, DEV_FB, DEV_INPUT, DEV_RANDOM, DEV_KMSG, DEV_PTMX };
enum node_data_state { NODE_DATA_MEMORY, NODE_DATA_UNLOADED, NODE_DATA_CLEAN };
struct tmp_mount;
enum { PROCFS_NONE, PROCFS_TRIGGER };
struct node {
    char *path; uint32_t mode; int dev;
    int minor;       /* DEV_TTY: which terminal (serial, screen N, or a TTY_*_MINOR alias) */
    uint8_t *data; size_t size, cap; int is_static;
    uint32_t ino, mtime;
    const struct fs_driver *fs; uint32_t fs_ino;
    enum node_data_state data_state;
    unsigned data_refs;
    struct node *cache_prev, *cache_next;
    int refs;        /* open file descriptions that use this node */
    int unlinked;    /* removed from the tree; freed when the last open file closes */
    int base;        /* 1 = unchanged since the disk was mounted (never written to the log) */
    int readonly;    /* mounted read-only (FAT volumes): writes, creates and removals fail with EROFS */
    int unflushed;   /* contents changed since they were last written to the persistence log */
    struct tmp_mount *mount;
    int covered;
    int proc_kind, proc_pid;
};

#define VFS_MS_RDONLY     1UL
#define VFS_MS_NOSUID     2UL
#define VFS_MS_NODEV      4UL
#define VFS_MS_NOEXEC     8UL
#define VFS_MS_REMOUNT    32UL
#define VFS_MS_NOATIME    1024UL
#define VFS_MS_NODIRATIME 2048UL
#define VFS_MS_SILENT     32768UL
#define VFS_MS_RELATIME   (1UL << 21)
#define VFS_MS_STRICTATIME (1UL << 24)

int vfs_mount_pseudo(const char *target, const char *type, const char *source,
                     unsigned long flags, char *data);
int vfs_unmount_pseudo(const char *target, int flags);
int vfs_is_mountpoint(const struct node *n);
int vfs_same_mount(const struct node *n, const char *path);
int vfs_noexec(const struct node *n);
int vfs_readonly(const struct node *n);
int vfs_emergency_remount(void);
int vfs_readlink(const struct node *n, char *target);
int vfs_proc_access(const struct node *n, int mode);
struct vfs_statfs {
    uint64_t type, block_size, blocks, blocks_free, blocks_available;
    uint64_t files, files_free;
    int32_t fsid[2];
    uint64_t name_max, fragment_size, flags, spare[4];
};
void vfs_statfs(const struct node *n, struct vfs_statfs *info);
char *vfs_mount_report(int detailed);
int vfs_truncate(struct node *n, size_t size);
int vfs_copy_contents(struct node *dst, struct node *src);
int vfs_mknod(const char *path, uint32_t mode, uint32_t device);
struct fs_driver {
    const char *name;
    /* Mount within [base_lba, limit_lba); return -ENOENT for an unrecognized
     * volume. On success publish the exclusive filesystem end and journal ID. */
    int (*mount)(uint64_t base_lba, uint64_t limit_lba, uint64_t *end_lba, uint64_t *fsid);
    int (*read)(struct node *n, void *buf);
};
extern const struct fs_driver ext_driver;
enum { F_NODE = 1, F_PIPE_R, F_PIPE_W, F_SOCKET, F_EPOLL, F_EVENTFD };
struct pipe;
struct socket;
struct file {
    int type, refs, flags, pty_minor, fb_writing;
    struct node *node;
    size_t off;
    struct pipe *pipe;
    struct socket *sock;
    struct epoll *epoll;
    uint64_t eventfd_count;
    int eventfd_semaphore;
    uint8_t *proc_data;
    size_t proc_size;
};

void vfs_init(void);
struct vfs_mount_snapshot;
struct vfs_mount_snapshot *vfs_mount_snapshot(void);
void vfs_mount_finish(struct vfs_mount_snapshot *snapshot, int rollback);
int  vfs_ready(void);                                  /* 1 once vfs_init has run */                                   /* empty tree with "/" */
void vfs_load_cpio(const void *cpio, size_t size);     /* import an initramfs */
void vfs_finish(void);                                 /* /dev, /tmp */
struct node *vfs_add(const char *abs, uint32_t mode, uint64_t size, uint32_t fs_ino, const struct fs_driver *fs);
/* Hold file data across allocations and release it after the last use. */
int  node_data_get(struct node *n);
void node_data_put(struct node *n);
size_t vfs_cache_bytes(void);
size_t vfs_cache_reclaim(size_t bytes);
int  blk_mount_root(int part);                         /* block.c: 0 = auto */
int  vfs_resolve(const char *in, int follow_last, char *out);
struct node *node_find(const char *abs);
struct node *node_create(const char *abs, uint32_t mode);
int  node_unlink(struct node *n);
int  vfs_open(const char *path, int flags, int mode, struct file **out);
struct file *epoll_new(void);
void epoll_forget(struct file *f);
void epoll_refresh(void);
int pipe_hangup(struct file *f);
int epoll_readable(struct file *f);
long epoll_control(struct file *epfd, int op, int fd, struct file *f, uintptr_t arg);
long epoll_wait_events(struct file *f, uintptr_t out, int max, int ms, uintptr_t mask, size_t size);
struct file *file_dup(struct file *f);
int  file_close(struct file *f);
ssize_t file_read(struct file *f, void *buf, size_t n);
ssize_t file_write(struct file *f, const void *buf, size_t n);
int  file_readable(struct file *f);
int  file_writable(struct file *f);
int  file_getdents(struct file *f, void *buf, size_t n);
int  pipe_create(struct file **r, struct file **w);
int  node_is_empty_dir(struct node *d);
int  vfs_rename(const char *from, const char *to);
int  vfs_symlink(const char *target, const char *abs);

void vfs_init(void);
void vfs_load_cpio(const void *cpio, size_t size);
void vfs_finish(void);
struct node *vfs_add(const char *abs, uint32_t mode, uint64_t size, uint32_t fs_ino, const struct fs_driver *fs);
int  blk_mount_root(int part);
int  vfs_resolve(const char *in, int follow_last, char *out);
struct node *node_find(const char *abs);
struct node *node_create(const char *abs, uint32_t mode);
int  node_unlink(struct node *n);
int  vfs_open(const char *path, int flags, int mode, struct file **out);
struct file *file_dup(struct file *f);
int  file_close(struct file *f);
ssize_t file_read(struct file *f, void *buf, size_t n);
ssize_t file_write(struct file *f, const void *buf, size_t n);
int  file_readable(struct file *f);
int  file_writable(struct file *f);
int  file_getdents(struct file *f, void *buf, size_t n);
int  pipe_create(struct file **r, struct file **w);
int  node_is_empty_dir(struct node *d);
int  vfs_rename(const char *from, const char *to);
int  vfs_symlink(const char *target, const char *abs);
int  vfs_each_node(int (*fn)(struct node *, void *), void *ctx);   /* stops at the first nonzero result */
void vfs_mark_base(void);                                          /* current tree is the disk image */
struct node *vfs_put_node(const char *abs, uint32_t mode, const uint8_t *data, size_t size);
void kernel_poweroff(void) __attribute__((noreturn));              /* flush persistent state, then power off */

/* persist.c: changes that survive reboot (see the comment at the top of that file) */
void persist_attach_fs(uint64_t occupied_end, uint64_t fsid);
void persist_touch(struct node *n);
void persist_node_created(struct node *n);
void persist_deleted(const char *abs);
void persist_renamed(const char *from, const char *to);
void persist_moved(struct node *n);
void persist_chmod(struct node *n);
int  persist_flush(struct node *n);
int  persist_sync_all(void);

void procfs_init(void);
void procfs_refresh_pids(void);
int procfs_readlink(const struct node *n, char *target);
ssize_t procfs_read(struct file *f, void *buf, size_t n);
int sysrq_allowed(void);
ssize_t sysrq_write(const void *buf, size_t n);
void procfs_log_memory(void);

/* tty.c: one terminal per device minor (0 = serial /dev/ttyS0, 1..VT_SCREENS = /dev/tty1..N) */
int pty_open(struct file *f);
void pty_close(struct file *f);
ssize_t pty_master_read(struct file *f, void *buf, size_t n);
ssize_t pty_master_write(struct file *f, const void *buf, size_t n);
int pty_master_ready(struct file *f);
long pty_master_ioctl(struct file *f, unsigned long cmd, uintptr_t arg);
#define TTY_SERIAL_MINOR 0
#define TTY_ACTIVE_MINOR 253                 /* /dev/tty0: the screen currently shown */
#define TTY_CTTY_MINOR   254                 /* /dev/tty: the caller's controlling terminal */
void tty_init(void);
void console_services_init(void);
void tty_input(int c);                       /* keyboard byte -> the active screen's tty */
int  tty_key_event(int minor, uint16_t code, int release);   /* direct mode: key -> that tty's key queue; 0 = line mode */
void tty_rx(int minor, int c);               /* input byte for a specific tty (serial) */
void console_poll(void);
int  tty_resolve(int minor);                 /* alias -> real minor, or -errno (-ENXIO without a controlling tty) */
void tty_set_session(int minor, int pid);    /* make pid the session leader of a tty */
int tty_foreground_group(int minor);
unsigned tty_device_number(int minor);
ssize_t tty_read(int minor, void *buf, size_t n, int nonblock);
ssize_t tty_write(int minor, const void *buf, size_t n);
long tty_ioctl(int minor, unsigned long cmd, uintptr_t arg);
int  tty_readable(int minor);
ssize_t input_read(void *buf, size_t n, int nonblock);   /* kbd.c: /dev/input/event0 */
int  input_readable(void);

void syscall_dispatch(struct trapframe *tf);
void trap_user_fault(struct trapframe *tf, const char *why, uintptr_t addr, int sig);

#include "driver.h"
#include "console.h"
#include "fb.h"
#include "vt.h"
#include "font.h"
