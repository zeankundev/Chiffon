#!/bin/sh
set -e
ROOT=${1:?usage: build.sh ROOTFS ARCH CROSS REPO}
ARCH=${2:-${ARCH:-x86_64}}
REPO=${4:-$(dirname "$0")/../..}
OPENRC_STAGE=${OPENRC_STAGE:?set OPENRC_STAGE=\$HOME/openrc-stage}

# ---- Alpine package settings ---------------------------------------------
ALPINE_BRANCH=${ALPINE_BRANCH:-v3.21}
ALPINE_MIRROR=${ALPINE_MIRROR:-https://dl-cdn.alpinelinux.org/alpine}
# OpenRC comes from OPENRC_STAGE, so it is never installed from Alpine.
CHIFFON_PACKAGES=${CHIFFON_PACKAGES:-"fastfetch python3 bash curl nano htop"}
WORK=${WORK:-$(mktemp -d)}
CHIFFON_CODENAME=${CHIFFON_CODENAME:-}   # optional build-time fallback
X11_STAGE=${X11_STAGE:-$HOME/milkos2-userland/x11/stage}
CHIFFON_X11=${CHIFFON_X11:-0}
if [ "$CHIFFON_X11" = 1 ]; then
    # Desktop applications and a scalable font for GTK/fontconfig clients.
    CHIFFON_PACKAGES="$CHIFFON_PACKAGES pcmanfm feh xcalc font-dejavu shared-mime-info"
fi

. "$REPO/tools/rootfs-https.sh"

fetch() { curl -fsSL "$1" -o "$2" 2>/dev/null || wget -qO "$2" "$1"; }

# Read the version of one package from an APKINDEX.tar.gz
pkg_version() {
    tar -xzOf "$1" APKINDEX 2>/dev/null | awk -v p="$2" '
        BEGIN { RS=""; FS="\n" }
        { n=""; v="";
          for (i=1; i<=NF; i++) {
              if ($i ~ /^P:/) n=substr($i,3)
              if ($i ~ /^V:/) v=substr($i,3)
          }
          if (n == p) { print v; exit }
        }'
}

# ---- BusyBox -------------------------------------------------------------
BB=${BUSYBOX:-$(command -v busybox || true)}
[ -n "$BB" ] && [ -f "$BB" ] || { echo "build.sh: no BusyBox found. Set BUSYBOX=/path/to/static/busybox" >&2; exit 1; }
if command -v readelf >/dev/null 2>&1 && readelf -l "$BB" 2>/dev/null | grep -q INTERP; then
    echo "build.sh: $BB is dynamically linked; Chiffon needs a STATIC BusyBox." >&2; exit 1
fi
if command -v readelf >/dev/null 2>&1; then
    m=$(readelf -h "$BB" 2>/dev/null | sed -n 's/^ *Machine: *//p')
    case "$ARCH:$m" in
        x86_64:*X86-64*|aarch64:*AArch64*) ;;
        *) echo "build.sh: $BB is '$m' but the target is $ARCH." >&2; exit 1;;
    esac
fi

mkdir -p "$ROOT/bin" "$ROOT/sbin" "$ROOT/usr/bin" "$ROOT/usr/sbin" "$ROOT/etc" \
         "$ROOT/tmp" "$ROOT/dev" "$ROOT/proc" "$ROOT/sys" "$ROOT/root" \
         "$ROOT/run" "$ROOT/var/log" "$ROOT/var/lib/rc" "$ROOT/lib"

# ---- OpenRC (static, musl), staged with DESTDIR --------------------------
cp -a "$OPENRC_STAGE/." "$ROOT/"
for f in sbin/openrc sbin/openrc-run lib/rc/sh/openrc-run.sh; do
    [ -e "$ROOT/$f" ] || { echo "build.sh: OpenRC stage is missing /$f" >&2; exit 1; }
done
mkdir -p "$ROOT/lib/rc/cache" "$ROOT/run/openrc" "$ROOT/run/lock"
install_https "$ROOT"

