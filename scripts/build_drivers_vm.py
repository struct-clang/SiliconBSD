#!/usr/bin/env python3
"""Compile-test and kldload-test SiliconBSD out-of-tree kernel modules in a
disposable FreeBSD 15.2 arm64 VM on QEMU/HVF.

The build VM (siliconbsd-build-15.2.qcow2) already contains /usr/src and the
GENERIC kernel object tree.  We boot it with QEMU -snapshot so it is never
modified, upload Project/drivers/ recursively over the host HTTP server,
build every kernel module against the FreeBSD 15.2 sources, and
kldload/kldunload each one.

This validates compilation and module registration only.  QEMU virt has no
Apple SART or other Apple Silicon devices, so no driver probe/attach/hardware
access happens; nothing here proves the driver works on a Mac.

Outputs (all under build/ and git-ignored):
  build/drivers-out/<module>.ko
  tests/logs/drivers-vm-build-<date>.log (written by --log)
The Makefile target `make vm-drivers` passes that log path.

Usage:
  python3 scripts/build_drivers_vm.py [--log tests/logs/foo.log]
"""
import argparse
import hashlib
import os
import re
import shutil
import tarfile
import tempfile
import threading
import time
import http.server
import socketserver

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
import sys  # noqa: E402
sys.path.insert(0, HERE)

from vm_serial import QemuVM  # noqa: E402
from freebsd_vm_build import UploadServer  # noqa: E402

DRIVERS_DIR = os.path.join(PROJECT, "drivers")
BUILD_DISK = os.path.join(PROJECT, "build/vm/siliconbsd-build-15.2.qcow2")
OUT_DIR = os.path.join(PROJECT, "build/drivers-out")
HTTP_PORT = 8124
UPLOAD_PORT = 8125
KERNBUILDDIR = "/usr/obj/usr/src/arm64.aarch64/sys/GENERIC"
MODULES = (
    ("apple_pmgr", "soc/apple_pmgr/apple_pmgr.ko"),
    ("apple_sart", "soc/apple_sart/apple_sart.ko"),
    ("apple_mailbox", "soc/apple_mailbox/apple_mailbox.ko"),
    ("apple_rtkit", "soc/apple_rtkit/apple_rtkit.ko"),
    ("apple_ans", "storage/apple_ans/apple_ans.ko"),
    ("apple_dart", "soc/apple_dart/apple_dart.ko"),
    ("apple_smc", "soc/apple_smc/apple_smc.ko"),
    ("apple_smc_hwmon", "soc/apple_smc_hwmon/apple_smc_hwmon.ko"),
)
# Modules with no matching device node in QEMU virt (library modules and
# child-cell drivers that only attach below an Apple SMC device node).
NO_DEVICE_MODULES = {"apple_rtkit", "apple_smc_hwmon"}


