"""Add the desktop to a staging copy of a milkos2 rootfs using Alpine target packages."""
import argparse
import re
import shutil
import subprocess
from pathlib import Path

def stage(root, packages, bridge):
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

    for name in ("twm", "xclock", "xterm", "dmenu", "xdotool", "xev", "xdpyinfo", "xkbcomp"):
        path = Path("usr/bin") / name
        binary(packages / path, path)
    binary(packages / "usr/libexec/Xorg", Path("usr/bin/Xorg"))
    binary(bridge, Path("usr/bin/xinput-bridge"))
    modules = Path("usr/lib/xorg/modules")
    for name in ("libfbdevhw.so", "libshadow.so", "drivers/fbdev_drv.so"):
        binary(packages / modules / name, modules / name)
    for name in ("xkb", "twm", "app-defaults"):
        path = Path("usr/share/X11") / name
        shutil.copytree(packages / path, root / path, dirs_exist_ok=True, symlinks=True)
    fonts = Path("usr/share/fonts/misc")
    for name in ("6x13.pcf.gz", "9x15.pcf.gz", "cursor.pcf.gz", "fonts.alias"):
        copy(packages / fonts / name, fonts / name)
    subprocess.run(["mkfontdir", root / fonts], check=True)
    # Xorg queries the framebuffer subsystem before its legacy fbdev probe.
    # The guest exposes a fixed framebuffer through its platform device interface.
    (root / "sys/bus/platform").mkdir(parents=True, exist_ok=True)
    device = root / "sys/class/graphics/fb0/device"
    device.mkdir(parents=True, exist_ok=True)
    if not (device / "subsystem").is_symlink():
        (device / "subsystem").symlink_to("/sys/bus/platform")
    here = Path(__file__).resolve().parent
    copy(here / "fbdev.conf", "etc/X11/xorg.conf")
    for path in ("tmp/.X11-unix", "var/lib/xkb", "var/log", "root"):
        (root / path).mkdir(parents=True, exist_ok=True)
    (root / "tmp/.X11-unix").chmod(0o1777)

if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    for arg in ("root", "packages", "bridge"):
        parser.add_argument(arg, type=Path)
    stage(**vars(parser.parse_args()))
