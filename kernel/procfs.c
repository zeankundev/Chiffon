#include "kernel.h"
#include "net.h"
#include "cpuinfo.h"

enum {
    PROC_DIR = PROCFS_TRIGGER + 1, PROC_SELF, PROC_MOUNTS_LINK,
    PROC_CWD, PROC_EXE, PROC_ROOT,
    PROC_STAT, PROC_UPTIME, PROC_LOADAVG, PROC_MEMINFO, PROC_VMSTAT, PROC_INTERRUPTS,
    PROC_MOUNTS, PROC_MOUNTINFO, PROC_FILESYSTEMS, PROC_SWAPS, PROC_CMDLINE,
    PROC_VERSION, PROC_CODENAME, PROC_CPUINFO, PROC_HOSTNAME, PROC_OSTYPE,
    PROC_OSRELEASE, PROC_BUILD_VERSION,
    PROC_DRIVERS, PROC_KEYBOARDS, PROC_IPC, PROC_FB, PROC_NET_DEV, PROC_NET_CHIFFON,
    PROC_PID_STAT, PROC_STATUS, PROC_STATM, PROC_COMM, PROC_MAPS, PROC_ARGS, PROC_ENVIRON,
};

struct proc_entry { const char *path; int kind; uint32_t mode; };
static const struct proc_entry system_entries[] = {
    { "/proc", PROC_DIR, S_IFDIR | 0555 },
    { "/proc/self", PROC_SELF, S_IFLNK | 0777 },
    { "/proc/stat", PROC_STAT, S_IFREG | 0444 },
    { "/proc/uptime", PROC_UPTIME, S_IFREG | 0444 },
    { "/proc/loadavg", PROC_LOADAVG, S_IFREG | 0444 },
    { "/proc/meminfo", PROC_MEMINFO, S_IFREG | 0444 },
    { "/proc/vmstat", PROC_VMSTAT, S_IFREG | 0444 },
    { "/proc/interrupts", PROC_INTERRUPTS, S_IFREG | 0444 },
    { "/proc/mounts", PROC_MOUNTS_LINK, S_IFLNK | 0777 },
    { "/proc/mountinfo", PROC_MOUNTINFO, S_IFREG | 0444 },
    { "/proc/filesystems", PROC_FILESYSTEMS, S_IFREG | 0444 },
    { "/proc/swaps", PROC_SWAPS, S_IFREG | 0444 },
    { "/proc/cmdline", PROC_CMDLINE, S_IFREG | 0444 },
    { "/proc/version", PROC_VERSION, S_IFREG | 0444 },
    { "/proc/codename", PROC_CODENAME, S_IFREG | 0444 },
    { "/proc/cpuinfo", PROC_CPUINFO, S_IFREG | 0444 },
    { "/proc/sysrq-trigger", PROCFS_TRIGGER, S_IFREG | 0200 },
    { "/proc/sys", PROC_DIR, S_IFDIR | 0555 },
    { "/proc/sys/kernel", PROC_DIR, S_IFDIR | 0555 },
    { "/proc/sys/kernel/hostname", PROC_HOSTNAME, S_IFREG | 0444 },
    { "/proc/sys/kernel/ostype", PROC_OSTYPE, S_IFREG | 0444 },
    { "/proc/sys/kernel/osrelease", PROC_OSRELEASE, S_IFREG | 0444 },
    { "/proc/sys/kernel/version", PROC_BUILD_VERSION, S_IFREG | 0444 },
    { "/proc/drivers", PROC_DRIVERS, S_IFREG | 0444 },
    { "/proc/keyboards", PROC_KEYBOARDS, S_IFREG | 0444 },
    { "/proc/ipc", PROC_IPC, S_IFREG | 0444 },
    { "/proc/fb", PROC_FB, S_IFREG | 0444 },
    { "/proc/net", PROC_DIR, S_IFDIR | 0555 },
    { "/proc/net/dev", PROC_NET_DEV, S_IFREG | 0444 },
    { "/proc/net/chiffon", PROC_NET_CHIFFON, S_IFREG | 0444 },
};
static const struct proc_entry pid_entries[] = {
    { "", PROC_DIR, S_IFDIR | 0555 },
    { "/stat", PROC_PID_STAT, S_IFREG | 0444 },
    { "/status", PROC_STATUS, S_IFREG | 0444 },
    { "/statm", PROC_STATM, S_IFREG | 0444 },
    { "/comm", PROC_COMM, S_IFREG | 0444 },
    { "/cmdline", PROC_ARGS, S_IFREG | 0444 },
    { "/environ", PROC_ENVIRON, S_IFREG | 0400 },
    { "/maps", PROC_MAPS, S_IFREG | 0444 },
    { "/cwd", PROC_CWD, S_IFLNK | 0777 },
    { "/exe", PROC_EXE, S_IFLNK | 0777 },
    { "/root", PROC_ROOT, S_IFLNK | 0777 },
    { "/mounts", PROC_MOUNTS, S_IFREG | 0444 },
    { "/mountinfo", PROC_MOUNTINFO, S_IFREG | 0444 },
};
static int listed[NPROC];

