"""Install the X11 desktop payload into a milkos2 rootfs from the target stage."""
import argparse
import re
import shutil
import subprocess
from pathlib import Path

TWM_FONT = "-misc-fixed-medium-r-semicondensed--13-120-75-75-c-60-iso8859-1"


def stage(root, packages, bridge):
    root, packages, bridge = root.resolve(), packages.resolve(), bridge.resolve()
    if root == packages or packages in root.parents or root in packages.parents:
        raise SystemExit("the rootfs destination must not be inside the X11 package stage")
    xorg = packages / "usr/bin/Xorg"
    if not xorg.is_file():
        raise SystemExit(f"Xorg is missing from {packages}; finish x11-build.sh first")
    for name in ("twm", "xclock", "xterm", "xdpyinfo", "xkbcomp"):
        if not (packages / "usr/bin" / name).is_file():
            raise SystemExit(f"{name} is missing from {packages}/usr/bin; finish x11-build.sh first")
    for name in ("libfbdevhw.so", "libshadow.so", "drivers/fbdev_drv.so"):
        if not (packages / "usr/lib/xorg/modules" / name).is_file():
            raise SystemExit(f"Xorg module {name} is missing from {packages}; finish x11-build.sh first")
    if not bridge.is_file():
        raise SystemExit(f"xinput bridge is missing: {bridge}; build the xinput-bridge target first")
    root.mkdir(parents=True, exist_ok=True)

    def copy(source, path):
        target = root / path
        target.parent.mkdir(parents=True, exist_ok=True)
        shutil.copy2(source, target)

    seen = set()
    def binary(source, path):
        if path in seen:
            return
        seen.add(path)
        copy(source, path)
        info = subprocess.check_output(["readelf", "-d", source], text=True)
        for name in re.findall(r"\(NEEDED\).*?\[(.*?)\]", info):
            if name.startswith(("libc.musl-", "libc.so")):
                continue  # provided by milkos2
            for directory in ("usr/lib", "lib"):
                lib = Path(directory) / name
                if (packages / lib).is_file():
                    binary(packages / lib, lib)
                    break
            else:
                raise RuntimeError(f"missing {name} needed by {source}")

    for name in ("twm", "xclock", "xterm", "xdpyinfo", "xkbcomp"):
        path = Path("usr/bin") / name
        binary(packages / path, path)
    binary(xorg, Path("usr/bin/Xorg"))
    binary(bridge, Path("usr/bin/xinput-bridge"))
    modules = Path("usr/lib/xorg/modules")
    for name in ("libfbdevhw.so", "libshadow.so", "drivers/fbdev_drv.so"):
        binary(packages / modules / name, modules / name)
    for name in ("xkb", "twm", "app-defaults", "locale"):
        path = Path("usr/share/X11") / name
        source = packages / path
        if source.exists():
            shutil.copytree(source, root / path, dirs_exist_ok=True, symlinks=True)
    # twm grabs the server for outline moves even with NoGrabServer set.
    # Keep moves live so the XTEST input bridge can deliver the release.
    twmrc = root / "usr/share/X11/twm/system.twmrc"
    if not twmrc.is_file():
        raise SystemExit(f"twm system configuration is missing from {packages}")
    config = twmrc.read_text()
    # Xlib's UTF-8 font set uses ISO8859-1 for ASCII. Name that version
    # of xterm's 6x13 typeface explicitly so twm can load those glyphs.
    config = re.sub(r'^(TitleFont|ResizeFont|MenuFont|IconFont|IconManagerFont)\s+"[^"]*"',
                    rf'\1 "{TWM_FONT}"', config, flags=re.MULTILINE)
    menu = ('"Image Viewer" f.exec "exec xterm -title ImageViewer -e /usr/bin/image-viewer &"\n'
            '"Files" f.exec "exec pcmanfm &"\n'
            '"Calculator" f.exec "exec xcalc &"\n')
    config, count = re.subn(r'(menu\s+"defops"\s*\{)',
                            lambda match: match.group(1) + "\n" + menu,
                            config, count=1)
    if not count:
        raise SystemExit("twm default menu is missing from the X11 stage")
    twmrc.write_text("NoGrabServer\nOpaqueMove\n" + config)
    fonts = Path("usr/share/fonts/X11/misc")
    twm_font = fonts / "6x13-ISO8859-1.pcf.gz"
    if not (packages / twm_font).is_file():
        raise SystemExit(f"twm bitmap font is missing from {packages / twm_font}")
    copy(packages / twm_font, twm_font)
    for name in ("6x13.pcf.gz", "9x15.pcf.gz", "cursor.pcf.gz", "fonts.alias"):
        source = packages / fonts / name
        if source.is_file():
            copy(source, fonts / name)
    if not (root / fonts / "fonts.alias").exists():
        (root / fonts / "fonts.alias").write_text(
            "fixed -misc-fixed-medium-r-semicondensed--13-120-75-75-c-60-iso10646-1\n")
    subprocess.run(["mkfontdir", str(root / fonts)], check=True)
    # fbdevhw reads the class entry itself to identify a platform framebuffer.
    graphics = root / "sys/class/graphics"
    graphics.mkdir(parents=True, exist_ok=True)
    device = root / "sys/devices/platform/framebuffer/graphics/fb0"
    device.mkdir(parents=True, exist_ok=True)
    entry = graphics / "fb0"
    if not entry.is_symlink():
        entry.symlink_to("../../devices/platform/framebuffer/graphics/fb0")
    here = Path(__file__).resolve().parent
    copy(here / "fbdev.conf", "etc/X11/xorg.conf")
    copy(here / "image-viewer.sh", "usr/bin/image-viewer")
    (root / "usr/bin/image-viewer").chmod(0o755)
    for path in ("tmp/.X11-unix", "var/lib/xkb", "var/log", "root"):
        (root / path).mkdir(parents=True, exist_ok=True)
    (root / "tmp/.X11-unix").chmod(0o1777)
    # Older milkOS stages built Xorg with pkg-config's sysroot in its XKB
    # paths. Expose just the compiler and keymap tree at that guest prefix.
    # New builds use -Dxkb_{bin_dir,dir,output_dir} pointing into /usr and /var.
    if str(packages / "usr/bin").encode() + b"\0" in xorg.read_bytes():
        prefix = root / packages.relative_to("/") / "usr"
        for path in ("bin/xkbcomp", "share/X11/xkb"):
            link = prefix / path
            link.parent.mkdir(parents=True, exist_ok=True)
            if not link.is_symlink():
                link.symlink_to("/usr/" + path)
    (root / "usr/share/X11/xkb/compiled").mkdir(exist_ok=True)
    # Xorg resolves these through its configured module/font paths.
    (root / "usr/libexec").mkdir(parents=True, exist_ok=True)
    link = root / "usr/libexec/Xorg"
    if link.exists() or link.is_symlink():
        link.unlink()
    link.symlink_to("/usr/bin/Xorg")

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("root", "packages", "bridge"):
        parser.add_argument(arg, type=Path)
    stage(**vars(parser.parse_args()))
