#!/usr/bin/env python3
"""Boot-test the clean SiliconBSD (FreeBSD 15.2 arm64) VM baseline images.

Boots a disposable snapshot/overlay of the clean qcow2 or raw image under
QEMU/HVF, logs in as root over the serial console, verifies the locally
built kernel hash, checks that /usr/src and /usr/obj are gone, records disk
facts, and powers off cleanly.  The source image is never modified.

Usage: python3 scripts/vm_clean_test.py --kind qcow2|raw [--mem 4096]
                                       [--cpus 4]
"""
import argparse
import os
import re
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from vm_serial import QemuVM  # noqa: E402

KERNEL_SHA256 = "402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3"
IMAGES = {
    "qcow2": (
        os.path.join(PROJECT, "build/vm/siliconbsd-15.2-clean.qcow2"),
        "qcow2",
        os.path.join(PROJECT, "tests/logs/vm-clean-qcow2-15.2.log"),
    ),
    "raw": (
        os.path.join(PROJECT, "build/vm/siliconbsd-15.2-clean.raw"),
        "raw",
        os.path.join(PROJECT, "tests/logs/vm-clean-raw-15.2.log"),
    ),
}
PROMPT_RE = re.compile(rb"root@[^\n]*# ")
COMMANDS = [
    "uname -a",
    "uname -v",
    "sha256 /boot/kernel/kernel",
    "df -h /",
    "ls -ld /usr/src /usr/obj 2>&1 || true",
    "test ! -e /usr/src && test ! -e /usr/obj && echo CLEAN_OK",
    "ls -la /root",
    "cat /etc/rc.conf",
    "sysctl -n hw.model; sysctl -n hw.ncpu; uname -m",
]


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--kind", choices=sorted(IMAGES), required=True)
    ap.add_argument("--mem", default="4096")
    ap.add_argument("--cpus", default="4")
    args = ap.parse_args()
    image, fmt, log = IMAGES[args.kind]
    if not os.path.exists(image):
        raise SystemExit(f"missing image: {image}")

    vm = QemuVM(disk=image, disk_format=fmt, log_path=log, mem=args.mem,
                cpus=args.cpus, snapshot=True)
    rc = 0
    vm.start()
    try:
        if not vm.read_until(b"login:", timeout=300):
            print("FAIL: no login prompt", flush=True)
            rc = 1
        else:
            vm.sendline("root")
            m = vm.read_until([b"Password:", PROMPT_RE], timeout=30)
            if m == b"Password:":
                vm.sendline("root")
                if not vm.read_until(PROMPT_RE, timeout=30):
                    print("FAIL: login failed", flush=True)
                    rc = 1
            elif m is None:
                print("FAIL: login failed", flush=True)
                rc = 1
            if rc == 0:
                for c in COMMANDS:
                    out = vm.command(c, timeout=120)
                    if out is None:
                        print(f"FAIL: timeout: {c}", flush=True)
                        rc = 1
                        break
                    print(f"$ {c}", flush=True)
                    print(out.decode("utf-8", "replace").rstrip(), flush=True)
                if rc == 0:
                    out = vm.command("sync; poweroff", timeout=60)
                    if out is None and vm.alive():
                        print("[warn] poweroff command timed out", flush=True)
    finally:
        if rc == 0:
            if not vm.wait_poweroff(timeout=120):
                print("[warn] guest did not power off; stopping QEMU",
                      flush=True)
                vm.stop()
        else:
            vm.stop()

    if rc != 0:
        sys.exit(rc)

    data = open(log, "rb").read()
    required = [
        b"FreeBSD 15.2-RELEASE",
        KERNEL_SHA256.encode(),
        b"CLEAN_OK",
    ]
    missing = [x for x in required if x not in data]
    # /usr/src and /usr/obj must be absent: ls -ld should report ENOENT.
    if b"ls: /usr/src: No such file or directory" not in data:
        missing.append(b"expected /usr/src ENOENT output")
    if b"ls: /usr/obj: No such file or directory" not in data:
        missing.append(b"expected /usr/obj ENOENT output")
    if missing:
        for x in missing:
            print(f"FAIL: missing marker: {x!r}", flush=True)
        sys.exit(1)
    print(f"PASS: clean {args.kind} VM image boots, kernel hash matches, "
          f"source/obj removed; log: {log}", flush=True)


if __name__ == "__main__":
    main()