static int procfs_add(const char *path, const struct proc_entry *entry, int pid) {
    struct node *n = node_create(path, entry->mode);
    if (!n) return -ENOMEM;
    n->readonly = 1;
    n->proc_kind = entry->kind;
    n->proc_pid = pid;
    return 0;
}

void procfs_init(void) {
    for (size_t i = 0; i < sizeof system_entries / sizeof system_entries[0]; i++)
        if (procfs_add(system_entries[i].path, &system_entries[i], 0))
            kprintf("procfs: cannot install %s\n", system_entries[i].path);
}

static void remove_pid(int pid, size_t count) {
    while (count) {
        char path[PATH_MAX];
        ksnprintf(path, sizeof path, "/proc/%d%s", pid, pid_entries[--count].path);
        struct node *n = node_find(path);
        if (n) node_unlink(n);
    }
}

/* A process slot owns these nodes until it is reaped. Open files retain their
 * node with its original PID even when the slot is used by a new task. */
void procfs_refresh_pids(void) {
    const size_t entries = sizeof pid_entries / sizeof pid_entries[0];
    for (int i = 0; i < NPROC; i++) {
        if (!listed[i]) continue;
        const struct proc *p = &ptable[i];
        if (proc_visible(p) && p->pid == listed[i]) continue;
        remove_pid(listed[i], entries);
        listed[i] = 0;
    }
    for (int i = 0; i < NPROC; i++) {
        const struct proc *p = &ptable[i];
        if (listed[i] || !proc_visible(p)) continue;
        size_t j = 0;
        for (; j < entries; j++) {
            char path[PATH_MAX];
            ksnprintf(path, sizeof path, "/proc/%d%s", p->pid, pid_entries[j].path);
            if (procfs_add(path, &pid_entries[j], p->pid)) break;
        }
        if (j == entries) listed[i] = p->pid;
        else remove_pid(p->pid, j);
    }
}

static int may_inspect(const struct proc *p) {
    return cur && (p->tgid == cur->tgid || (!cur->fsuid && proc_may_control(p)));
}

int procfs_readlink(const struct node *n, char *target) {
    if (n->proc_kind == PROC_SELF) {
        if (!cur) return -ENOENT;
        return ksnprintf(target, PATH_MAX, "%d", cur->tgid);
    }
    if (n->proc_kind == PROC_MOUNTS_LINK) return strlcpy(target, "self/mounts", PATH_MAX);
    struct proc *p = proc_find(n->proc_pid);
    if (!p || !p->mm) return -ENOENT;
    if (!may_inspect(p)) return -EACCES;
    if (n->proc_kind == PROC_CWD) return strlcpy(target, p->cwd, PATH_MAX);
    if (n->proc_kind == PROC_EXE) return strlcpy(target, p->exe, PATH_MAX);
    return strlcpy(target, "/", PATH_MAX);
}

struct report { char *data; size_t len, cap; int error; };

static int report_reserve(struct report *r, size_t size) {
    if (r->error || r->cap >= size) return r->error;
    size_t cap = r->cap ? r->cap : 128;
    while (cap < size && cap <= SIZE_MAX / 2) cap *= 2;
    if (cap < size) return r->error = -ENOMEM;
    char *data = krealloc(r->data, cap);
    if (!data) return r->error = -ENOMEM;
    r->data = data;
    r->cap = cap;
    return 0;
}

