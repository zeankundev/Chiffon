# Linux desktop compatibility evidence

Chiffon's existing hybrid boundary keeps TTY/input and the framebuffer transport in the kernel and the framebuffer service in user space. Linux desktop compatibility is a separate ABI and userspace goal; the interfaces below describe source coverage and prerequisites, not a claim that an unmodified Wayland desktop works. Record the exact commit, architecture, board, configuration, toolchain and results for every run. Source inspection is not runtime qualification.

| Area | Current evidence and remaining work |
| --- | --- |
| Process, memory and libc | `kernel/syscall.c` dispatches `clone`, futex, `mmap`, `mprotect`, `munmap` and other Linux-numbered calls; `kernel/proc.c` contains a PT_INTERP loader. Semantics, threading, TLS, dynamic linking and both architectures need broader musl tests. |
| Event loops | `poll`/`ppoll`, `epoll` and eventfd paths are present in source; signal masks, flags, edge cases and readiness require testing. The probe below checks one nonblocking eventfd and epoll path. |
| Local IPC | `kernel/socket.c` implements AF_UNIX and `kernel/syscall.c` dispatches socketpair, sendmsg and recvmsg. Currently `sendmsg` rejects ancillary data with `EOPNOTSUPP` before sending bytes, so SCM_RIGHTS and Wayland shared-memory descriptor passing remain a gap. The probe checks plain traffic separately before testing descriptor passing. |
| Display and input ioctls/devices | `kernel/fb.c` implements a subset of fbdev ioctls; `/dev/fb0`, `/dev/tty0` direct-key mode and `/dev/input/event0` are used by the documented X11 bridge. Linux evdev, DRM/KMS, input discovery, modesetting and their complete ioctl contracts are not established by this probe. |
| Protocols | [X11 desktop](milkos2-x11.md) describes an x86_64 Xorg fbdev stage and user-space input bridge; reproduce its instructions for evidence on a specific build. Wayland compositor, core globals, client protocol, shared buffers and session services need implementation and end-to-end validation. X11 is not evidence of Wayland compatibility. |

## Human musl probe

`tools/release/musl_desktop_probe.c` uses ordinary Linux musl interfaces without Chiffon headers. It checks `getauxval(AT_EXECFN)`, anonymous memory and protection, a nonblocking eventfd with epoll, and local socket readiness plus descriptor transfer. It is a limited prerequisite probe, not a compositor, X11 or full ABI test. A failed stage, timeout, missing loader or crash is a failure or incomplete result, not a pass. Use a fresh image and save the serial transcript; do not replace the guest's system loader or libraries on a valuable image.

On a Linux build host, provide complete target musl cross toolchains and sysroots for each target (including static libc, dynamic musl loader and shared libraries). Set `CC` to the appropriate compiler executable, for example an x86_64-linux-musl or aarch64-linux-musl cross compiler. From the repository root, build each architecture separately with the same source:

```sh
"$CC" -std=c11 -Wall -Wextra -Werror -static tools/release/musl_desktop_probe.c -o musl-desktop-static
"$CC" -std=c11 -Wall -Wextra -Werror tools/release/musl_desktop_probe.c -o musl-desktop-dynamic
readelf -h -l musl-desktop-static
readelf -h -l musl-desktop-dynamic
sha256sum musl-desktop-static musl-desktop-dynamic
```

Confirm the ELF machine matches the guest and the static binary has no `INTERP` segment. For the dynamic binary, record its `INTERP` path and install the matching target musl loader and any required shared libraries in a disposable guest image at their expected paths. The milkOS2 image normally uses the target Alpine package loader; `MUSL_LIBC` or `MUSL` can override it when building the image (`MUSL_LIBC` takes precedence and `MUSL` selects `$MUSL/lib/libc.so`). Match the loader and libraries to the target and binary. Use the image's supported staging process to copy the unchanged binaries into the guest. Repeat for x86_64 and AArch64; do not use a host-architecture binary for the other guest. Record the compiler and musl versions, sysroot, loader path, hashes, image and kernel commit.

In each guest, invoke each binary by its explicit path (for example `./musl-desktop-static`), first static and then, if its loader and libraries are available, dynamic, under a human-controlled timeout. A complete successful run exits zero and prints `PASS execfn`, `PASS memory`, `PASS eventfd-epoll`, `PASS unix-poll`, `PASS unix-poll-fd-passing`, and `PASS musl-desktop-probe`. Currently the expected SCM_RIGHTS gap prevents the final two markers; record the first `FAIL` line or timeout and exit status, and retain earlier markers as partial observations. If the dynamic prerequisites cannot be installed, record that run as not performed. Passing does not establish full eventfd semantics, descriptor lifetime/cleanup, shared file mappings, process/thread correctness, graphics, or protocol interoperability.

## Installed application cohort

The default milkOS2 Alpine package list in `env/milkos2/build.sh` is `fastfetch python3 bash curl nano htop`; a `CHIFFON_PACKAGES` override changes the cohort. On a disposable image, record the selected package versions, architecture, image and kernel commit, and capture the complete guest transcript. Run each separately with a human-controlled timeout; record missing commands, failures, hangs and exit status. These local workloads require no network:

```sh
bash -c 'x=desktop; printf "bash:%s:%s\n" "$x" "$((6 * 7))"'
python3 -c 'import json; print("python:" + json.dumps({"value": 42}, sort_keys=True))'
printf 'desktop\n' > /tmp/curl-probe
curl -fsS file:///tmp/curl-probe
```

Expected output is `bash:desktop:42`, `python:{"value": 42}`, and `desktop`, respectively, with zero exit status. For `nano`, open a new temporary file, type `desktop`, save it and exit, then inspect its contents; record the terminal and manual result. Run `fastfetch` and `htop` interactively only if the terminal supports them, then quit and record whether the shell remains responsive. This is an application smoke cohort, not a desktop interoperability or storage durability qualification.
