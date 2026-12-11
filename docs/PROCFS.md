# Procfs and SysRq

Chiffon mounts procfs at `/proc` during boot. The VFS handles lookup, file
descriptors, offsets, and metadata. Procfs generates reports from the scheduler,
memory manager, interrupt controller accounting, VFS, and network stack. Driver,
framebuffer, and IPC reports use the existing kernel interfaces. The framebuffer
and USB HID servers continue to run in user space with their existing capabilities.

| Path | Contents |
|---|---|
| `/proc/stat` | Aggregate and per-CPU time, interrupt counts, context switches, boot epoch, process creations, and runnable tasks |
| `/proc/uptime`, `/proc/loadavg` | Uptime and aggregate CPU idle time, 1/5/15-minute load averages, runnable and total tasks, and the last allocated PID |
| `/proc/meminfo`, `/proc/vmstat`, `/proc/swaps` | Frame and heap availability, reclaimable VFS cache, frame allocation and release counts, and swap status |
| `/proc/cpuinfo`, `/proc/interrupts` | Online CPU identification and per-CPU counts for IRQ lines in the kernel's routing range |
| `/proc/mounts`, `/proc/mountinfo`, `/proc/filesystems` | Mount options, mount inventory, and supported filesystem types |
| `/proc/cmdline`, `/proc/version`, `/proc/codename` | Boot arguments and Chiffon release information |
| `/proc/sys/kernel/{hostname,ostype,osrelease,version}` | Read-only system identity values. Use `sethostname(2)` to update the hostname. |
| `/proc/<pid>/{stat,status,statm,comm}` | Linux field order for task statistics, process state, memory use, and the task name |
| `/proc/<pid>/{cmdline,environ,maps}` | NUL-delimited argument and initial environment bytes, and address ranges split by page permissions |
| `/proc/<pid>/{cwd,exe,root}` | Links to the current directory, last executed image path, and process root |
| `/proc/<pid>/{mounts,mountinfo}` | Mount inventory for Chiffon's shared namespace |
| `/proc/{drivers,keyboards,ipc,fb,net/dev,net/chiffon}` | Driver and input status, IPC and framebuffer diagnostics, and network interface statistics |

`/proc/self` resolves to the caller's process group leader. Generated files
report a size of zero through `stat(2)`. Read them to EOF and seek back to
offset zero to refresh the report. If a process is reaped, reads on its old file
descriptors return `ESRCH`. Argument, environment, mapping, and link access
honors Chiffon's process-control policy for driver services.

Chiffon reports CPU times in 100 Hz units. The x86 boards calibrate the TSC
against the PIT, and AArch64 uses the architectural counter. The timer still
samples CPU state on boards without a configured counter. The kernel scheduler
has one interruptible sleep state and no independent I/O-wait or softirq
accounting, so the corresponding Linux fields read as zero. The memory manager
eagerly populates RAM mappings. The maps report describes their current addresses
and protections. File mappings are copied into RAM, and maps rows use zero
device, inode, and offset fields.

## SysRq commands

`/proc/sysrq-trigger` has mode `0200` and accepts writes from tasks with
filesystem UID zero outside the driver service roles. Access is checked again on
each write. A read-only procfs mount blocks writes. A write of up to one page
dispatches its first byte, or dispatches successive command bytes when the write
starts with `_`.

| Key | Action |
|---|---|
| `h` | Print the supported commands to the kernel console |
| `m`, `t` | Print memory statistics or list tasks |
| `e`, `i` | Send SIGTERM or SIGKILL to user tasks, excluding init and the driver services |
| `s` | Sync the persistent root journal |
| `u` | Sync and remount the disk-backed root read-only until reboot |
| `o` | Sync and call the board's power-off hook |
| `b` | Restart immediately through the board reset hook |
| `c` | Enter the kernel panic path |

In a shell with redirection, `printf '_mts\n' > /proc/sysrq-trigger` prints memory
and task information and syncs the journal. On the Demo guest, `proc-probe verify`
checks procfs metadata, process lifetime, CPU accounting, report refresh, and
SysRq permissions. `proc-probe remount` exercises the read-only remount on a
disposable ext4 guest disk. After a reboot, `proc-probe persist` verifies that
the synced file survived.

The report layouts and command syntax follow the Linux documentation.
[Procfs documentation](https://docs.kernel.org/filesystems/proc.html) ·
[Magic SysRq documentation](https://docs.kernel.org/admin-guide/sysrq.html)
