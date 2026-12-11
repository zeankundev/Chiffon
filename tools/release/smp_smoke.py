"""Human-invoked four-vCPU startup check for prebuilt full-profile Demo images."""

import argparse
import hashlib
import os
import re
import select
import shlex
import subprocess
import time
from pathlib import Path

from boot_smoke import qemu_command


def smoke(command, arch, log, timeout):
    deadline = time.monotonic() + timeout
    transcript = bytearray()
    pending = b""
    prompt = rb"hello-init# "
    with subprocess.Popen(command, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                          stderr=subprocess.STDOUT, bufsize=0) as guest:
        def read_output(stage):
            remaining = deadline - time.monotonic()
            if remaining <= 0 or not select.select([guest.stdout], [], [], remaining)[0]:
                raise RuntimeError(f"timed out during {stage}")
            chunk = os.read(guest.stdout.fileno(), 4096)
            log.write(chunk)
            log.flush()
            transcript.extend(chunk)
            return chunk

        def expect(stage, pattern):
            nonlocal pending
            while True:
                match = re.search(pattern, pending)
                if match:
                    output = pending[:match.end()]
                    pending = pending[match.end():]
                    return output
                chunk = read_output(stage)
                if not chunk:
                    raise RuntimeError(f"QEMU exited during {stage}")
                pending = (pending + chunk)[-65536:]

        try:
            expect("init prompt", prompt)
            if arch == "aarch64":
                # Announcements can arrive before or after the initial prompt.
                while len(re.findall(rb"cpu \d+ online \(\d+ CPUs online\)", transcript)) < 3:
                    if not read_output("secondary startup"):
                        raise RuntimeError("QEMU exited during secondary startup")
                announcements = re.findall(rb"cpu (\d+) online \((\d+) CPUs online\)", transcript)
                if (sorted(int(cpu) for cpu, _ in announcements) != [1, 2, 3]
                        or [int(count) for _, count in announcements] != [2, 3, 4]):
                    raise RuntimeError(f"unexpected CPU announcements: {announcements!r}")
            guest.stdin.write(b"uname\n")
            output = expect("uname completion", prompt)
            if not re.search(rb"Chiffon demo [^\r\n]+ " + re.escape(arch.encode()) + rb"\r?\n", output):
                raise RuntimeError("unexpected uname output")
            guest.stdin.write(b"cat /proc/cpuinfo\n")
            output = expect("cpuinfo completion", prompt)
            ids = [int(value) for value in re.findall(rb"(?:^|\n)processor\s*:\s*(\d+)\r?\n", output)]
            expected = [0, 1, 2, 3] if arch == "aarch64" else [0]
            if ids != expected:
                raise RuntimeError(f"unexpected /proc/cpuinfo processor IDs: {ids!r}")
            guest.stdin.write(b"poweroff\n")
            while read_output("poweroff"):
                pass
            if guest.wait(timeout=max(0, deadline - time.monotonic())) != 0:
                raise RuntimeError(f"QEMU exited with status {guest.returncode}")
            if arch == "aarch64":
                announcements = re.findall(rb"cpu (\d+) online \((\d+) CPUs online\)", transcript)
                if len(announcements) != 3:
                    raise RuntimeError(f"unexpected additional CPU announcements: {announcements!r}")
        finally:
            if guest.poll() is None:
                guest.kill()
                guest.wait()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=("aarch64", "x86_64"))
    parser.add_argument("kernel", type=Path)
    parser.add_argument("disk", type=Path)
    parser.add_argument("evidence", type=Path)
    parser.add_argument("--timeout", type=int, default=60)
    args = parser.parse_args()
    if args.timeout < 1:
        parser.error("--timeout must be positive")
    args.evidence.mkdir(parents=True, exist_ok=False)
    result = f"PASS smp-smoke {args.arch}"
    exit_code = 0
    with (args.evidence / "qemu.log").open("wb") as log:
        try:
            with (args.evidence / "images.sha256").open("w", encoding="utf-8") as hashes:
                for path in (args.kernel, args.disk):
                    with path.open("rb") as image:
                        digest = hashlib.file_digest(image, "sha256").hexdigest()
                    hashes.write(f"{digest}  {path}\n")
            command = qemu_command(args.arch, args.kernel, args.disk)
            command[command.index("-smp") + 1] = "4"
            if args.arch == "x86_64":
                command += ["-append", "smp=on"]
            (args.evidence / "command.txt").write_text(shlex.join(command) + "\n", encoding="utf-8")
            smoke(command, args.arch, log, args.timeout)
        except (OSError, RuntimeError, subprocess.TimeoutExpired) as exc:
            result = f"FAIL smp-smoke {args.arch}: {exc}"
            exit_code = 1
    (args.evidence / "result.txt").write_text(result + "\n", encoding="utf-8")
    print(result)
    return exit_code


if __name__ == "__main__":
    raise SystemExit(main())
