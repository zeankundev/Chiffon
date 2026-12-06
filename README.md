<img width="1396" height="404" alt="image" src="https://github.com/user-attachments/assets/3a527007-f556-43cf-86a2-f10c9f621caa" />

# Chiffon
A Unix-like **hybrid kernel** (microkernel core with kernel-space essential services and user-space device servers reached through IPC) + operating system for aarch64, x86_64, and 32-bit x86.

## How it works

Boot, exception dispatch, scheduling, processes, virtual and physical memory, IPC and capability enforcement run in the kernel. VFS, block I/O, the network stack, primary input, VT and timers call their trusted kernel transports directly.

The loader launches the framebuffer and USB HID services in separate user address spaces. The framebuffer process receives an exclusive pixel-buffer grant. The HID process receives bounded copies of USB reports over IPC. Kernel drivers retain xHCI, removable storage, DMA and interrupt routing. A server's exit wakes waiting callers with `-EPIPE`. The loader can launch a replacement, and clients look up its new port. [Subsystem placement](docs/hybrid/MANIFEST.md) · [Tested configurations](docs/RELEASE_EVIDENCE.md)

The kernel returns empty user page tables to the frame allocator when mappings are removed. The VFS reclaims the least recently used idle disk buffers when a heap allocation needs space. The cache targets one quarter of the heap and can retain one larger buffer for sequential reads. `/proc/meminfo` reports both memory pools and includes reclaimable file data in `MemAvailable`. [Memory manager](kernel/mm.c) · [VFS cache](kernel/vfs.c)

## Building & Running
To build the `demo` environment, only run this.
```bash
make run      # Standard boot: serial console (UART)
make run-gfx  # Graphical boot: framebuffer window + keyboard
make run ARCH=x86  # 32-bit x86 PC target (PAE/NX CPU required)
```

To build your own environment, either run any of these commands.
```bash
make run ENV=<my-env>     # Standard boot: serial console (UART)
make run-gfx ENV=<my-env>  # Graphical boot: framebuffer window + keyboard
```

### HTTPS in BusyBox and milkOS 2

Build a target-matched static BusyBox with `tools/chiffon-busybox-config.sh`.
Use a BusyBox source revision whose OpenSSL Wget backend supports
`-verify_hostname`. The config selects that backend and disables the internal TLS fallback.
Build OpenSSL for the same Linux architecture with `no-shared no-module -static`.
Supply a PEM bundle of trusted roots from your host or organization.

```sh
make run ENV=busybox ARCH=x86_64 \
  BUSYBOX=/path/to/static/busybox \
  OPENSSL_BIN=/path/to/static/openssl \
  CA_CERTS=/etc/ssl/certs/ca-certificates.crt
```

Use `ARCH=aarch64` with AArch64 binaries. The image installs the bundle as
`/etc/ssl/cert.pem`. The QEMU launch uses a CPU that supplies entropy through
RDRAND on x86_64 or RNDR on AArch64. The guest reads the UTC hardware clock for
certificate validity checks. The QEMU image defaults to the user-network DNS
server at `10.0.2.3` when the rootfs overlay supplies no `/etc/resolv.conf`.
In the guest, `wget https://example.com/` should succeed and
`wget https://wrong.host.badssl.com/` should fail.

For milkOS 2, use `ENV=milkos2` with the same TLS inputs and supply the
environment's `MUSL` and `OPENRC_STAGE` paths.

## Bootable x86 ISO

`make iso ARCH=x86_64` or `make iso ARCH=x86` creates a BIOS El Torito image,
loaded by GRUB via Multiboot 1. Most environments are embedded as an
initramfs. The milkOS 2 ISO carries its ext4 root as a boot module and uses a
tiny embedded initramfs; see [the desktop guide](docs/milkos2-x11.md).
The 32-bit target requires a PAE- and NX-capable CPU and maps up to
1 GiB of physical RAM; it uses the project's 32-bit user-program ABI.

The project is being used from Windows, but GRUB's ISO authoring tools are
Linux tools. Run the following once from an Ubuntu WSL terminal (not PowerShell):

```bash
sudo apt update
sudo apt install -y grub-pc-bin grub-common xorriso make gcc binutils cpio
cd /mnt/c/Users/Zean/Chiffon
make ENV=demo ARCH=x86_64 iso
make ENV=demo ARCH=x86 iso
```

Test the resulting ISO from the same WSL terminal (install `qemu-system-x86`
if necessary):

```bash
qemu-system-x86_64 -m 256 -cdrom build/demo/x86_64-qemu/chiffon-x86_64.iso -serial stdio -no-reboot
qemu-system-i386 -m 256 -cdrom build/demo/x86-qemu/chiffon-x86.iso -serial stdio -no-reboot
```

The 32-bit image targets BIOS-compatible x86 systems; physical machine support
and devices beyond the QEMU PC profile require separate hardware testing.

## Contributing with AI
Yes, you are **allowed and encouraged** to deliver AI-generated code changes. Please verify and document implementation details in [AGENTS.md](AGENTS.md) and [PLAN.md](PLAN.md).
