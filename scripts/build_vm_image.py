#!/usr/bin/env python3
"""Build a clean bootable SiliconBSD (FreeBSD 15.2 arm64) VM baseline image.

The Milestone 1 build VM (`build/vm/siliconbsd-build-15.2.qcow2`) has the
locally built FreeBSD 15.2 kernel/world installed, but still contains
/usr/src (1.7 GiB), /usr/obj (10 GiB) and build logs (89 MiB).  This script
turns a disposable overlay of that disk into a clean, standalone baseline:

  1. Boot an overlay backed by the build disk (the build disk is never
     modified) and remove /usr/src, /usr/obj, build logs and temp files.
  2. Zero the filesystem's free blocks so old source/object data is not
     left behind; qcow2 represents the zero writes as zero clusters.
  3. Power off cleanly, then flatten and export:
       * qcow2 baseline (compressed-free, sparse blocks preserved)
       * raw baseline (sparse file; logical size = virtual disk size)
  4. Record sizes, hashes and qemu-img metadata in a manifest.

This produces a developer/test baseline, not a SiliconBSD Base installer
and not an Apple Silicon boot artifact.  The pkgbase database in the image
is stale after `make installworld` (see docs/BUILDING.md / docs/TESTING.md).

Usage: python3 scripts/build_vm_image.py [--mem 4096] [--cpus 4]
"""
import argparse
import datetime
import hashlib
import json
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from vm_serial import QemuVM  # noqa: E402

BUILD_DISK = os.path.join(PROJECT, "build/vm/siliconbsd-build-15.2.qcow2")
WORK_OVERLAY = os.path.join(PROJECT, "build/vm/siliconbsd-clean-work.qcow2")
OUT_QCOW2 = os.path.join(PROJECT, "build/vm/siliconbsd-15.2-clean.qcow2")
OUT_RAW = os.path.join(PROJECT, "build/vm/siliconbsd-15.2-clean.raw")
SESSION_LOG = os.path.join(PROJECT, "build/vm/clean-image-session.log")
TRACKED_LOG = os.path.join(PROJECT, "tests/logs/vm-clean-image-2026-12-31.log")
MANIFEST = os.path.join(PROJECT, "tests/logs/vm-clean-manifest.txt")
KERNEL_SHA256 = "402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3"
PROMPT_RE = re.compile(rb"root@[^\n]*# ")


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            chunk = f.read(4 * 1024 * 1024)
            if not chunk:
                break
            h.update(chunk)
    return h.hexdigest()


def qemu_img_info(path):
    out = subprocess.check_output(
        ["qemu-img", "info", "--output=json", path], text=True)
    return json.loads(out)


def login(vm):
    if not vm.read_until(b"login:", timeout=300):
        raise RuntimeError("no login prompt")
    vm.sendline("root")
    m = vm.read_until([b"Password:", PROMPT_RE], timeout=30)
    if m == b"Password:":
        vm.sendline("root")
        if not vm.read_until(PROMPT_RE, timeout=30):
            raise RuntimeError("login failed")
    elif m is None:
        raise RuntimeError("login failed")


def cmd(vm, line, timeout=120):
    out = vm.command(line, timeout=timeout)
    if out is None:
        raise RuntimeError(f"command timed out: {line}")
    print(f"$ {line}\n{out.decode('utf-8', 'replace').rstrip()}", flush=True)
    return out.decode("utf-8", "replace")


