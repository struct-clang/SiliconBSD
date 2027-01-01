#!/usr/bin/env python3
"""Build and run the Apple ANS2 descriptor/NVMe helper unit test in a
disposable FreeBSD 15.2 arm64 build VM on QEMU/HVF.

The test compiles the pure helpers from drivers/storage/apple_ans (boot
decisions, TCB/queue, NVMe SQE/CQE, PRP and identify parsing) with the
kernel's userland cc and executes them against a fake NVMe register block,
TCB arrays and a fake admin queue/controller model.  It never accesses
Apple MMIO, bus_space, busdma, SART or interrupts and proves nothing about
physical hardware.

Output (optional):
  tests/logs/ans-desc-unit-<date>.log (written by --log)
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

BUILD_DISK = os.path.join(PROJECT, "build/vm/siliconbsd-build-15.2.qcow2")
DRIVER_DIR = os.path.join(PROJECT, "drivers/storage/apple_ans")
TEST_SRC = os.path.join(PROJECT, "tests/unit/ans_desc_test.c")
HTTP_PORT = 8126
SOURCES = (
    (os.path.join(DRIVER_DIR, "apple_ans.h"), "apple_ans.h"),
    (os.path.join(DRIVER_DIR, "apple_ans_desc.h"), "apple_ans_desc.h"),
    (TEST_SRC, "ans_desc_test.c"),
)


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
    tgz = os.path.join(dest_dir, "ans-desc-unit.tar.gz")
    with tarfile.open(tgz, "w:gz") as tf:
        for src, arc in SOURCES:
            if not os.path.exists(src):
                raise SystemExit(f"missing source file: {src}")
            tf.add(src, arcname=arc)
    h = hashlib.sha256(open(tgz, "rb").read()).hexdigest()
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

    stage_dir = tempfile.mkdtemp(prefix="siliconbsd-ans-unit-")
    tmp = tempfile.mkdtemp(prefix="siliconbsd-ans-unit-vm-")
    logf = None
    if args.log:
        logf = open(args.log, "w")

    def logline(line):
        print(line, flush=True)
        if logf:
            logf.write(line + "\n")
            logf.flush()

    def say(tag, text):
        for line in text.rstrip("\n").splitlines():
            logline(f"[{tag}] {line}")

    ok = False
    error = None
    vm = None
    httpd = None
    try:
        tgz, src_sha = make_source_archive(stage_dir)
        shutil.copyfile(tgz, os.path.join(tmp, "ans-desc-unit.tar.gz"))
        httpd = start_http_server(tmp, HTTP_PORT)
        vm_log = os.path.join(tmp, "vm-serial.log")
        vm = QemuVM(disk=BUILD_DISK, log_path=vm_log, mem=args.mem,
                    cpus=args.cpus, snapshot=True)
        vm.start()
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

        logline("# SiliconBSD ANS2 descriptor/NVMe helper unit test")
        logline(f"# generated_utc: {time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}")
        logline(f"# source_archive_sha256: {src_sha}")
        logline("# scope: userland unit test with fake NVMe registers in QEMU virt; "
                 "no Apple hardware I/O, bus_space, busdma, SART or IRQ path")

        sh("uname -a; freebsd-version", tag="vm")
        sh("rm -rf /root/ans_desc_unit && mkdir -p /root/ans_desc_unit",
           tag="clean")
        sh(f"fetch -q -o /root/ans_desc_unit/ans-desc-unit.tar.gz "
           f"http://10.0.2.2:{HTTP_PORT}/ans-desc-unit.tar.gz", timeout=120,
           tag="fetch")
        got = sh("sha256 -q /root/ans_desc_unit/ans-desc-unit.tar.gz",
                 tag="sha256")
        if src_sha not in got:
            raise RuntimeError(f"guest source sha256 mismatch: {got!r}")
        sh("tar -xzf /root/ans_desc_unit/ans-desc-unit.tar.gz "
           "-C /root/ans_desc_unit && ls -l /root/ans_desc_unit", tag="extract")

        compile_out = sh(
            "cd /root/ans_desc_unit && "
            "cc -std=gnu11 -O2 -Wall -Wextra -Werror -I. "
            "ans_desc_test.c -o ans_desc_test 2>&1; echo COMPILE_RC=$?",
            timeout=180, tag="compile", check=False)
        if "COMPILE_RC=0" not in compile_out:
            raise RuntimeError("unit test compile failed")

        run_out = sh(
            "cd /root/ans_desc_unit && "
            "./ans_desc_test 2>&1; rc=$?; echo UNIT_RC=$rc",
            timeout=120, tag="run", check=False)
        if "UNIT_RC=0" not in run_out or \
                "ANS_DESC_UNIT_RESULT=PASS" not in run_out:
            raise RuntimeError("unit test failed")

        ok = True
        logline("RESULT: PASS (userland descriptor/NVMe helper unit test "
                "with fake registers in QEMU virt; not hardware or driver "
                "execution)")
    except Exception as e:  # noqa: BLE001
        error = e
        logline(f"RESULT: FAIL ({e})")
    finally:
        if vm is not None:
            try:
                clean = vm.poweroff(timeout=180)
                if not clean:
                    vm.stop()
                logline(f"poweroff_clean: {clean}")
            except Exception as e:  # noqa: BLE001
                logline(f"poweroff_error: {e}")
                vm.stop()
        if httpd is not None:
            httpd.shutdown()
        shutil.rmtree(tmp, ignore_errors=True)
        shutil.rmtree(stage_dir, ignore_errors=True)
        if logf:
            logf.close()
    if not ok:
        raise SystemExit(f"ANS2 descriptor unit test failed: {error}")


if __name__ == "__main__":
    main()
