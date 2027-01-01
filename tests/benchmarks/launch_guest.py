"""Boot an offline, diskless Linux guest and collect launchbench CSV on its serial console."""

import argparse
import csv
import os
from pathlib import Path
import selectors
import subprocess
import sys
import tempfile
import time


def initramfs(binaries, rounds):
    archive = bytearray()

    def add(name, mode=0, data=b"", device=(0, 0)):
        # newc permits console and null device entries without host root privileges.
        path = (name + "\0").encode()
        fields = [len(archive) + 1, mode, 0, 0, 1, 0, len(data), 0, 0, *device, len(path), 0]
        archive.extend(b"070701" + "".join(f"{x:08x}" for x in fields).encode() + path)
        archive.extend(b"\0" * (-len(archive) % 4))
        archive.extend(data)
        archive.extend(b"\0" * (-len(archive) % 4))

    for name in ("dev", "tmp", "bin"):
        add(name, 0o40755)
    add("dev/console", 0o20600, device=(5, 1))
    add("dev/null", 0o20666, device=(1, 3))
    for tool in "sh wc mkdir echo printf head cat basename true false launchbench".split():
        add("bin/" + tool, 0o100755, (binaries / tool).read_bytes())
    script = f"""#!/bin/sh
export PATH=/bin LC_ALL=C
mkdir -p /tmp/sub/path && mkdir -p /tmp/sub/path || exit 1
printf 'ab\\ncd' > /tmp/file || exit 1
echo COUNTS
wc -l < /tmp/file
wc -c < /tmp/file
/bin/wc -c < /tmp/file
echo BEGIN_TIMINGS
/bin/launchbench /bin {rounds}
echo END_TIMINGS:$?
read line
"""
    add("init", 0o100755, script.encode())
    add("TRAILER!!!")
    return archive


def boot(args, ram):
    arm = args.arch == "aarch64"
    console = "ttyAMA0" if arm else "ttyS0"
    cmd = [
        "qemu-system-" + args.arch, "-machine", "virt,highmem=off" if arm else "q35",
        "-accel", args.accel, "-cpu", "host" if args.accel == "hvf" else "max",
        "-smp", "1", "-m", "512M", "-display", "none", "-nodefaults", "-monitor", "none",
        "-serial", "stdio", "-nic", "none", "-no-reboot", "-kernel", str(args.kernel),
        "-initrd", str(ram), "-append", f"console={console} rdinit=/init loglevel=4 panic=1",
    ]
    log = bytearray()
    deadline = time.monotonic() + 180
    with subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE, stderr=subprocess.STDOUT) as guest:
        try:
            with selectors.DefaultSelector() as selector:
                selector.register(guest.stdout, selectors.EVENT_READ)
                while time.monotonic() < deadline:
                    if not selector.select(1):
                        continue
                    chunk = os.read(guest.stdout.fileno(), 65536)
                    if not chunk:
                        break
                    log.extend(chunk)
                    if b"END_TIMINGS:" in log[-256:] and log.endswith(b"\n"):
                        break
                else:
                    raise SystemExit("launch guest timed out after 180 seconds")
        finally:
            if guest.poll() is None:
                guest.terminate()
                guest.wait(timeout=10)
    return log.decode(errors="replace").replace("\r", "")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("arch", choices=("aarch64", "x86_64"))
    parser.add_argument("kernel", type=Path)
    parser.add_argument("binaries", type=Path)
    parser.add_argument("--accel", choices=("tcg", "hvf"), default="tcg")
    parser.add_argument("--rounds", type=int, default=21)
    args = parser.parse_args()
    if not 1 <= args.rounds <= 1000:
        parser.error("--rounds must be 1 to 1000")
    with tempfile.TemporaryDirectory(prefix="newos-launch-") as work:
        ram = Path(work) / "ram.cpio"
        ram.write_bytes(initramfs(args.binaries, args.rounds))
        log = boot(args, ram)
    _, _, result = log.partition("COUNTS\n1\n5\n5\nBEGIN_TIMINGS\n")
    table, success, _ = result.partition("END_TIMINGS:0\n")
    if not success:
        raise SystemExit("guest checks failed:\n" + log[-1500:])
    rows = list(csv.DictReader(table.splitlines()))
    cases = ("fork-exit true false echo printf basename cat head wc mkdir sh "
             "resident-wc external-wc resident-mkdir external-mkdir "
             "resident-echo external-echo resident-true external-true")
    expected = {(str(i), case) for i in range(args.rounds + 1) for case in cases.split()}
    if len(rows) != len(expected) or {(r["round"], r["case"]) for r in rows} != expected or any(
        r["method"] != "fork" or int(r["total_ns"]) != int(r["parent_ns"]) + int(r["wait_ns"])
        for r in rows
    ):
        raise SystemExit("invalid guest timings")
    sys.stdout.write(table)


if __name__ == "__main__":
    main()
