# Memory pressure

User RAM mapping and fork-copy admission leave a small amount of physical
frame headroom: up to 16 frames, scaled down to 1/64 of managed frames on
small machines, plus allowance for a data frame and intermediate page
tables. These paths return `ENOMEM` and roll back a failed allocation. This
is not a hard PMM reserve: kernel and device allocations can consume the
headroom, and it does not guarantee that exit or any service can allocate.

The kernel heap can reclaim eligible cached VFS data when a heap allocation
fails. This cache is separate from free physical frames; `/proc/meminfo` and
heap cache figures are not the supervisor's pressure metric. Linux `sysinfo`
reports free PMM frames as `freeram` with `mem_unit` set to one.

## Optional milkOS 2 supervisor

The AArch64 and x86_64 milkOS 2 images build `/bin/oom-supervise` with their
other freestanding environment programs. A human can explicitly supervise one nonessential
workload, for example:

```sh
/bin/oom-supervise 4096 -- /bin/my-workload arg1
```

The first argument is the minimum free physical memory in KiB; choose it for
the workload and machine. The program path must be absolute. The supervisor
checks every 250 ms and sends SIGKILL to its direct child's thread group if
free PMM memory falls below the threshold. It waits for the child and returns
its actual exit status, including 137 if SIGKILL caused its exit. It refuses
to start when already below the threshold or the metric is unavailable. If
the metric later fails, it waits for the child without further monitoring.
The supervisor resets and unblocks SIGCHLD before forking and does not reap
the child before deciding whether to signal it, preventing PID reuse between
the nonblocking wait and signal.

Only the explicitly launched child and its threads are targeted. Separately
forked descendants are not supervised or terminated and may outlive their
parent. Do not wrap init, the driver loader, device servers, or other essential
services. A fast allocation can exhaust memory between polls, and the user
mapping admission limit may return `ENOMEM` before this threshold is reached.
The supervisor is not a system-wide OOM killer or a substitute for a tested
kernel recovery policy. It has not yet been runtime verified.

## Human smoke procedure

On a disposable milkOS 2 QEMU guest with at least 32 MiB of free PMM memory,
run the following at the shell after boot. It uses a workload capped at 32 MiB
and about eight seconds. The chosen threshold is 8 MiB below the initial
reading; keep unrelated workloads idle. Record the candidate commit,
architecture, QEMU configuration, complete output and resulting status.

```sh
free_before=$(/bin/oom-supervise --free-kib)
echo "free before: $free_before KiB"
/bin/oom-supervise 1 -- /bin/true
echo "normal status: $?"
threshold=$((free_before - 8192))
/bin/oom-supervise "$threshold" -- /bin/oom-workload
echo "pressure status: $?"
free_after=$(/bin/oom-supervise --free-kib)
echo "free after: $free_after KiB"
```

Expect normal status 0, the threshold-crossed message, pressure status 137,
and free memory to recover close to the initial reading after the child is
reaped. A recovery difference greater than 4 MiB, a workload limit message,
allocation failure, or a missing threshold message makes the result
inconclusive or failed; inspect the log rather than treating it as a pass.
The supervisor only targets the disposable workload. The check does not prove
behavior under full exhaustion, concurrent workloads, or a failing device.