static void report_printf(struct report *r, const char *fmt, ...) {
    if (report_reserve(r, r->len + 1)) return;
    va_list ap, retry;
    va_start(ap, fmt);
    va_copy(retry, ap);
    size_t len = kvsnprintf(r->data + r->len, r->cap - r->len, fmt, ap);
    va_end(ap);
    if (len >= r->cap - r->len && !report_reserve(r, r->len + len + 1))
        kvsnprintf(r->data + r->len, r->cap - r->len, fmt, retry);
    va_end(retry);
    if (!r->error) r->len += len;
}

struct mem_stats { size_t total, free, cache; };

static struct mem_stats memory_stats(void) {
    return (struct mem_stats){
        pmm_total_count() * (PAGE_SIZE / 1024) + heap_total_bytes() / 1024,
        pmm_free_count() * (PAGE_SIZE / 1024) + heap_free_bytes() / 1024,
        vfs_cache_bytes() / 1024,
    };
}

void procfs_log_memory(void) {
    struct mem_stats m = memory_stats();
    kprintf("SysRq: MemTotal %lu kB, MemFree %lu kB, Cached %lu kB\n",
            (unsigned long)m.total, (unsigned long)m.free, (unsigned long)m.cache);
}

static void memory_report(struct report *r) {
    struct mem_stats m = memory_stats();
    report_printf(r, "MemTotal:       %8lu kB\nMemFree:        %8lu kB\nMemAvailable:   %8lu kB\n"
                     "Buffers:        %8u kB\nCached:         %8lu kB\nSwapCached:     %8u kB\n"
                     "SwapTotal:      %8u kB\nSwapFree:       %8u kB\n",
                  (unsigned long)m.total, (unsigned long)m.free, (unsigned long)(m.free + m.cache),
                  0u, (unsigned long)m.cache, 0u, 0u, 0u);
}

static void cpu_line(struct report *r, const char *label, const struct cpu *cpu) {
    report_printf(r, "%s %llu 0 %llu %llu 0 0 0 0 0 0\n", label,
                  (unsigned long long)cputime_ticks(cpu->user_time),
                  (unsigned long long)cputime_ticks(cpu->system_time),
                  (unsigned long long)cputime_ticks(cpu->idle_time));
}

static uint64_t irq_sum(unsigned irq) {
    uint64_t sum = 0;
    for (int i = 0; i < MAX_CPUS; i++) sum += irq_counts[irq][i];
    return sum;
}

static void stat_report(struct report *r) {
    struct cpu total = {0};
    for (int i = 0; i < MAX_CPUS; i++) {
        total.user_time += cpus[i].user_time;
        total.system_time += cpus[i].system_time;
        total.idle_time += cpus[i].idle_time;
    }
    cpu_line(r, "cpu ", &total);
    for (int i = 0; i < MAX_CPUS; i++) {
        if (!cpus[i].online) continue;
        char label[16];
        ksnprintf(label, sizeof label, "cpu%d", i);
        cpu_line(r, label, &cpus[i]);
    }
    report_printf(r, "intr %llu", (unsigned long long)irq_total);
    for (unsigned irq = 0; irq < NIRQ; irq++)
        report_printf(r, " %llu", (unsigned long long)irq_sum(irq));
    report_printf(r, "\nctxt %llu\nbtime %llu\nprocesses %llu\nprocs_running %u\nprocs_blocked 0\n"
                     "softirq 0 0 0 0 0 0 0 0 0 0 0\n",
                  (unsigned long long)sched_switches, (unsigned long long)clock_boot_seconds(),
                  (unsigned long long)proc_created, proc_counts().running);
}

static void interrupts_report(struct report *r) {
    report_printf(r, "    ");
    for (int i = 0; i < MAX_CPUS; i++)
        if (cpus[i].online) report_printf(r, "        CPU%-3d", i);
    report_printf(r, "\n");
    for (unsigned irq = 0; irq < NIRQ; irq++) {
        if (!irq_sum(irq)) continue;
        report_printf(r, "%3u:", irq);
        for (int i = 0; i < MAX_CPUS; i++)
            if (cpus[i].online) report_printf(r, " %13llu", (unsigned long long)irq_counts[irq][i]);
        report_printf(r, "\n");
    }
}