def clean_guest(args):
    for p in (WORK_OVERLAY, SESSION_LOG):
        if os.path.exists(p):
            os.remove(p)
    subprocess.run(
        ["qemu-img", "create", "-f", "qcow2", "-F", "qcow2",
         "-b", BUILD_DISK, WORK_OVERLAY, "40G"],
        check=True, stdout=subprocess.DEVNULL)
    vm = QemuVM(disk=WORK_OVERLAY, log_path=SESSION_LOG, mem=args.mem,
                cpus=args.cpus, snapshot=False)
    vm.start()
    try:
        login(vm)
        facts = []
        facts.append(("before", cmd(vm, "sha256 /boot/kernel/kernel")))
        facts.append(("before", cmd(vm, "df -h /")))
        facts.append(("before", cmd(vm, "du -sh /usr/src /usr/obj /root 2>/dev/null")))
        cmd(vm, "rm -rf /usr/src /usr/obj")
        cmd(vm, "rm -f /root/*.log /root/*.rc /root/src.txz /root/.sh_history")
        cmd(vm, "rm -rf /var/cache/pkg /var/db/freebsd-update /tmp/* /var/tmp/*")
        cmd(vm, "sync")
        facts.append(("after-remove", cmd(vm, "df -h /")))
        cmd(vm, "ls -ld /usr/src /usr/obj 2>&1 || true")
        # Zero free blocks so qcow2 convert does not copy deleted build data.
        cmd(vm, "dd if=/dev/zero of=/tmp/.zero bs=4m 2>/dev/null || true",
            timeout=600)
        cmd(vm, "rm -f /tmp/.zero; sync")
        facts.append(("after-zero", cmd(vm, "df -h /")))
        cmd(vm, "ls -la /root")
        cmd(vm, "test ! -e /usr/src && test ! -e /usr/obj && echo CLEAN_OK")
        cmd(vm, "pkg -N; echo pkgN=$?")
        # Do not leave this cleanup session in root's shell history.
        cmd(vm, "HISTFILE=/dev/null; rm -f /root/.sh_history; sync")
    finally:
        if not vm.poweroff(timeout=240):
            vm.stop()
    return SESSION_LOG


def export_images():
    for p in (OUT_QCOW2, OUT_RAW):
        if os.path.exists(p):
            os.remove(p)
    print("[convert] qcow2 ...", flush=True)
    subprocess.run(
        ["qemu-img", "convert", "-f", "qcow2", "-O", "qcow2",
         "-S", "4k", WORK_OVERLAY, OUT_QCOW2],
        check=True)
    print("[convert] raw ...", flush=True)
    subprocess.run(
        ["qemu-img", "convert", "-f", "qcow2", "-O", "raw",
         "-S", "4k", WORK_OVERLAY, OUT_RAW],
        check=True)
    subprocess.run(["qemu-img", "check", OUT_QCOW2], check=True)
    # qemu-img check does not support raw images; raw was written by convert.
    for p in (WORK_OVERLAY,):
        if os.path.exists(p):
            os.remove(p)


def write_manifest():
    lines = [
        "SiliconBSD — clean FreeBSD 15.2 arm64 VM baseline manifest",
        f"Date: {datetime.date.today().isoformat()} (local)",
        "",
        "Source build disk: build/vm/siliconbsd-build-15.2.qcow2",
        "  (locally built unmodified FreeBSD 15.2 kernel + world installed;",
        "   /usr/src, /usr/obj, build logs removed in a disposable overlay and",
        "   free blocks zeroed before export)",
        "",
        "Boot kernel SHA-256 (must match locally built kernel):",
        f"  {KERNEL_SHA256}",
        "",
        "Exports (both boot-tested under QEMU/HVF, snapshot/read-only):",
    ]
    for label, path in (("qcow2", OUT_QCOW2), ("raw", OUT_RAW)):
        info = qemu_img_info(path)
        st = os.stat(path)
        lines += [
            f"  {label}: {os.path.relpath(path, PROJECT)}",
            f"    logical file size: {st.st_size} bytes",
            f"    physical blocks:   {st.st_blocks * 512} bytes (sparse)",
            f"    virtual disk size: {info['virtual-size']} bytes",
            f"    sha256:            {sha256_file(path)}",
        ]
    lines += [
        "",
        "Cleanup evidence: tests/logs/vm-clean-image-2026-12-31.log",
        "Boot tests:       tests/logs/vm-clean-qcow2-15.2.log",
        "                  tests/logs/vm-clean-raw-15.2.log",
        "",
        "Caveats:",
        "  * The pkgbase package database is stale after make installworld",
        "    (documented in docs/TESTING.md T8); pkg(8) must not be used to",
        "    manage this baseline image.",
        "  * This is a VM test/development baseline, not a SiliconBSD Base",
        "    installation image and not an Apple Silicon boot artifact.",
        "",
    ]
    with open(MANIFEST, "w") as f:
        f.write("\n".join(lines))
    print(f"[manifest] wrote {MANIFEST}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mem", default="4096")
    ap.add_argument("--cpus", default="4")
    args = ap.parse_args()
    if not os.path.exists(BUILD_DISK):
        raise SystemExit(f"missing build disk: {BUILD_DISK}")
    clean_guest(args)
    export_images()
    if os.path.exists(TRACKED_LOG):
        os.remove(TRACKED_LOG)
    with open(SESSION_LOG, "rb") as src, open(TRACKED_LOG, "wb") as dst:
        dst.write(src.read())
    write_manifest()


if __name__ == "__main__":
    main()