# ---- Alpine packages -----------------------------------------------------
# apk.static executes on the build host. Its --arch argument selects the
# guest packages, including the matching musl interpreter and libraries.
# Packages are installed with --no-scripts, and the Chiffon /etc files and
# BusyBox are written after this step, so Alpine's baselayout and busybox
# packages cannot overwrite them.
apk_install() {
    mkdir -p "$WORK/apk" "$WORK/keys"
    idx="$WORK/apk/APKINDEX.main.tar.gz"
    host_arch=$(uname -m)
    host_repo="$ALPINE_MIRROR/$ALPINE_BRANCH/main/$host_arch"
    fetch "$host_repo/APKINDEX.tar.gz" "$idx" \
        || { echo "build.sh: cannot fetch Alpine index" >&2; exit 1; }

    v=$(pkg_version "$idx" apk-tools-static)
    [ -n "$v" ] || { echo "build.sh: apk-tools-static not in index" >&2; exit 1; }
    fetch "$host_repo/apk-tools-static-$v.apk" "$WORK/apk/apk-tools-static.apk"
    tar -xzf "$WORK/apk/apk-tools-static.apk" -C "$WORK/apk" 2>/dev/null || true
    APK="$WORK/apk/sbin/apk.static"
    [ -x "$APK" ] || { echo "build.sh: apk.static not extracted" >&2; exit 1; }

    # Alpine signing keys, from the alpine-keys package
    if [ "$host_arch" != "$ARCH" ]; then
        fetch "$ALPINE_MIRROR/$ALPINE_BRANCH/main/$ARCH/APKINDEX.tar.gz" "$idx"
    fi
    kv=$(pkg_version "$idx" alpine-keys)
    fetch "$ALPINE_MIRROR/$ALPINE_BRANCH/main/$ARCH/alpine-keys-$kv.apk" "$WORK/apk/alpine-keys.apk"
    tar -xzf "$WORK/apk/alpine-keys.apk" -C "$WORK/keys" 2>/dev/null || true
    keysdir=$(find "$WORK/keys" -type d -path '*etc/apk/keys' | head -n 1)
    [ -n "$keysdir" ] || { echo "build.sh: alpine keys not found" >&2; exit 1; }

    "$APK" --root "$ROOT" --arch "$ARCH" --initdb --no-scripts \
        --keys-dir "$keysdir" \
        --repositories-file /dev/null \
        -X "$ALPINE_MIRROR/$ALPINE_BRANCH/main" \
        -X "$ALPINE_MIRROR/$ALPINE_BRANCH/community" \
        add musl $CHIFFON_PACKAGES \
        || { echo "build.sh: apk add failed" >&2; exit 1; }

    # Keep the repo list and keys inside the image so `apk update` works later
    mkdir -p "$ROOT/etc/apk/keys"
    cp "$keysdir"/* "$ROOT/etc/apk/keys/"
    cat > "$ROOT/etc/apk/repositories" <<EOF
$ALPINE_MIRROR/$ALPINE_BRANCH/main
$ALPINE_MIRROR/$ALPINE_BRANCH/community
EOF
}
apk_install

# ---- BusyBox (static, replaces the one Alpine installed) -----------------
cp "$BB" "$ROOT/bin/busybox"; chmod 755 "$ROOT/bin/busybox" 2>/dev/null || true

APPLETS=$("$BB" --list 2>/dev/null || true)
[ -n "$APPLETS" ] || APPLETS="sh ash cat ls echo mkdir rmdir rm cp mv ln pwd ps kill sleep date uname env \
  head tail wc grep sed awk sort uniq tr cut chmod touch true false test [ expr basename dirname dmesg \
  df free uptime whoami id hostname vi less more find xargs tee mount umount mountpoint reboot poweroff halt \
  ifconfig route wget"
skipped=""
for a in $APPLETS; do
    [ "$a" = busybox ] && continue
    ln -sf busybox "$ROOT/bin/$a" 2>/dev/null || skipped="$skipped $a"
done
[ -n "$skipped" ] && echo "build.sh: warning: could not link applets (skipped:$skipped). Build from ~/, not /mnt/c." >&2
rm -f "$ROOT/bin/sh"
ln -s busybox "$ROOT/bin/sh" 2>/dev/null || cp "$ROOT/bin/busybox" "$ROOT/bin/sh"

# OpenRC's dependency cache and boot scripts need these applets
missing=""
required="awk sed grep sort cat mount umount mountpoint ifconfig route hostname"
if [ -n "${OPENSSL_BIN:-}${CA_CERTS:-}" ]; then
    required="$required wget"
fi
for a in $required; do
    echo "$APPLETS" | grep -qw "$a" || missing="$missing $a"
done
[ -z "$missing" ] || { echo "build.sh: BusyBox is missing required applets:$missing" >&2; exit 1; }

# ---- musl dynamic loader (PT_INTERP that Chiffon's proc.c loads) ---------
case $ARCH in
    x86_64)  LD=ld-musl-x86_64.so.1 ;;
    aarch64) LD=ld-musl-aarch64.so.1 ;;
esac
loader=${MUSL_LIBC:-${MUSL:+$MUSL/lib/libc.so}}
if [ -n "$loader" ]; then
    machine=$(LC_ALL=C readelf -h "$loader" | sed -n 's/^ *Machine: *//p')
    case "$ARCH:$machine" in
        x86_64:*X86-64*|aarch64:*AArch64*) ;;
        *) echo "build.sh: wrong musl loader for $ARCH: $loader ($machine)" >&2; exit 1 ;;
    esac
    cp --remove-destination "$loader" "$ROOT/lib/$LD"