static void uptime_report(struct report *r) {
    uint64_t uptime = uptime_ticks(), idle = 0;
    for (int i = 0; i < MAX_CPUS; i++) idle += cpus[i].idle_time;
    idle = cputime_ticks(idle);
    report_printf(r, "%llu.%02u %llu.%02u\n", (unsigned long long)(uptime / HZ),
                  (unsigned)(uptime % HZ), (unsigned long long)(idle / HZ), (unsigned)(idle % HZ));
}

static void loadavg_report(struct report *r) {
    for (int i = 0; i < 3; i++) {
        unsigned hundredths = (proc_loadavg[i] * 100 + 1024) / 2048;
        report_printf(r, "%u.%02u ", hundredths / 100, hundredths % 100);
    }
    struct proc_counts counts = proc_counts();
    report_printf(r, "%u/%u %u\n", counts.running, counts.total, proc_last_pid);
}

static void cpuinfo_report(struct report *r) {
    for (int i = 0; i < MAX_CPUS; i++) {
        if (!cpus[i].online) continue;
        const struct cpu_ident *c = cpu_ident_get(i);
        char flags[256];
        if (c) cpu_ident_flags(i, flags, sizeof flags); else flags[0] = 0;
        const char *vendor = c ? c->vendor : "unknown";
        const char *model = c && c->model_name[0] ? c->model_name : "unknown";
        uint32_t mhz = c ? c->mhz : 0;
        uint32_t cache = c ? (c->cache_l3_kb ? c->cache_l3_kb : c->cache_l2_kb) : 0;
        uint32_t cores = c ? c->cores_per_pkg : 0;
#if ARCH_X86_64 || ARCH_X86
        uint32_t apic = c ? c->apic_or_mpidr : 0;
        report_printf(r,
            "processor\t: %d\n"
            "vendor_id\t: %s\n"
            "cpu family\t: %u\n"
            "model\t\t: %u\n"
            "model name\t: %s\n"
            "stepping\t: %u\n"
            "cpu MHz\t\t: %u.000\n"
            "cache size\t: %u KB\n"
            "physical id\t: 0\n"
            "siblings\t: %u\n"
            "core id\t\t: %d\n"
            "cpu cores\t: %u\n"
            "apicid\t\t: %u\n"
            "flags\t\t: %s\n"
            "bogomips\t: 0.00\n\n",
            i, vendor, c ? c->family : 0, c ? c->model : 0, model,
            c ? c->stepping : 0, mhz, cache, cores, i, cores, apic, flags);
#else
        /* aarch64 names a CPU by its MIDR implementer and part, as Linux does */
        report_printf(r,
            "processor\t: %d\n"
            "BogoMIPS\t: 0.00\n"
            "CPU implementer\t: 0x%x\n"
            "CPU architecture: 8\n"
            "CPU variant\t: 0x%x\n"
            "CPU part\t: 0x%x\n"
            "CPU revision\t: %u\n"
            "model name\t: %s\n"
            "vendor\t\t: %s\n"
            "cpu MHz\t\t: %u.000\n"
            "cache size\t: %u KB\n"
            "siblings\t: %u\n"
            "core id\t\t: %d\n"
            "flags\t\t: %s\n\n",
            i, c ? c->family : 0, c ? (c->stepping >> 4) : 0, c ? c->model : 0,
            c ? (c->stepping & 0xF) : 0, model, vendor, mhz, cache, cores, i, flags);
#endif
    }
}

struct task_memory { unsigned long pages, resident, shared, text; };

