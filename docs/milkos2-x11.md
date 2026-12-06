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

Window titles, menus, icons, and resize labels use the same 6×13 bitmap
typeface as `xterm`. The Latin-1 variant supplies the ASCII glyphs that Xlib's
UTF-8 font set uses for these labels.

Chiffon hides the console cursor and pauses console drawing while Xorg or any
other client holds a writable `/dev/fb0` mapping. Clients that draw with
`write()` take over on their first successful write and release the display
when that open file closes. The console repaints when the last graphics user
releases the display.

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

For BIOS/VirtualBox boot, use the same build inputs but run `make ... iso`
instead of `run-gfx`. Boot the resulting
`build/milkos2/x86_64-qemu/chiffon-milkos2-x86_64.iso` directly. It contains
the kernel and an ext4 root filesystem loaded by GRUB as a separate module;
the kernel's embedded initramfs remains empty. The root module occupies RAM,
and changes made in this live session do not survive reboot. Allow enough RAM
for the entire root image as well as the kernel and applications. This BIOS
image requires compatible hardware; native UEFI boot is not supported. A QEMU
boot with the existing 224 MiB root image used 1 GiB of guest RAM; larger
desktop builds need more memory.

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

X11-enabled images also install PCManFM (file manager), feh (image viewer),
and xcalc (calculator) from the configured Alpine repositories. Left-click the
desktop to open the twm menu and choose Image Viewer. Type the path of a PNG,
JPEG, GIF, BMP, or WebP file and press Enter; close the image window to choose
another, or enter an empty path to quit. You can also run `feh image.png` from
xterm. To try a bundled PNG, enter `/usr/share/feh/images/feh.png`.
The image build installs these packages in addition to any packages
specified with `CHIFFON_PACKAGES`; it needs access to the Alpine repositories.
These additional applications have not yet been validated in a Chiffon guest.

The first stage build needs the usual host Xorg build tools (`musl-gcc`, Meson,
Ninja, `patchelf`, and `mkfontdir`). The x86_64 Xorg stage script downloads
upstream X.Org sources into `~/milkos2-userland/x11/src` and records build logs
under `x11/log`.