fi
[ -f "$ROOT/lib/$LD" ] || { echo "build.sh: missing target interpreter /lib/$LD" >&2; exit 1; }
ln -sf "$LD" "$ROOT/lib/libc.so"

# ---- /etc basics ---------------------------------------------------------
cat > "$ROOT/etc/profile" <<'EOP'
export PATH=/bin:/sbin:/usr/bin:/usr/sbin
export HOME=/root
if [ -r /etc/ssl/cert.pem ]; then
    export SSL_CERT_FILE="${SSL_CERT_FILE:-/etc/ssl/cert.pem}"
fi
alias ll='ls -l'
PS1='[\u@\h \w] (chiffon) \$ '

# Pid 1 is the init shell (chiffon.ini [init]). Boot OpenRC once, from it.
if [ "$$" = 1 ]; then
    openrc sysinit
    openrc boot
    openrc default
fi
echo "Welcome to Chiffon (OpenRC, musl)."
EOP

cat > "$ROOT/etc/passwd" <<'EOF'
root:x:0:0:root:/root:/bin/sh
EOF
cat > "$ROOT/etc/group" <<'EOF'
root:x:0:
EOF
cat > "$ROOT/etc/shells" <<'EOF'
/bin/sh
/bin/ash
/bin/bash
EOF
cat > "$ROOT/etc/hostname" <<'EOF'
chiffon
EOF
cat > "$ROOT/etc/hosts" <<'EOF'
127.0.0.1   localhost localhost.localdomain chiffon
::1         localhost ip6-localhost
EOF
cat > "$ROOT/etc/resolv.conf" <<'EOF'
# QEMU user-mode network DNS first, then a public resolver.
nameserver 10.0.2.3
nameserver 1.1.1.1
options single-request
EOF
cat > "$ROOT/etc/fstab" <<'EOF'
# <device>  <mountpoint>  <type>  <options>  <dump>  <pass>
EOF

cat > "$ROOT/etc/rc.conf" <<'EOF'
rc_parallel="NO"
rc_interactive="NO"
rc_logger="NO"
rc_sys=""
rc_tmpdir="/run/openrc"
unicode="NO"
EOF

