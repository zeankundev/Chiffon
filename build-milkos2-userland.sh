#!/usr/bin/env bash
# milkOS 2 / Chiffon x86_64 userland and image builder.
# Run on a Debian/Ubuntu x86_64 Linux host: ./build-milkos2-userland.sh
# The first run installs host build packages with sudo (or apt-get as root),
# downloads source code, and can take substantial disk space and time.
# Outputs are kept in ./milkos2-build; rerun to retry a failed build.
# Optional: WORKSPACE=/absolute/path JOBS=4 ./build-milkos2-userland.sh
# External sources are pinned below. When this script is in a Chiffon source
# tree, that tree (including saved local edits) is used instead of a clone.
# Alpine package versions and the CA bundle are
# resolved by the Chiffon build at build time and can change over time.
set -Eeuo pipefail
umask 022
export DEBIAN_FRONTEND=noninteractive
trap 'echo "Build failed at line $LINENO. See the output and logs in $WORKSPACE/log and $WORKSPACE/x11/log." >&2' ERR

[ "$(uname -s)" = Linux ] && [ "$(uname -m)" = x86_64 ] || { echo 'This builder currently supports x86_64 Linux hosts only.' >&2; exit 1; }
command -v apt-get >/dev/null || { echo 'This builder requires Debian or Ubuntu and apt-get.' >&2; exit 1; }
WORKSPACE=${WORKSPACE:-$PWD/milkos2-build}
mkdir -p "$WORKSPACE"
WORKSPACE=$(cd "$WORKSPACE" && pwd -P)
SCRIPT_DIR=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd -P)
if [ -f "$SCRIPT_DIR/Makefile" ] && [ -f "$SCRIPT_DIR/kernel/proc.c" ] &&
   [ -f "$SCRIPT_DIR/tools/chiffon-busybox-config.sh" ]; then
    CHIFFON_DIR=$SCRIPT_DIR
    CHIFFON_LOCAL=1
else
    CHIFFON_DIR=$WORKSPACE/src/chiffon
    CHIFFON_LOCAL=0
fi
JOBS=${JOBS:-$(nproc)}
[[ $JOBS =~ ^[1-9][0-9]*$ ]] || { echo 'JOBS must be a positive integer.' >&2; exit 1; }
mkdir -p "$WORKSPACE"/{src,out,log,stamps}
if [ "$(id -u)" -eq 0 ]; then SUDO=(); else
    command -v sudo >/dev/null || { echo 'Install sudo or run as root to install host dependencies.' >&2; exit 1; }
    SUDO=(sudo)
fi
printf '\nInstalling host dependencies (sudo may request your password)...\n'
"${SUDO[@]}" apt-get update
"${SUDO[@]}" apt-get install -y build-essential git curl ca-certificates musl-tools meson ninja-build pkg-config patchelf autoconf automake libtool python3 python3-mako python3-packaging python3-setuptools bison flex gperf gettext xfonts-utils xutils-dev x11proto-dev libxml2-utils xsltproc xz-utils bzip2 perl e2fsprogs cpio qemu-system-x86

checkout() {
    local name=$1 url=$2 rev=$3 dir="$WORKSPACE/src/$1"
    if [ ! -d "$dir/.git" ]; then git clone "$url" "$dir"; fi
    git -C "$dir" fetch origin "$rev"
    if [ "$(git -C "$dir" rev-parse HEAD)" != "$rev" ]; then
        if [ -n "$(git -C "$dir" status --porcelain)" ]; then
            echo "Refusing to overwrite modified source tree: $dir" >&2; exit 1
        fi
        git -C "$dir" checkout --detach "$rev"
    fi
}
run_step() {
    local name=$1; shift
    if [ -f "$WORKSPACE/stamps/$name" ]; then echo "Already built: $name"; return; fi
    echo "Building $name (log: $WORKSPACE/log/$name.log)"
    if ! "$@" >"$WORKSPACE/log/$name.log" 2>&1; then
        tail -n 60 "$WORKSPACE/log/$name.log" >&2
        echo "Failed: $name" >&2; exit 1
    fi
    touch "$WORKSPACE/stamps/$name"
}
checkout musl https://github.com/kraj/musl.git 77eea77896d23fe8fb8455c5057d349267974a4f
checkout busybox https://github.com/mirror/busybox.git 371fe9f71d445d18be28c82a2a6d82115c8af19d
checkout openssl https://github.com/openssl/openssl.git 94e500bb994bd5110ce01254bbd35fd023d16f22
checkout openrc https://github.com/OpenRC/openrc.git c9831d29ac1796375192ee4b9dddcc3c09ef1e44
if [ "$CHIFFON_LOCAL" = 0 ]; then
    checkout chiffon https://github.com/zeankundev/Chiffon.git e683d81907ce60ff57eee83eabfdcb7816d31005