class _ReuseTCPServer(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def start_http_server(directory, port):
    handler = lambda *a, **kw: http.server.SimpleHTTPRequestHandler(
        *a, directory=directory, **kw)
    httpd = _ReuseTCPServer(("127.0.0.1", port), handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    return httpd


def make_source_archive(dest_dir):
    files = []
    for root, dirs, names in os.walk(DRIVERS_DIR):
        dirs[:] = sorted(d for d in dirs if not d.startswith("."))
        for name in sorted(names):
            if name in ("Makefile", "README.md") or name.endswith((".c", ".h")):
                files.append(os.path.join(root, name))
    tgz = os.path.join(dest_dir, "drivers.tar.gz")
    with tarfile.open(tgz, "w:gz") as tf:
        for f in files:
            arc = os.path.join("drivers", os.path.relpath(f, DRIVERS_DIR))
            tf.add(f, arcname=arc)
    h = hashlib.sha256(open(tgz, "rb").read()).hexdigest()
    with open(tgz + ".sha256", "w") as f:
        f.write(f"{h}  drivers.tar.gz\n")
    print(f"[host] source archive {tgz} sha256={h}", flush=True)
    return tgz, h


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--log", default=None, help="also write transcript to this path")
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="2")
    args = ap.parse_args()

    if not os.path.exists(BUILD_DISK):
        raise SystemExit(f"missing build VM disk: {BUILD_DISK}")

    os.makedirs(OUT_DIR, exist_ok=True)
    stage_dir = tempfile.mkdtemp(prefix="siliconbsd-drivers-")
    tmp = tempfile.mkdtemp(prefix="siliconbsd-driver-vm-")
    transcript = []
    logf = None
    if args.log:
        logf = open(args.log, "w")
        def logline(line):
            transcript.append(line)
            logf.write(line + "\n")
            logf.flush()
    else:
        def logline(line):
            print(line, flush=True)

    def say(tag, text):
        for line in text.rstrip("\n").splitlines():
            logline(f"[{tag}] {line}")

    try:
        tgz, src_sha = make_source_archive(stage_dir)
        shutil.copyfile(tgz, os.path.join(tmp, "drivers.tar.gz"))
        httpd = start_http_server(tmp, HTTP_PORT)
        uploads = UploadServer(OUT_DIR, UPLOAD_PORT)
        uploads.start()
        vm_log = os.path.join(tmp, "vm-serial.log")
        vm = QemuVM(disk=BUILD_DISK, log_path=vm_log, mem=args.mem,
                    cpus=args.cpus, snapshot=True)
        vm.start()
        ok = False
        try:
            if not vm.read_until(b"login:", timeout=420):
                raise RuntimeError("no login prompt")
            vm.sendline("root")
            prompt = re.compile(rb"root@[^\n]*# ")
            m = vm.read_until([b"Password:", prompt], timeout=30)
            if m == b"Password:":
                vm.sendline("root")
                if not vm.read_until(prompt, timeout=30):
                    raise RuntimeError("login failed")
            elif m is None:
                raise RuntimeError("no root prompt")

            def sh(cmd, timeout=180, tag="vm", check=True):
                out = vm.command(cmd, timeout=timeout)
                if out is None:
                    raise RuntimeError(f"command timed out: {cmd}")
                text = out.decode("utf-8", "replace")
                say(tag, text)
                if check and "SILICONBSD_FAIL" in text:
                    raise RuntimeError(f"command failed: {cmd}")
                return text

            logline("# SiliconBSD drivers/ VM compile/load test")
            logline(f"# generated_utc: {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}")
            logline(f"# source_archive_sha256: {src_sha}")
            logline("# scope: compile + kldload/kldunload in QEMU virt only; "
                     "no Apple hardware I/O is exercised")

            sh("uname -a; freebsd-version", tag="vm")
            sh("test -f /usr/src/sys/conf/kmod.mk && test -d " + KERNBUILDDIR +
               " && echo SRC_OBJ_OK || echo SILICONBSD_FAIL")
            sh("rm -rf /root/drivers /root/drivers.tar.gz", tag="clean")
            sh(f"fetch -q -o /root/drivers.tar.gz "
               f"http://10.0.2.2:{HTTP_PORT}/drivers.tar.gz", timeout=120)
            got = sh("sha256 -q /root/drivers.tar.gz", tag="sha256")
            if src_sha not in got:
                raise RuntimeError(f"guest source sha256 mismatch: {got!r}")
            sh("tar -xzf /root/drivers.tar.gz -C /root && "
               "ls -l /root/drivers")

            build = sh(
                "cd /root/drivers && make SYSDIR=/usr/src/sys "
                f"KERNBUILDDIR={KERNBUILDDIR} clean all 2>&1; "
                "rc=$?; echo BUILD_RC=$rc",
                timeout=300, tag="build", check=False)
            if "BUILD_RC=0" not in build:
                raise RuntimeError("module build failed")

            # Load in dependency order (apple_rtkit depends on apple_mailbox),
            # keep all modules loaded, then unload in reverse order.
            loaded = []
            for mod, rel in MODULES:
                ko = f"/root/drivers/{rel}"
                sh(f"ls -l {ko} && sha256 {ko}", tag="artifact")
                load = sh(f"kldload -v {ko}; echo KLDLOAD_RC=$?",
                          tag="kldload", check=False)
                if "KLDLOAD_RC=0" not in load:
                    raise RuntimeError(f"{mod} kldload failed")
                st = sh("kldstat -v | grep -E 'apple_sart|apple_' || true",
                        tag="kldstat", check=False)
                if f"{mod}.ko" not in st or (
                        mod not in NO_DEVICE_MODULES and
                        f"simplebus/{mod}" not in st):
                    raise RuntimeError(f"{mod} not listed by kldstat after load")
                loaded.append((mod, rel, ko))

            for mod, rel, ko in reversed(loaded):
                unload = sh(f"kldunload -v {mod}; echo KLDUNLOAD_RC=$?",
                            tag="kldunload", check=False)
                if "KLDUNLOAD_RC=0" not in unload:
                    raise RuntimeError(f"{mod} kldunload failed")
                after = sh(
                    f"kldstat -v | grep -E '{mod}\.ko|simplebus/{mod}' && "
                    "echo SILICONBSD_FAIL || echo UNLOADED",
                    tag="unload-check", check=False)
                if "SILICONBSD_FAIL" in after or "UNLOADED" not in after:
                    raise RuntimeError(f"{mod} still loaded after unload")
                # Retrieve the .ko back to the host for the record.
                sh(f"(echo 'FILE {mod}.ko'; cat {ko}) | nc -N 10.0.2.2 {UPLOAD_PORT}",
                   timeout=120, tag="upload", check=False)
                local = os.path.join(OUT_DIR, f"{mod}.ko")
                if not os.path.exists(local):
                    raise RuntimeError(f"host did not receive {local}")
                h = hashlib.sha256(open(local, "rb").read()).hexdigest()
                logline(f"host {mod}.ko bytes={os.path.getsize(local)} sha256={h}")

                sh("dmesg | tail -5", tag="dmesg", check=False)
            ok = True
            logline("RESULT: PASS (compiled and kldload/kldunload in QEMU virt; "
                    "not hardware-tested)")
        finally:
            try:
                clean = vm.poweroff(timeout=180)
                if not clean:
                    vm.stop()
                logline(f"poweroff_clean: {clean}")
            except Exception as e:  # noqa: BLE001
                logline(f"poweroff_error: {e}")
                vm.stop()
            httpd.shutdown()
            uploads.stop()
        if not ok:
            raise SystemExit(1)
    finally:
        shutil.rmtree(tmp, ignore_errors=True)
        shutil.rmtree(stage_dir, ignore_errors=True)
        if logf:
            logf.close()


if __name__ == "__main__":
    main()
