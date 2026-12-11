#include "kernel.h"

static int driver_task(const struct proc *p) {
    return p->is_driver_loader || p->driver_bootstrap || p->is_fb_server || p->ncaps;
}

int sysrq_allowed(void) {
    return cur && !cur->fsuid && !driver_task(cur);
}

static void show_tasks(void) {
    kprintf("SysRq: Show tasks\n");
    kprintf("  PID  PPID  CPU  STATE     COMMAND\n");
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &ptable[i];
        if (!proc_visible(p)) continue;
        const char *state = p->state == P_ZOMBIE ? "zombie" :
                            p->state == P_SLEEPING ? "sleeping" : "runnable";
        kprintf("%5d %5d %4d  %-8s  %s\n", p->pid, p->ppid, p->last_cpu, state, p->name);
    }
}

static void signal_tasks(int sig) {
    for (int i = 0; i < NPROC; i++) {
        struct proc *p = &ptable[i];
        if (!proc_visible(p) || p->state == P_ZOMBIE || p->tgid == init_pid || driver_task(p)) continue;
        proc_signal(p, sig);
    }
}

static int sysrq_command(char command) {
    switch (command) {
    case 'b':
        kprintf("SysRq: Resetting\n");
        board_restart();
    case 'c':
        panic("SysRq: Trigger a crash");
    case 'e':
        kprintf("SysRq: Terminate tasks\n");
        signal_tasks(15);
        break;
    case 'i':
        kprintf("SysRq: Kill tasks\n");
        signal_tasks(9);
        break;
    case 'm':
        procfs_log_memory();
        break;
    case 'o':
        kprintf("SysRq: Power off\n");
        kernel_poweroff();
    case 's':
        kprintf("SysRq: Emergency sync\n");
        return persist_sync_all();
    case 't':
        show_tasks();
        break;
    case 'u':
        kprintf("SysRq: Emergency remount read-only\n");
        return vfs_emergency_remount();
    default:
        kprintf("SysRq: HELP: reboot(b) crash(c) terminate(e) help(h) kill(i) memory(m) "
                "poweroff(o) sync(s) tasks(t) remount-ro(u)\n");
        break;
    }
    return 0;
}

ssize_t sysrq_write(const void *buf, size_t n) {
    if (!sysrq_allowed()) return -EACCES;
    if (!n) return 0;
    if (n > PAGE_SIZE) return -E2BIG;
    const char *keys = buf;
    if (keys[0] != '_') {
        int r = sysrq_command(keys[0]);
        return r ? r : (ssize_t)n;
    }
    for (size_t i = 1; i < n; i++) {
        char key = keys[i];
        if (key == '\n' || key == '\r') continue;
        int r = sysrq_command(key);
        if (r) return r;
    }
    return n;
}
