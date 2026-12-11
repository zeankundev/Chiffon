#include "kernel.h"

enum { CPU_SYSTEM, CPU_USER, CPU_IDLE };
static uint64_t cycles_per_tick;
static uint64_t boot_sample;

uint64_t cputime_counter(void) {
#if ARCH_AARCH64
    uint64_t count;
    __asm__ volatile("isb; mrs %0, cntvct_el0" : "=r"(count) :: "memory");
    return count;
#else
    uint32_t hi, lo;
    __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi) :: "memory");
    return ((uint64_t)hi << 32) | lo;
#endif
}

static void account(int next) {
    if (!cycles_per_tick) return;
    struct cpu *c = this_cpu();
    uint64_t now = cputime_counter();
    if (c->time_sample && now >= c->time_sample) {
        uint64_t elapsed = now - c->time_sample;
        if (c->time_mode == CPU_IDLE) c->idle_time += elapsed;
        else if (c->time_mode == CPU_USER) {
            c->user_time += elapsed;
            if (c->proc) c->proc->user_time += elapsed;
        } else {
            c->system_time += elapsed;
            if (c->proc) c->proc->system_time += elapsed;
        }
    }
    c->time_sample = now;
    c->time_mode = next;
}

void cputime_init(uint64_t frequency) {
    cycles_per_tick = frequency / HZ;
    if (cycles_per_tick) boot_sample = cputime_counter();
    account(CPU_SYSTEM);
}

void cputime_kernel(void) { account(CPU_SYSTEM); }
void cputime_idle(void) { account(CPU_IDLE); }
void cputime_return(void) { account(cur ? CPU_USER : CPU_IDLE); }

uint64_t cputime_ticks(uint64_t time) {
    return cycles_per_tick ? time / cycles_per_tick : time;
}

uint64_t uptime_ticks(void) {
    if (!cycles_per_tick) return ticks;
    uint64_t now = cputime_counter();
    return now > boot_sample ? cputime_ticks(now - boot_sample) : 0;
}

/* A custom board without a configured counter can still sample its timer. */
void cputime_sample(int from_user) {
    if (cycles_per_tick) return;
    struct cpu *c = this_cpu();
    if (!c->proc || c->proc->state != P_RUNNING) c->idle_time++;
    else if (from_user) { c->user_time++; c->proc->user_time++; }
    else { c->system_time++; c->proc->system_time++; }
}