else
    echo "Using local Chiffon source: $CHIFFON_DIR"
fi

build_musl() {
    cd "$WORKSPACE/src/musl"
    ./configure --prefix="$WORKSPACE/musl"
    make -j"$JOBS"
    make install
}
build_busybox() {
    cd "$WORKSPACE/src/busybox"
    # Use Chiffon's configuration: static, OpenSSL wget, hostname verification.
    sh "$CHIFFON_DIR/tools/chiffon-busybox-config.sh"
    make -j"$JOBS" CC=musl-gcc
    install -m 755 busybox "$WORKSPACE/out/busybox"
}
build_openssl() {
    cd "$WORKSPACE/src/openssl"
    CC=musl-gcc ./Configure linux-x86_64 no-shared no-module no-tests -static --prefix="$WORKSPACE/openssl"
    make -j"$JOBS" build_sw
    install -m 755 apps/openssl "$WORKSPACE/out/openssl"
}
build_openrc() {
    cd "$WORKSPACE/src/openrc"
    # Match the local OpenRC stage: omit the two unsupported daemon tools.
    python3 - <<'OPENRC_PY'
from pathlib import Path
p = Path('src/meson.build')
s = p.read_text()
for name in ('start-stop-daemon', 'supervise-daemon'):
    old = "subdir('%s')" % name
    if '# ' + old in s:
        continue
    if s.count(old) != 1:
        raise SystemExit('Unexpected OpenRC source: ' + old)
    s = s.replace(old, '# ' + old)
p.write_text(s)
OPENRC_PY
    rm -rf build
    CC=musl-gcc meson setup build --prefix=/ --libdir=lib --libexecdir=lib --sysconfdir=/etc --default-library=static -Dc_link_args=-static -Daudit=disabled -Dselinux=disabled -Dpam=false -Dsysvinit=false
    ninja -C build -j "$JOBS"
    DESTDIR="$WORKSPACE/openrc-stage" ninja -C build install
}
run_step musl build_musl
run_step busybox build_busybox
run_step openssl build_openssl
run_step openrc build_openrc
cp /etc/ssl/certs/ca-certificates.crt "$WORKSPACE/out/cacert.pem"
for binary in "$WORKSPACE/out/busybox" "$WORKSPACE/out/openssl"; do
    if readelf -l "$binary" | grep -q INTERP; then echo "Expected a static executable: $binary" >&2; exit 1; fi
done

# X11 build follows the existing milkOS 2 Xorg stage recipe. Kept in this
# file so a Gist download has no additional script dependencies.
build_x11() (
MUSL=${MUSL:-/usr/local/musl}
W="$WORKSPACE/x11"
SRC=$W/src; STAGE=$W/stage; LOG=$W/log
DONE=$W/done
J=$JOBS
ARCH=x86_64
case $ARCH in
  x86_64) MUSL_LOADER=ld-musl-x86_64.so.1 ;;
  aarch64) MUSL_LOADER=ld-musl-aarch64.so.1 ;;
  *) echo "unsupported X11 target: $ARCH (choose x86_64 or aarch64)" >&2; exit 1 ;;
esac
mkdir -p "$SRC" "$STAGE" "$LOG" "$DONE"