mkdir -p "$ROOT/etc/conf.d"
cat > "$ROOT/etc/conf.d/networking" <<'EOF'
# Defaults match QEMU user-mode networking. Change for real networks.
IFACE=eth0
ADDRESS=10.0.2.15
NETMASK=255.255.255.0
GATEWAY=10.0.2.2
EOF

# ---- os-release ----------------------------------------------------------
# No ID_LIKE=alpine, so fastfetch does not select its Alpine logo.
mkdir -p "$ROOT/etc/chiffon"
cat > "$ROOT/etc/chiffon/os-release.tmpl" <<'EOF'
NAME="Chiffon"
ID=chiffon
PRETTY_NAME="Chiffon @KVER@ (@CODENAME@)"
VERSION="@KVER@ (@CODENAME@)"
VERSION_ID="@KVER@"
BUILD_ID="@CODENAME@"
VARIANT="milkOS 2"
VARIANT_ID=milkos2
ANSI_COLOR="1;35"
LOGO=chiffon
HOME_URL="https://github.com/zeankundev/Chiffon"
EOF

printf '%s\n' "${CHIFFON_CODENAME:-unknown}" > "$ROOT/proc/codename"
printf '%s\n' "${CHIFFON_VER:-unknown}" > "$ROOT/proc/version"
sed -e "s/@KVER@/${CHIFFON_VER:-unknown}/g" -e "s/@CODENAME@/${CHIFFON_CODENAME:-unknown}/g" \
    "$ROOT/etc/chiffon/os-release.tmpl" > "$ROOT/etc/os-release"
chmod 644 "$ROOT/etc/os-release"

# ---- fastfetch logo: ? by default, or a user-supplied ASCII file ---------
mkdir -p "$ROOT/usr/share/chiffon"
if [ -n "${CHIFFON_LOGO:-}" ]; then
    [ -f "$CHIFFON_LOGO" ] || { echo "build.sh: CHIFFON_LOGO not found: $CHIFFON_LOGO" >&2; exit 1; }
    cp "$CHIFFON_LOGO" "$ROOT/usr/share/chiffon/logo.txt"
else
    cat > "$ROOT/usr/share/chiffon/logo.txt" <<'EOF'
    ???????
   ?       ?
  ?   ???   ?
  ?  ?   ?  ?
  ?     ?   ?
  ?    ?    ?
  ?    ?    ?
   ?       ?
    ???????
EOF
fi

mkdir -p "$ROOT/etc/xdg/fastfetch" "$ROOT/root/.config/fastfetch"
cat > "$ROOT/etc/xdg/fastfetch/config.jsonc" <<'EOF'
{
  "logo": {
    "source": "/usr/share/chiffon/logo.txt",
    "type": "file",
    "color": { "1": "white", "2": "white" },
    "padding": { "right": 4 }
  },
  "display": { "separator": " -> " },
  "modules": [
    "title",
    "separator",
    "os",
    "host",
    "kernel",
    "uptime",
    "packages",
    "shell",
    "display",
    "de",
    "wm",
    "terminal",
    "cpu",
    "gpu",
    "memory",
    "disk",
    "locale",
    "break",
    "colors"
  ]
}
EOF
cp "$ROOT/etc/xdg/fastfetch/config.jsonc" "$ROOT/root/.config/fastfetch/config.jsonc"

# Build-time placeholder, replaced at first boot
printf '%s\n' "${CHIFFON_CODENAME:-unknown}" > "$ROOT/etc/chiffon/codename"
sed -e 's/@KVER@/unknown/g' -e "s/@CODENAME@/${CHIFFON_CODENAME:-unknown}/g" \
    "$ROOT/etc/chiffon/os-release.tmpl" > "$ROOT/etc/os-release"
chmod 644 "$ROOT/etc/os-release"

# ---- OpenRC service scripts ---------------------------------------------
install_svc() {
    mkdir -p "$ROOT/etc/init.d"
    cat > "$ROOT/etc/init.d/$1"
    chmod 755 "$ROOT/etc/init.d/$1"
}