static struct task_memory task_memory(const struct mm *mm) {
    struct task_memory m = {0};
    if (!mm) return m;
    uintptr_t code_start = mm->code_start & ~(PAGE_SIZE - 1);
    uintptr_t code_end = (mm->code_end + PAGE_SIZE - 1) & ~(PAGE_SIZE - 1);
    for (int i = 0; i < mm->nvma; i++) {
        const struct vma *v = &mm->vma[i];
        size_t pages = (v->end - v->start) / PAGE_SIZE;
        m.pages += pages;
        if (v->dev) continue;
        m.resident += pages; /* RAM mappings are eagerly populated. */
        if (v->anon == ANON_SHARED) m.shared += pages;
        uintptr_t start = v->start > code_start ? v->start : code_start;
        uintptr_t end = v->end < code_end ? v->end : code_end;
        if (end > start) m.text += (end - start) / PAGE_SIZE;
    }
    return m;
}

static char task_state(const struct proc *p) {
    if (p->state == P_ZOMBIE) return 'Z';
    return p->state == P_SLEEPING ? 'S' : 'R';
}

struct task_usage { uint64_t user, system, child_user, child_system; unsigned threads; };

static struct task_usage task_usage(const struct proc *p) {
    struct task_usage usage = {0};
    for (int i = 0; i < NPROC; i++) {
        const struct proc *t = &ptable[i];
        if (!proc_visible(t) || t->tgid != p->tgid) continue;
        if (t == p || p->pid == p->tgid) {
            usage.user += t->user_time;
            usage.system += t->system_time;
            usage.child_user += t->child_user_time;
            usage.child_system += t->child_system_time;
        }
        usage.threads++;
    }
    return usage;
}

static void signal_masks(const struct proc *p, uint64_t *ignored, uint64_t *caught) {
    *ignored = *caught = 0;
    for (int sig = 1; sig <= 64; sig++) {
        uintptr_t handler = p->sigactions[sig].handler;
        if (handler == 1) *ignored |= SIG_BIT(sig);
        else if (handler) *caught |= SIG_BIT(sig);
    }
}

static void pid_stat_report(struct report *r, const struct proc *p) {
    struct task_usage u = task_usage(p);
    struct task_memory m = task_memory(p->mm);
    const struct mm *mm = may_inspect(p) ? p->mm : 0;
    int minor = p->ctty - 1;
    uint64_t ignored, caught;
    signal_masks(p, &ignored, &caught);

    /* Fields 1–13: identity, controlling TTY, flags and fault counts. */
    report_printf(r, "%d (%s) %c %d %d %d %u %d 0 0 0 0 0",
                  p->pid, p->name, task_state(p), p->ppid, p->pgid, p->sid,
                  tty_device_number(minor), tty_foreground_group(minor));
    /* Fields 14–25: CPU time, scheduling and memory size. */
    report_printf(r, " %llu %llu %llu %llu 20 0 %u 0 %llu %lu %lu %lu",
                  (unsigned long long)cputime_ticks(u.user), (unsigned long long)cputime_ticks(u.system),
                  (unsigned long long)cputime_ticks(u.child_user), (unsigned long long)cputime_ticks(u.child_system),
                  u.threads, (unsigned long long)p->start_tick, m.pages * PAGE_SIZE,
                  m.resident, ~0UL);
    /* Fields 26–37: code, initial stack, signal masks and obsolete counters. */
    report_printf(r, " %lu %lu %lu 0 0 %u %u %u %u 0 0 0",
                  (unsigned long)(mm ? mm->code_start : 0), (unsigned long)(mm ? mm->code_end : 0),
                  (unsigned long)(mm ? mm->stack_start : 0), (unsigned)p->sigpending,
                  (unsigned)p->sigmask, (unsigned)ignored, (unsigned)caught);
    /* Fields 38–52: exit signal, scheduling policy and process image. */
    report_printf(r, " %d %d 0 0 0 0 0 %lu %lu %lu %lu %lu %lu %lu %d\n",
                  p->is_thread ? 0 : 17, p->last_cpu,
                  (unsigned long)(mm ? mm->data_start : 0), (unsigned long)(mm ? mm->data_end : 0),
                  (unsigned long)(mm ? mm->brk_start : 0),
                  (unsigned long)(mm ? mm->arg_start : 0), (unsigned long)(mm ? mm->arg_end : 0),
                  (unsigned long)(mm ? mm->arg_end : 0), (unsigned long)(mm ? mm->env_end : 0),
                  may_inspect(p) ? p->exit_status : 0);
}