stamp_key() {
  local key=${1##*/}
  key=${key%.tar.xz}; key=${key%.tar.gz}; key=${key%.tar.bz2}; key=${key%.tgz}
  printf '%s' "$key"
}

export PKG_CONFIG_SYSROOT_DIR="$STAGE"
MUSL_CC=${MUSL_CC:-$(command -v musl-gcc || true)}
[ -n "$MUSL_CC" ] || { echo "musl-gcc not found: sudo apt install musl-tools" >&2; exit 1; }
export CC="$MUSL_CC"
export CFLAGS="-O2 -std=gnu11" CPPFLAGS="-I$STAGE/usr/include" LDFLAGS="-L$STAGE/usr/lib"
export PKG_CONFIG_LIBDIR="$STAGE/usr/lib/pkgconfig:$STAGE/usr/share/pkgconfig"
export PATH="$STAGE/usr/bin:$PATH"
export PYTHONPATH="$STAGE/usr/lib/python3/site-packages:$STAGE/usr/lib/python3/dist-packages:${PYTHONPATH:-}"

fetch() {                       # prints the unpacked source dir
  local f=$SRC/$(basename "$1")
  if [ ! -f "$f" ]; then curl --retry 3 -fL -o "$f.tmp" "$1" >&2 && mv "$f.tmp" "$f"; fi
  local first; first=$(tar -tf "$f" | sed -n "1p"); local d=$SRC/${first%%/*}
  [ -d "$d" ] || tar -xf "$f" -C "$SRC"
  echo "$d"
}
auto() {
  local url=$1; shift; local d key; key=$(stamp_key "$url")
  if [ -f "$DONE/$key" ]; then echo "cached $key"; return; fi
  d=$(fetch "$url")
  (cd "$d" && ./configure --prefix=/usr "$@" && make -j"$J" && make DESTDIR="$STAGE" install \
    && find "$STAGE" -name '*.la' -delete) \
    >"$LOG/$(basename "$d").log" 2>&1 || { echo "FAILED $d (see $LOG)"; exit 1; }
  touch "$DONE/$key"
  echo "ok $(basename "$d")"
}
meson_b() {
  local url=$1; shift; local d key; key=$(stamp_key "$url")
  if [ -f "$DONE/$key" ]; then echo "cached $key"; return; fi
  d=$(fetch "$url")
  (cd "$d" && rm -rf build && meson setup build --prefix=/usr --libdir=lib --buildtype=release "$@" && ninja -C build && \
    DESTDIR="$STAGE" ninja -C build install && find "$STAGE" -name '*.la' -delete) \
    >"$LOG/$(basename "$d").log" 2>&1 || { echo "FAILED $d (see $LOG)"; exit 1; }
  touch "$DONE/$key"
  echo "ok $(basename "$d")"
}
libsha1() {
  local url=https://github.com/dottedmag/libsha1/archive/refs/tags/0.3.tar.gz
  local key=libsha1-0.3 d
  if [ -f "$DONE/$key" ]; then echo "cached $key"; return; fi
  d=$(fetch "$url")
  (cd "$d" && ./autogen.sh && ./configure --prefix=/usr --libdir=/usr/lib && make -j"$J" libsha1.la && \
    make DESTDIR="$STAGE" install-libLTLIBRARIES install-pkgconfigDATA install-includeHEADERS && \
    find "$STAGE" -name '*.la' -delete) \
    >"$LOG/$key.log" 2>&1 || { echo "FAILED $key (see $LOG)"; exit 1; }
  touch "$DONE/$key"
  echo "ok $key"
}

X=https://www.x.org/releases/individual

# Protocol and base libs
auto $X/util/util-macros-1.20.1.tar.xz
meson_b $X/proto/xorgproto-2024.1.tar.xz
auto $X/lib/libXau-1.0.11.tar.xz
auto $X/lib/xtrans-1.5.2.tar.xz
auto https://xorg.freedesktop.org/archive/individual/xcb/xcb-proto-1.17.0.tar.xz
XCB_PYTHON=$(find "$STAGE" -type d -name xcbgen -print -quit)
[ -n "$XCB_PYTHON" ] || { echo "xcbgen missing from X11 stage" >&2; exit 1; }
export PYTHONPATH="$(dirname "$XCB_PYTHON"):$PYTHONPATH"
auto https://xorg.freedesktop.org/archive/individual/xcb/libxcb-1.17.0.tar.xz --enable-xinput

auto $X/lib/libICE-1.1.1.tar.xz
auto $X/lib/libSM-1.2.4.tar.xz

# Xlib and extensions the apps need
auto $X/lib/libX11-1.8.10.tar.xz
auto $X/lib/libXext-1.3.6.tar.xz
auto $X/lib/libXrender-0.9.11.tar.xz
auto $X/lib/libXfixes-6.0.1.tar.xz
auto $X/lib/libXi-1.8.2.tar.xz
auto $X/lib/libXtst-1.2.5.tar.xz
auto $X/lib/libXt-1.3.0.tar.xz
auto $X/lib/libXmu-1.2.1.tar.xz
auto $X/lib/libXpm-3.5.17.tar.xz
auto $X/lib/libXaw-1.0.16.tar.xz
auto $X/lib/libxkbfile-1.1.2.tar.xz
auto https://zlib.net/fossils/zlib-1.3.1.tar.gz
auto $X/lib/libfontenc-1.1.8.tar.xz

# Font, pixel, and keymap support for the server
meson_b https://cairographics.org/releases/pixman-0.43.4.tar.gz
auto https://download.savannah.gnu.org/releases/freetype/freetype-2.13.3.tar.xz --without-harfbuzz --without-png --without-brotli --without-bzip2
auto $X/lib/libXfont2-2.0.6.tar.xz           # add --disable-freetype if you skip freetype
meson_b $X/lib/libpciaccess-0.18.tar.xz
auto $X/font/font-util-1.4.1.tar.xz
# Font-util pkg-config variables are host paths; don't apply the sysroot when
# these packages compute their installation directory, or DESTDIR gets doubled.
if [ ! -f "$STAGE/usr/share/fonts/X11/misc/6x13.pcf.gz" ]; then
  rm -f "$DONE/font-misc-misc-1.1.3" "$DONE/font-cursor-misc-1.0.4"
fi
PKG_CONFIG_SYSROOT_DIR= auto $X/font/font-misc-misc-1.1.3.tar.xz
PKG_CONFIG_SYSROOT_DIR= auto $X/font/font-cursor-misc-1.0.4.tar.xz
auto $X/data/xbitmaps-1.1.3.tar.xz
auto $X/app/xkbcomp-1.4.7.tar.xz
auto $X/lib/libxshmfence-1.3.2.tar.xz
meson_b $X/data/xkeyboard-config/xkeyboard-config-2.42.tar.xz
meson_b $X/lib/libxcvt-0.1.2.tar.xz
libsha1

# X server: fbdev display, no GL, DRM, udev, systemd, libunwind, or xwayland.
# Option names are from memory: confirm in meson_options.txt.
rm -f "$DONE/xorg-server-21.1.13"
meson_b $X/xserver/xorg-server-21.1.13.tar.xz \
  -Dxorg=true -Dxephyr=false -Dxvfb=false -Dxnest=false -Dxwin=false -Dxquartz=false \
  -Dglamor=false -Dglx=false -Ddrm=false -Dpciaccess=true -Ddri1=false -Ddri2=false -Ddri3=false \
  -Ddefault_font_path=/usr/share/fonts/X11/misc \
  -Dudev=false -Dudev_kms=false -Dsystemd_logind=false -Dhal=false -Dlibunwind=false \
  -Dint10=false -Dvgahw=false -Dsuid_wrapper=false \
  -Dxinerama=false -Dxv=false -Dxvmc=false -Ddga=false -Dxace=false -Dxselinux=false \
  -Dxcsecurity=false -Dxf86bigfont=false -Dxdmcp=false -Dsecure-rpc=false \
  -Dxf86-input-inputtest=false -Ddocs=false -Ddevel-docs=false -Ddocs-pdf=false

# Driver and clients
export CPPFLAGS="$CPPFLAGS -I$SRC/xorg-server-21.1.13/hw/xfree86/common -I$SRC/xorg-server-21.1.13/include -I$SRC/xorg-server-21.1.13/Xext"
FBDEV_SRC=$(fetch $X/driver/xf86-video-fbdev-0.5.0.tar.bz2)
if [ ! -f "$DONE/xf86-video-fbdev-0.5.0" ]; then
  # Restore a clean source on retry before applying the patch.
  rm -rf "$FBDEV_SRC"
  tar -xf "$SRC/xf86-video-fbdev-0.5.0.tar.bz2" -C "$SRC"
  # Upstream fbdev still refers to PCI and RAC APIs removed from current
  # Xorg. The MilkOS display uses the platform framebuffer without PCI.
  python3 - "$FBDEV_SRC/src/fbdev.c" <<'PY'
from pathlib import Path
import sys
p = Path(sys.argv[1])
s = p.read_text()
for marker in ('#ifdef XSERVER_LIBPCIACCESS\n#include <pciaccess.h>',
               '#ifdef XSERVER_LIBPCIACCESS\nstatic Bool FBDevPciProbe(DriverPtr drv, int entity_num,',
               '#ifdef XSERVER_LIBPCIACCESS\n    fbdev_device_match,',
               '#ifdef XSERVER_LIBPCIACCESS\nstatic const struct pci_id_match'):
    start = s.find(marker)
    if start >= 0:
        end = s.index('#endif', start) + len('#endif')
        s = s[:start] + s[end:]
s = s.replace('#ifndef XSERVER_LIBPCIACCESS\n\tint bus,device,func;\n#endif\n', '')
# Remove PCI bus discovery and entity setup; only the generic fb slot is used.
start = s.index('\t    if (devSections[i]->busID) {')
end = s.index('\n\t    if (fbdevHWProbe', start)
s = s[:start] + s[end:]
start = s.index('\t\tif (isPci) {')
end = s.index('\n\t\t} else if (isIsa) {', start)
s = s[:start] + '\t\tif (FALSE) { /* framebuffer is a platform device */' + s[end:]
# Strip the legacy RAC/PCI preinit guard (compiled out when pciaccess is enabled).
start = s.find('\n#ifndef XSERVER_LIBPCIACCESS\n\tpScrn->racMemFlags')
if start >= 0:
    end = s.index('\n#endif', start) + len('\n#endif')
    s = s[:start] + s[end:]
p.write_text(s)
PY
  (cd "$FBDEV_SRC" && ./configure --prefix=/usr --enable-pciaccess=no && make -j"$J" && \
    make DESTDIR="$STAGE" install && find "$STAGE" -name '*.la' -delete) \
    >"$LOG/xf86-video-fbdev-0.5.0.log" 2>&1 || { echo "FAILED $FBDEV_SRC (see $LOG)"; exit 1; }
  touch "$DONE/xf86-video-fbdev-0.5.0"
fi
# xterm's termcap compatibility layer includes curses.h. Build the target
# ncurses headers/library before configuring xterm so it does not pick up a
# host curses library or fail with a missing header.
auto https://ftp.gnu.org/gnu/ncurses/ncurses-6.5.tar.gz \
  --with-shared --without-debug --without-ada --without-cxx \
  --without-cxx-binding --disable-widec --without-progs --without-tests
auto https://invisible-mirror.net/archives/xterm/xterm-397.tgz
auto $X/app/xclock-1.1.1.tar.xz --without-xft
auto $X/app/twm-1.0.12.tar.xz
auto $X/app/xdpyinfo-1.3.4.tar.xz

# Rewrite interpreters so the binaries load target musl from the path Chiffon uses.
for f in "$STAGE"/usr/bin/* "$STAGE"/usr/sbin/* "$STAGE"/usr/lib/xorg/Xorg; do
  [ -f "$f" ] && patchelf --print-interpreter "$f" >/dev/null 2>&1 && \
    patchelf --set-interpreter "/lib/$MUSL_LOADER" "$f"
done
echo "stage ready: $STAGE"
true

)
build_x11

for f in usr/bin/Xorg usr/bin/twm usr/bin/xterm usr/bin/xclock usr/lib/xorg/modules/drivers/fbdev_drv.so usr/lib/xorg/modules/libfbdevhw.so; do
    [ -e "$WORKSPACE/x11/stage/$f" ] || { echo "X11 stage is missing $f" >&2; exit 1; }
done
printf '\nBuilding Chiffon milkOS 2 image...\n'
cd "$CHIFFON_DIR"
make -j"$JOBS" ENV=milkos2 ARCH=x86_64 JOBS="$JOBS" \
    BUSYBOX="$WORKSPACE/out/busybox" OPENSSL_BIN="$WORKSPACE/out/openssl" \
    CA_CERTS="$WORKSPACE/out/cacert.pem" MUSL="$WORKSPACE/musl" \
    OPENRC_STAGE="$WORKSPACE/openrc-stage" CHIFFON_X11=1 \
    X11_STAGE="$WORKSPACE/x11/stage" all
cat <<EOF

Build complete.
Userland: $WORKSPACE/out
OpenRC:   $WORKSPACE/openrc-stage
X11:      $WORKSPACE/x11/stage
Image:    $CHIFFON_DIR/build/milkos2/x86_64-qemu/disk.img
To boot with a graphical QEMU window:
  cd "$CHIFFON_DIR"
  make ENV=milkos2 ARCH=x86_64 BUSYBOX="$WORKSPACE/out/busybox" OPENSSL_BIN="$WORKSPACE/out/openssl" CA_CERTS="$WORKSPACE/out/cacert.pem" MUSL="$WORKSPACE/musl" OPENRC_STAGE="$WORKSPACE/openrc-stage" CHIFFON_X11=1 X11_STAGE="$WORKSPACE/x11/stage" run-gfx
Then run startx inside milkOS 2.
EOF