install_svc mountkernfs <<'EOS'
#!/sbin/openrc-run
description="Verify kernel filesystems (Chiffon provides /proc and /dev natively)"
depend() { provide mountkernfs; }
start() {
    ebegin "Checking kernel filesystems"
    mkdir -p /proc /sys /dev /run
    [ -r /proc/self/stat ] || ewarn "/proc is not readable"
    eend 0
}
EOS

install_svc hostname <<'EOS'
#!/sbin/openrc-run
description="Set the system hostname from /etc/hostname"
depend() { need mountkernfs; provide hostname; }
start() {
    ebegin "Setting hostname"
    hostname "$(cat /etc/hostname)"
    eend $?
}
EOS

install_svc bootmisc <<'EOS'
#!/sbin/openrc-run
description="Create runtime and log directories"
depend() { need mountkernfs; provide bootmisc; }
start() {
    ebegin "Preparing /run, /var and /tmp"
    mkdir -p /run/openrc /run/lock /var/log /var/lib/rc /tmp
    chmod 1777 /tmp
    eend 0
}
EOS

install_svc localmount <<'EOS'
#!/sbin/openrc-run
description="Mount filesystems listed in /etc/fstab"
depend() { need mountkernfs; provide localmount; }
start() {
    ebegin "Mounting local filesystems"
    mount -a 2>/dev/null
    eend 0
}
EOS

install_svc networking <<'EOS'
#!/sbin/openrc-run
description="Bring up the network interface"
depend() { need localmount hostname bootmisc; provide net; }
start() {
    ebegin "Configuring $IFACE"
    ifconfig "$IFACE" "$ADDRESS" netmask "$NETMASK" up &&
        route add default gw "$GATEWAY" dev "$IFACE"
    eend $?
}
stop() {
    ebegin "Bringing down $IFACE"
    ifconfig "$IFACE" down
    eend $?
}
EOS

install_svc chiffon-release <<'EOS'
#!/sbin/openrc-run
description="Read kernel version and codename from Chiffon into /etc/os-release"
depend() { need mountkernfs; provide chiffon-release; }
start() {
    ebegin "Recording Chiffon release info"
    kver=$(uname -r 2>/dev/null || echo unknown)
    codename=$(cat /proc/chiffon/codename 2>/dev/null \
        || cat /etc/chiffon/codename 2>/dev/null \
        || echo unknown)
    printf '%s\n' "$codename" > /etc/chiffon/codename
    sed -e "s/@KVER@/$kver/g" -e "s/@CODENAME@/$codename/g" \
        /etc/chiffon/os-release.tmpl > /etc/os-release.new &&
        mv /etc/os-release.new /etc/os-release
    eend $?
}
EOS

# ---- runlevels -----------------------------------------------------------
enable() {
    mkdir -p "$ROOT/etc/runlevels/$1"
    ln -sf "/etc/init.d/$2" "$ROOT/etc/runlevels/$1/$2"
}
enable sysinit mountkernfs
enable sysinit hostname
enable sysinit bootmisc
enable sysinit chiffon-release
enable boot    localmount
enable boot    networking
mkdir -p "$ROOT/etc/runlevels/default"