static void status_report(struct report *r, const struct proc *p) {
    char name[sizeof p->name * 2];
    size_t len = 0;
    for (const char *s = p->name; *s; s++) {
        if (*s == '\n' || *s == '\\') name[len++] = '\\';
        name[len++] = *s == '\n' ? 'n' : *s;
    }
    name[len] = 0;
    char state = task_state(p);
    const char *description = state == 'R' ? "running" : state == 'S' ? "sleeping" : "zombie";
    struct task_memory m = task_memory(p->mm);
    uint64_t ignored, caught;
    signal_masks(p, &ignored, &caught);
    report_printf(r, "Name:\t%s\nUmask:\t%04o\nState:\t%c (%s)\nTgid:\t%d\nPid:\t%d\nPPid:\t%d\n"
                     "TracerPid:\t0\nUid:\t0\t0\t0\t%u\nGid:\t0\t0\t0\t%u\n"
                     "FDSize:\t%u\nGroups:\t0\n",
                  name, (unsigned)p->umask, state, description, p->tgid, p->pid, p->ppid,
                  p->fsuid, p->fsgid, p->ft ? NOFILE : 0u);
    if (p->mm)
        report_printf(r, "VmSize:\t%lu kB\nVmRSS:\t%lu kB\nVmExe:\t%lu kB\nVmSwap:\t0 kB\n",
                      m.pages * (PAGE_SIZE / 1024), m.resident * (PAGE_SIZE / 1024),
                      m.text * (PAGE_SIZE / 1024));
    report_printf(r, "Threads:\t%u\nSigPnd:\t%016llx\nShdPnd:\t0000000000000000\n"
                     "SigBlk:\t%016llx\nSigIgn:\t%016llx\nSigCgt:\t%016llx\nNoNewPrivs:\t%d\n",
                  task_usage(p).threads, (unsigned long long)p->sigpending, (unsigned long long)p->sigmask,
                  (unsigned long long)ignored, (unsigned long long)caught, p->no_new_privs);
}

static void maps_report(struct report *r, const struct mm *mm) {
    if (!mm) return;
    uintptr_t after = 0;
    for (int i = 0; i < mm->nvma && !r->error; i++) {
        const struct vma *v = 0;
        for (int j = 0; j < mm->nvma; j++)
            if (mm->vma[j].start >= after && (!v || mm->vma[j].start < v->start))
                v = &mm->vma[j];
        if (!v) break;
        after = v->end;
        const char *label = "";
        if (v->start >= USER_STACK_TOP - STACK_SIZE && v->end <= USER_STACK_TOP) label = " [stack]";
        else if (mm->brk_end > mm->brk_start && v->start == mm->brk_start) label = " [heap]";
        for (uintptr_t start = v->start, end; start < v->end && !r->error; start = end) {
            int prot = arch_page_prot(mm->root, start);
            for (end = start + PAGE_SIZE; end < v->end; end += PAGE_SIZE)
                if (arch_page_prot(mm->root, end) != prot) break;
            report_printf(r, "%08lx-%08lx %c%c%c%c 00000000 00:00 0%s\n",
                          (unsigned long)start, (unsigned long)end,
                          prot & VM_READ ? 'r' : '-', prot & VM_WRITE ? 'w' : '-',
                          prot & VM_EXEC ? 'x' : '-', v->anon == ANON_SHARED || v->dev ? 's' : 'p', label);
        }
    }
}

static void task_strings(struct report *r, const struct mm *mm, int environment) {
    if (!mm) return;
    uintptr_t start = environment ? mm->arg_end : mm->arg_start;
    uintptr_t end = environment ? mm->env_end : mm->arg_end;
    if (end <= start || report_reserve(r, end - start)) return;
    r->len = mm_read_ram(mm, start, r->data, end - start);
}

static void driver_report(struct report *r, int kind) {
    char buf[2048] = {0};
    switch (kind) {
    case PROC_DRIVERS: drivers_dump(buf, sizeof buf); break;
    case PROC_KEYBOARDS: kbd_sources_dump(buf, sizeof buf); break;
    case PROC_IPC: ipc_dump(buf, sizeof buf); break;
    case PROC_FB: fb_dump(buf, sizeof buf); break;
    case PROC_NET_DEV: net_proc_dev(buf, sizeof buf); break;
    case PROC_NET_CHIFFON: net_dump(buf, sizeof buf); break;
    }
    report_printf(r, "%s", buf);
}

