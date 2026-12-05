"""Boot a staged milkos2 desktop image with its init shell on ttyS0, or ttyAMA/serial on Arm."""
import argparse
from pathlib import Path
import subprocess
import tempfile
import time

import pexpect


def smoke(arch, kernel, disk, log, usb):
    with tempfile.TemporaryDirectory() as tmp:
        overlay = Path(tmp) / "guest.qcow2"
        subprocess.run(["qemu-img", "create", "-q", "-f", "qcow2", "-F", "raw",
                        "-b", str(disk.resolve()), str(overlay)], check=True)
        args = ["-kernel", str(kernel), "-m", "768", "-display", "none", "-serial", "mon:stdio",
                "-nic", "none", "-no-reboot"]
        if arch == "aarch64":
            args += ["-M", "virt,gic-version=2", "-cpu", "cortex-a72", "-device", "ramfb",
                     "-device", "virtio-keyboard-device", "-device", "virtio-mouse-device",
                     "-drive", f"file={overlay},format=qcow2,if=none,id=disk",
                     "-device", "virtio-blk-device,drive=disk"]
        else:
            args += ["-cpu", "qemu64,+rdrand", "-vga", "std",
                     "-drive", f"file={overlay},format=qcow2,if=ide"]
            if usb:
                args += ["-device", "qemu-xhci,id=xhci", "-device", "usb-mouse,bus=xhci.0"]

        q = pexpect.spawn(f"qemu-system-{arch}", args, encoding="utf8", codec_errors="replace",
                          timeout=45, echo=False)
        q.logfile_read = log
        def shell(cmd):
            q.sendline(cmd + "; printf '\\nRESULT=%d\\n' $?")
            q.expect(r"\nRESULT=(\d+)\r*\n")
            if q.match[1] != "0":
                raise RuntimeError(f"{cmd} failed (see {log.name})")

        def monitor(commands):
            q.send("\x01c")
            q.expect_exact("(qemu) ")
            for cmd in commands:
                q.sendline(cmd)
                q.expect_exact("(qemu) ")
                time.sleep(0.15)
            q.send("\x01c")

        try:
            q.expect(r"[#$] ")
            shell("export LD_LIBRARY_PATH=/lib:/usr/lib DISPLAY=:0")
            shell("Xorg :0 vt1 -keeptty -novtswitch -nolisten tcp -extension MIT-SHM "
                  ">/tmp/xorg.log 2>&1 & xp=$!")
            shell("for i in 1 2 3 4 5 6 7 8; do xdpyinfo >/dev/null 2>&1 && break; "
                  "kill -0 $xp || break; sleep 1; done; "
                  "xdpyinfo >/dev/null 2>&1 || { cat /tmp/xorg.log; false; }")
            shell("xinput-bridge >/tmp/bridge.log 2>&1 & bp=$!")
            shell("printf 'RandomPlacement\\nButton1 = : title : f.move\\n' >/tmp/twmrc; "
                  "twm -f /tmp/twmrc >/tmp/twm.log 2>&1 & wp=$!")
            shell("xclock -geometry 100x100+300+20 >/tmp/clock.log 2>&1 & cp=$!")
            shell("xterm -title ChiffonPTY -geometry 40x10+300+150 -e /bin/sh "
                  "-c 'read word; echo \"$word\" >/tmp/pty-echo; sleep 5' >/tmp/term.log 2>&1 & tp=$!")
            shell("xev -name ChiffonEvents -geometry 180x160+10+10 >/tmp/events 2>&1 & ep=$!")
            shell("ew=$(xdotool search --sync --name '^ChiffonEvents$' | head -1); "
                  "xdotool windowfocus $ew mousemove --window $ew 35 35")
            monitor(["mouse_move 5 5", "mouse_button 1", "mouse_button 0", "sendkey a"])
            shell("grep -q ButtonPress /tmp/events && grep -q ButtonRelease /tmp/events && "
                  "grep -q KeyPress /tmp/events && grep -q 'keysym 0x61, a' /tmp/events")
            # twm grabs the server during an outline move. The bridge must still
            # deliver motion and release or the entire display deadlocks.
            shell("cw=$(xdotool search --sync --name '^xclock$' | head -1); "
                  "eval \"$(xdotool getwindowgeometry --shell $cw)\"; oldx=$X; "
                  "xdotool mousemove $((X + 40)) $((Y - 8))")
            monitor(["mouse_button 1", "mouse_move 60 25", "mouse_button 0"])
            shell("eval \"$(xdotool getwindowgeometry --shell $cw)\"; "
                  "test \"$X\" -gt \"$oldx\" && xdpyinfo >/dev/null")
            shell("tw=$(xdotool search --sync --name '^ChiffonPTY$' | head -1); xdotool windowfocus $tw")
            monitor(["sendkey h", "sendkey i", "sendkey ret"])
            shell("test \"$(cat /tmp/pty-echo)\" = hi && kill -0 $bp && kill -0 $wp && kill -0 $cp")
            shell("echo chiffon | dmenu >/tmp/menu-choice & mp=$!")
            time.sleep(0.5)
            monitor(["sendkey ret"])
            shell("wait $mp && grep -qx chiffon /tmp/menu-choice")
        finally:
            q.close(force=True)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=["x86_64", "aarch64"])
    for arg in ("kernel", "disk", "log"):
        parser.add_argument(arg, type=Path)
    parser.add_argument("--usb", action="store_true", help="use the x86 USB mouse")
    args = parser.parse_args()
    try:
        with args.log.open("w", buffering=1) as log:
            smoke(args.arch, args.kernel, args.disk, log, args.usb)
    except (OSError, RuntimeError, subprocess.CalledProcessError, pexpect.ExceptionPexpect) as err:
        print("FAIL desktop", args.arch, str(err))
        raise SystemExit(1)
    print("PASS desktop", args.arch)
