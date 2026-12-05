# X11 desktop on milkOS 2

milkOS 2 can carry a small X11 desktop using Xorg's `fbdev` driver, `twm`,
`xterm`, and `xclock`. It draws into Chiffon's existing `/dev/fb0` interface.
Keyboard and pointer events are forwarded by the userland `xinput-bridge` from
`/dev/tty0` direct-key mode and `/dev/input/event0`. No graphics server or
input handling is moved into the kernel.

The staged `twm` defaults use live window movement and avoid server grabs
during moves so the input bridge can deliver mouse events while dragging.
Personal `~/.twmrc` files override those defaults and should include both
`NoGrabServer` and `OpaqueMove` to retain this behavior.

The current built X11 stage and input bridge are x86_64. Build and boot the
desktop image from the Chiffon checkout:

```sh
cd ~/milkos2-userland
ARCH=x86_64 ./x11/x11-build.sh

cd ~/Chiffon
make ENV=milkos2 ARCH=x86_64 BUSYBOX=$HOME/milkos2-userland/out/busybox \
  OPENRC_STAGE=$HOME/openrc-stage CHIFFON_X11=1 \
  X11_STAGE=$HOME/milkos2-userland/x11/stage run-gfx
```

The bridge target is built by the milkOS image build and copied to
`build/milkos2/x86_64-qemu/userland/xinput-bridge`. To build it separately,
provide the X11 stage as the target sysroot:

```sh
make ENV=milkos2 ARCH=x86_64 X11_SYSROOT=$HOME/milkos2-userland/x11/stage \
  xinput-bridge
```

At the guest shell, run `startx`. Xorg uses `/dev/fb0`; `twm` manages windows,
`xclock` opens a small clock, and `xterm` provides a shell. Keyboard and mouse
input in the graphical QEMU window reaches X clients. Exit the desktop by
typing `exit` at the xterm shell prompt; `startx` then stops
the supporting processes and returns to the guest console.

The first stage build needs the usual host Xorg build tools (`musl-gcc`, Meson,
Ninja, `patchelf`, and `mkfontdir`). The x86_64 Xorg stage script downloads
upstream X.Org sources into `~/milkos2-userland/x11/src` and records build logs
under `x11/log`.
