#include "kernel.h"
#include "net.h"
#include "cpuinfo.h"

static int listed[NPROC];

static void put(const char *path, const char *text) {
    struct node *n = vfs_put_node(path, S_IFREG | 0444, (const uint8_t *)text, strlen(text));
    if (n) n->readonly = 1;
}
static void drop(const char *path) { struct node *n = node_find(path); if (n) node_unlink(n); }

static void proc_link(const char *path, const char *target) {
    struct node *n = node_find(path);
    if (!n) {
        if (vfs_symlink(target, path)) return;
        n = node_find(path);
    }
    n->readonly = 1;
}

static void proc_dir(const char *path) {
    struct node *n = node_find(path);
    if (!n) n = node_create(path, S_IFDIR | 0555);
    if (n) n->readonly = 1;
}

void procfs_refresh(void) {
    char buf[640], path[64];
    proc_dir("/proc");
    for (int detailed = 0; detailed <= 1; detailed++) {
        char *report = vfs_mount_report(detailed);
        if (!report) continue;
        put(detailed ? "/proc/mountinfo" : "/proc/mounts", report);
        kfree(report);
    }
    proc_link("/proc/self", ".");
    put("/proc/filesystems", "nodev\tproc\nnodev\ttmpfs\n\text4\n");
    ksnprintf(buf, sizeof buf, "%lu.%02lu %lu.00\n", (unsigned long)(ticks / HZ), (unsigned long)(ticks % HZ), (unsigned long)(ticks / HZ));
    put("/proc/uptime", buf);
    put("/proc/loadavg", "0.00 0.00 0.00 1/1 1\n");
    unsigned long total = pmm_total_count() * (PAGE_SIZE / 1024) + heap_total_bytes() / 1024;
    unsigned long free_frames = pmm_free_count() * (PAGE_SIZE / 1024);
    size_t heap_free = heap_free_bytes(), cached = vfs_cache_bytes();
    ksnprintf(buf, sizeof buf,
              "MemTotal:       %8lu kB\nMemFree:        %8lu kB\nMemAvailable:   %8lu kB\n"
              "Buffers:               0 kB\nCached:         %8lu kB\n"
              "SwapTotal:             0 kB\nSwapFree:              0 kB\n",
              total, free_frames + heap_free / 1024, free_frames + (heap_free + cached) / 1024,
              (unsigned long)(cached / 1024));
    put("/proc/meminfo", buf);
    put("/proc/version", "Chiffon " VERSION " (" ARCH_NAME ")\n");
	put("/proc/codename", VERNAME "\n");
    /* CPU IDs need not be contiguous after a partial secondary startup. */
    {
        static char cpuinfo[MAX_CPUS * 512];
        size_t used = 0;
        for (int i = 0; i < MAX_CPUS; i++) {
            if (!cpus[i].online) continue;
            const struct cpu_ident *c = cpu_ident_get(i);
            char flags[256];
            if (c) cpu_ident_flags(i, flags, sizeof flags); else flags[0] = 0;
            size_t room = sizeof cpuinfo - used;
            const char *vendor = c ? c->vendor : "unknown";
            const char *model = c && c->model_name[0] ? c->model_name : "unknown";
            uint32_t mhz = c ? c->mhz : 0;
            uint32_t cache = c ? (c->cache_l3_kb ? c->cache_l3_kb : c->cache_l2_kb) : 0;
            uint32_t cores = c ? c->cores_per_pkg : 0;
#if ARCH_X86_64 || ARCH_X86
            uint32_t apic = c ? c->apic_or_mpidr : 0;
            used += ksnprintf(cpuinfo + used, room,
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
            used += ksnprintf(cpuinfo + used, room,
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
            /* ksnprintf reports the length it wanted: clamp to what was actually stored */
            if (used >= sizeof cpuinfo) { used = sizeof cpuinfo - 1; break; }
        }
        cpuinfo[used] = 0;
        put("/proc/cpuinfo", cpuinfo);
    }
    {
        static char big[2048];
        drivers_dump(big, sizeof big); put("/proc/drivers", big);
        kbd_sources_dump(big, sizeof big); put("/proc/keyboards", big);
        ipc_dump(big, sizeof big); put("/proc/ipc", big);
        fb_dump(big, sizeof big); put("/proc/fb", big);
        proc_dir("/proc/net");
        net_proc_dev(big, sizeof big); put("/proc/net/dev", big);
        net_dump(big, sizeof big); put("/proc/net/chiffon", big);
    }

    int alive[NPROC] = {0};
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &ptable[i];
        if (p->state == P_UNUSED || p->state == P_EMBRYO) continue;
        alive[i] = p->pid;
        char st = p->state == P_RUNNING || p->state == P_RUNNABLE ? 'R' : p->state == P_ZOMBIE ? 'Z' : 'S';
        unsigned long vsz = 0;
        if (p->mm) for (int v = 0; v < p->mm->nvma; v++) vsz += p->mm->vma[v].end - p->mm->vma[v].start;
        ksnprintf(path, sizeof path, "/proc/%d", p->pid);
        proc_dir(path);
        ksnprintf(path, sizeof path, "/proc/%d/mounts", p->pid);
        proc_link(path, "/proc/mounts");
        ksnprintf(path, sizeof path, "/proc/%d/mountinfo", p->pid);
        proc_link(path, "/proc/mountinfo");
        ksnprintf(buf, sizeof buf, "%d (%s) %c %d %d %d 0 -1 0 0 0 0 0 0 0 0 0 20 0 1 0 0 %lu %lu 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0 0\n",
                  p->pid, p->name, st, p->ppid, p->pgid, p->pgid, vsz, vsz / 4096);
        ksnprintf(path, sizeof path, "/proc/%d/stat", p->pid); put(path, buf);
        ksnprintf(buf, sizeof buf, "Name:\t%s\nState:\t%c\nPid:\t%d\nPPid:\t%d\nUid:\t0\t0\t0\t0\nVmSize:\t%lu kB\n", p->name, st, p->pid, p->ppid, vsz / 1024);
        ksnprintf(path, sizeof path, "/proc/%d/status", p->pid); put(path, buf);
        ksnprintf(path, sizeof path, "/proc/%d/cmdline", p->pid);
        { char c[20]; ksnprintf(c, sizeof c, "%s", p->name); put(path, c); }
    }
    for (int i = 0; i < NPROC; i++) {
        if (!listed[i] || listed[i] == alive[i]) continue;
        int still = 0;
        for (int j = 0; j < NPROC; j++) if (alive[j] == listed[i]) still = 1;
        if (still) continue;
        const char *f[] = {"stat", "status", "cmdline", "mounts", "mountinfo"};
        for (size_t k = 0; k < sizeof f / sizeof f[0]; k++) {
            ksnprintf(path, sizeof path, "/proc/%d/%s", listed[i], f[k]);
            drop(path);
        }
        ksnprintf(path, sizeof path, "/proc/%d", listed[i]); drop(path);
    }
    for (int i = 0; i < NPROC; i++) listed[i] = alive[i];
}