static void generate_report(struct report *r, int kind, const struct proc *p) {
    switch (kind) {
    case PROC_STAT: stat_report(r); break;
    case PROC_UPTIME: uptime_report(r); break;
    case PROC_LOADAVG: loadavg_report(r); break;
    case PROC_MEMINFO: memory_report(r); break;
    case PROC_VMSTAT:
        report_printf(r, "nr_free_pages %lu\npgalloc_normal %llu\npgfree %llu\npswpin 0\npswpout 0\n",
                      (unsigned long)pmm_free_count(), (unsigned long long)pmm_allocated_pages,
                      (unsigned long long)pmm_freed_pages);
        break;
    case PROC_INTERRUPTS: interrupts_report(r); break;
    case PROC_MOUNTS: case PROC_MOUNTINFO:
        r->data = vfs_mount_report(kind == PROC_MOUNTINFO);
        if (r->data) r->len = strlen(r->data);
        else r->error = -ENOMEM;
        break;
    case PROC_FILESYSTEMS: report_printf(r, "nodev\tproc\nnodev\ttmpfs\n\text4\n"); break;
    case PROC_SWAPS: report_printf(r, "Filename\t\t\t\tType\t\tSize\t\tUsed\t\tPriority\n"); break;
    case PROC_CMDLINE: report_printf(r, "%s\n", cmdline_raw()); break;
    case PROC_VERSION: report_printf(r, "Chiffon " VERSION " (" ARCH_NAME ")\n"); break;
    case PROC_CODENAME: report_printf(r, VERNAME "\n"); break;
    case PROC_CPUINFO: cpuinfo_report(r); break;
    case PROC_HOSTNAME: report_printf(r, "%s\n", kernel_hostname()); break;
    case PROC_OSTYPE: report_printf(r, "Chiffon\n"); break;
    case PROC_OSRELEASE: report_printf(r, VERSION "-" VERNAME "\n"); break;
    case PROC_BUILD_VERSION: report_printf(r, "#1\n"); break;
    case PROC_DRIVERS: case PROC_KEYBOARDS: case PROC_IPC: case PROC_FB: case PROC_NET_DEV: case PROC_NET_CHIFFON:
        driver_report(r, kind);
        break;
    case PROC_PID_STAT: pid_stat_report(r, p); break;
    case PROC_STATUS: status_report(r, p); break;
    case PROC_STATM: {
        struct task_memory m = task_memory(p->mm);
        report_printf(r, "%lu %lu %lu %lu 0 %lu 0\n", m.pages, m.resident, m.shared, m.text, m.resident - m.text);
        break;
    }
    case PROC_COMM: report_printf(r, "%s\n", p->name); break;
    case PROC_MAPS: maps_report(r, p->mm); break;
    case PROC_ARGS: case PROC_ENVIRON: task_strings(r, p->mm, kind == PROC_ENVIRON); break;
    default: r->error = -EINVAL; break;
    }
}

ssize_t procfs_read(struct file *f, void *buf, size_t n) {
    const struct node *node = f->node;
    const struct proc *p = node->proc_pid ? proc_find(node->proc_pid) : 0;
    if (node->proc_pid && !p) return -ESRCH;
    if ((node->proc_kind == PROC_MAPS || node->proc_kind == PROC_ARGS || node->proc_kind == PROC_ENVIRON) &&
        !may_inspect(p)) return -EACCES;
    if (!n) return 0;
    if (!f->proc_data) {
        cputime_kernel();
        struct report r = {0};
        generate_report(&r, node->proc_kind, p);
        if (!r.data) report_reserve(&r, 1);
        if (r.error) { kfree(r.data); return r.error; }
        f->proc_data = (uint8_t *)r.data;
        f->proc_size = r.len;
    }
    if (f->off >= f->proc_size) return 0;
    size_t remaining = f->proc_size - f->off;
    if (n > remaining) n = remaining;
    memcpy(buf, f->proc_data + f->off, n);
    f->off += n;
    return n;
}