# Optional X11 payload. Set CHIFFON_X11=1 after the external X11 stage is
# complete. This copies build output into the image without modifying it.
if [ "${CHIFFON_X11:-0}" = 1 ]; then
    [ "$ARCH" = x86_64 ] || { echo "build.sh: current X11 stage supports x86_64 only (got $ARCH)" >&2; exit 1; }
    [ -x "$X11_STAGE/usr/bin/Xorg" ] || { echo "build.sh: Xorg missing from $X11_STAGE/usr/bin; finish the userland X11 build first" >&2; exit 1; }
    for f in twm xterm xclock xdpyinfo xkbcomp; do
        [ -x "$X11_STAGE/usr/bin/$f" ] || { echo "build.sh: missing X11 client $X11_STAGE/usr/bin/$f" >&2; exit 1; }
    done
    for f in libfbdevhw.so libshadow.so drivers/fbdev_drv.so; do
        [ -f "$X11_STAGE/usr/lib/xorg/modules/$f" ] || { echo "build.sh: missing Xorg module $X11_STAGE/usr/lib/xorg/modules/$f" >&2; exit 1; }
    done
    BRIDGE=${XINPUT_BRIDGE:-$REPO/build/milkos2/x86_64-qemu/userland/xinput-bridge}
    if [ -z "${XINPUT_BRIDGE:-}" ]; then
        echo "build.sh: building xinput-bridge with the staged X11 libraries" >&2
        make -C "$REPO" ENV=milkos2 ARCH=x86_64 X11_SYSROOT="$X11_STAGE" xinput-bridge
    fi
    [ -x "$BRIDGE" ] || { echo "build.sh: xinput-bridge was not produced at $BRIDGE" >&2; exit 1; }
    python3 "$REPO/tools/x11/stage.py" "$ROOT" "$X11_STAGE" "$BRIDGE"
    mkdir -p "$ROOT/etc/xdg"
    cat > "$ROOT/etc/xdg/mimeapps.list" <<'EOF'
[Default Applications]
image/png=feh.desktop
image/jpeg=feh.desktop
image/gif=feh.desktop
image/bmp=feh.desktop
image/webp=feh.desktop
EOF
    # Supply an association even if the distribution's feh package omits one.
    mkdir -p "$ROOT/usr/share/applications"
    cat > "$ROOT/usr/share/applications/feh.desktop" <<'EOF'
[Desktop Entry]
Type=Application
Name=Image Viewer
Exec=feh -- %F
MimeType=image/png;image/jpeg;image/gif;image/bmp;image/webp;
NoDisplay=false
EOF
    cat > "$ROOT/usr/bin/startx" <<'EOS'
#!/bin/sh
set -eu
export PATH=/bin:/sbin:/usr/bin:/usr/sbin DISPLAY=${DISPLAY:-:0}
export LD_LIBRARY_PATH=/lib:/usr/lib XKB_CONFIG_ROOT=/usr/share/X11/xkb
umask 077
Xorg "$DISPLAY" vt1 -keeptty -novtswitch -nolisten tcp -extension MIT-SHM >/tmp/Xorg.log 2>&1 &
XPID=$!
BPID= WPID= CPID= TPID=
cleanup() {
    for pid in "$TPID" "$CPID" "$WPID" "$XPID" "$BPID"; do
        [ -n "$pid" ] && kill "$pid" 2>/dev/null || true
    done
    [ -n "$BPID" ] && wait "$BPID" 2>/dev/null || true
    # The bridge restores tty direct-key mode when it handles TERM.
    for pid in "$TPID" "$CPID" "$WPID" "$XPID"; do
        [ -n "$pid" ] && wait "$pid" 2>/dev/null || true
    done
}
trap cleanup EXIT HUP INT TERM
tries=0
until xdpyinfo >/dev/null 2>&1; do
    kill -0 "$XPID" 2>/dev/null || { cat /tmp/Xorg.log; exit 1; }
    tries=$((tries + 1))
    [ "$tries" -lt 20 ] || { cat /tmp/Xorg.log; exit 1; }
    sleep 1
done
xinput-bridge >/tmp/xinput-bridge.log 2>&1 & BPID=$!
twm >/tmp/twm.log 2>&1 & WPID=$!
xclock -geometry 100x100+300+20 >/tmp/xclock.log 2>&1 & CPID=$!
xterm -title "MilkOS 2 on Chiffon" -geometry 80x24+40+140 & TPID=$!
wait "$TPID"
EOS
    chmod 755 "$ROOT/usr/bin/startx"
fi

rm -rf "$WORK"
echo "build.sh: rootfs ready ($ARCH). Packages: $CHIFFON_PACKAGES"
echo "build.sh: kernel version and codename are filled in at first boot (chiffon-release)."
