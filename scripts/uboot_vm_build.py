#!/usr/bin/env python3
"""Build Asahi U-Boot (apple_m1_defconfig) inside a fresh FreeBSD 15.2 arm64
VM on QEMU/HVF, driven over the serial console.

Host macOS cannot link the U-Boot host tools (they rely on ELF linker-defined
__start/__stop section symbols), so the build runs in a FreeBSD arm64 VM --
the same architecture as the target.  The VM is a copy of the verified
official FreeBSD 15.2-RELEASE image, grown to 12 GiB on first boot.

Inputs (all local, checksum-pinned):
  Project/build/uboot-src/u-boot-src-b33034a.tar.gz
      `git archive` of third_party/u-boot at b33034a515a068381c4aa28831fb709e91300cd1

Outputs uploaded to Project/build/uboot-out/ (git-ignored):
  u-boot-nodtb.bin, u-boot.bin, uboot-apple-dtbs.tar.gz, build facts/logs

Usage: python3 scripts/uboot_vm_build.py [--force-disk]
"""
import argparse
import hashlib
import os
import re
import shutil
import subprocess
import sys
import time

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from vm_serial import QemuVM  # noqa: E402
from freebsd_vm_build import BuildDriver, start_http_server  # noqa: E402

UBOOT_REV = "b33034a515a068381c4aa28831fb709e91300cd1"
SRC_ARCHIVE = os.path.join(PROJECT, "build/uboot-src/u-boot-src-b33034a.tar.gz")
SRC_SHA256 = "5fbe5f50a69cc12238cfb76c93c6ad16b5118a21ff63c2cded909a5ab7ed9a88"
BASE_DISK = os.path.join(PROJECT, "build/vm/freebsd-15.2-base.qcow2")
WORK_DISK = os.path.join(PROJECT, "build/vm/uboot-build-15.2.qcow2")
OUT_DIR = os.path.join(PROJECT, "build/uboot-out")
HTTP_PORT = 8100
UPLOAD_PORT = 8098

# FreeBSD base clang keeps stdbool.h/stdarg.h in /usr/include (not in its
# resource include dir), and U-Boot compiles with -nostdinc; -idirafter
# restores those standard headers without overriding U-Boot's own headers.
# U-Boot's Makefile adds "-no-integrated-as" for clang with CROSS_COMPILE,
# which requires a GNU aarch64-linux-gnu-as not present in the FreeBSD base
# VM; overriding CLANG_FLAGS at make level selects the aarch64-linux-gnu
# target while keeping clang's integrated assembler.
#
# Linking must use GNU ld (aarch64-none-elf-binutils), not FreeBSD's ld.lld:
# lld mis-handles U-Boot's ".bss ADDR(.rela.dyn) (OVERLAY)" linker script,
# placing .bss at address 0 and emitting an ARM64 Image header with
# image_size=0x80000 while the binary is 0xa9b60 bytes.  m1n1's payload
# loader asserts size <= kernel->image_size (payload.c:load_kernel), and
# U-Boot's BSS clear would zero the start of its own text.  The resulting
# u-boot-nodtb.bin is checked on the host after build.
GNU_LD = "/usr/local/bin/aarch64-none-elf-ld"
UBOOT_MAKE_VARS = (
    "CROSS_COMPILE=aarch64-linux-gnu- CLANG_FLAGS=--target=aarch64-linux-gnu "
    f"CC=clang LD={GNU_LD} AR=llvm-ar NM=llvm-nm STRIP=llvm-strip "
    "OBJCOPY=llvm-objcopy OBJDUMP=llvm-objdump READELF=llvm-readelf "
    "HOSTCC=cc KCFLAGS=-idirafter\\ /usr/include"
)


def prepare_disk(force=False):
    if force and os.path.exists(WORK_DISK):
        os.remove(WORK_DISK)
    if not os.path.exists(WORK_DISK):
        if not os.path.exists(BASE_DISK):
            raise SystemExit(f"missing base image: {BASE_DISK}")
        print(f"[disk] copying {BASE_DISK} -> {WORK_DISK}", flush=True)
        shutil.copyfile(BASE_DISK, WORK_DISK)
        subprocess.run(["qemu-img", "resize", WORK_DISK, "12G"], check=True)


def validate_uboot_image(path):
    """Reject a U-Boot image m1n1 cannot load.

    m1n1's payload.c:load_kernel() asserts size <= kernel->image_size for the
    ARM64 Image header at offset 0x10.  A link with FreeBSD ld.lld produced
    image_size=0x80000 for a 695136-byte binary; GNU ld produces the correct
    effective size (>= file size).
    """
    data = open(path, "rb").read()
    if len(data) < 0x40 or data[0x38:0x3c] != b"ARMd":
        raise RuntimeError(f"{path}: missing ARM64 Image header magic")
    image_size = int.from_bytes(data[0x10:0x18], "little")
    if image_size < len(data):
        raise RuntimeError(
            f"{path}: ARM64 Image header image_size=0x{image_size:x} is "
            f"smaller than binary size=0x{len(data):x}; m1n1 load_kernel() "
            "would assert (U-Boot not linked with GNU ld?)"
        )
    print(f"[uboot] image_size=0x{image_size:x} >= file size=0x{len(data):x}",
          flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--force-disk", action="store_true",
                    help="discard existing uboot-build-15.2.qcow2 first")
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="2")
    ap.add_argument("--jobs", default="2")
    args = ap.parse_args()

    if not os.path.exists(SRC_ARCHIVE):
        raise SystemExit(f"missing source archive: {SRC_ARCHIVE}")
    h = hashlib.sha256(open(SRC_ARCHIVE, "rb").read()).hexdigest()
    if h != SRC_SHA256:
        raise SystemExit(f"source archive sha256 mismatch: {h} != {SRC_SHA256}")

    os.makedirs(OUT_DIR, exist_ok=True)
    prepare_disk(args.force_disk)

    httpd = start_http_server(os.path.dirname(SRC_ARCHIVE), HTTP_PORT)
    work = argparse.Namespace(
        disk=WORK_DISK,
        log_dir=OUT_DIR,
        session_log="vm-uboot-session.log",
        upload_port=UPLOAD_PORT,
        mem=args.mem,
        cpus=args.cpus,
    )
    d = BuildDriver(work)

    def sh(cmd, timeout=120, tag=None):
        return d.sh(cmd, timeout=timeout, tag=tag)

    def upload(remote, name):
        d.upload(remote, name)

    try:
        d.boot_and_login(boot_timeout=420)
        sh("date; df -h / | tail -1", tag="vm")
        sh("rm -f /root/uboot-src.tar.gz", tag="clean")

        print("[vm] fetching U-Boot source archive from host", flush=True)
        sh("fetch -q -o /root/uboot-src.tar.gz "
           f"http://10.0.2.2:{HTTP_PORT}/u-boot-src-b33034a.tar.gz", timeout=300)
        got = sh("sha256 -q /root/uboot-src.tar.gz").strip().splitlines()[-1].strip()
        if got != SRC_SHA256:
            raise RuntimeError(f"guest sha256 mismatch: {got}")
        print(f"[vm] source sha256 OK: {got}", flush=True)

        print("[vm] ensuring build tools (gmake, swig, pkgconf, bison, flex, gnutls, bash)", flush=True)
        sh("if ! command -v pkg >/dev/null 2>&1; then "
           "env ASSUME_ALWAYS_YES=yes pkg bootstrap -f; fi", timeout=600)
        out = sh("for i in 1 2 3 4 5; do "
                 "env ASSUME_ALWAYS_YES=yes pkg install -y gmake swig pkgconf "
                 "bison flex gnutls bash aarch64-none-elf-binutils && break; "
                 "sleep 5; done; "
                 "test -x " + GNU_LD + " && echo GNU_LD_OK || echo GNU_LD_MISSING",
                 timeout=1800)
        if "GNU_LD_OK" not in out:
            raise RuntimeError("required GNU ld (aarch64-none-elf-binutils) "
                               "is not installed in the build VM")
        out = sh("gmake --version | head -1; swig -version | head -2; bison --version | head -1; flex --version | head -1; pkg-config --modversion gnutls; bash --version | head -1; " + GNU_LD + " --version | head -1",
                 tag="tools-check")
        if "GNU ld" not in out:
            raise RuntimeError("GNU ld check failed")

        sh("rm -rf /root/u-boot-src /root/uboot-build /root/uboot-logs && mkdir -p /root/uboot-logs", tag="clean")
        sh("tar -xzf /root/uboot-src.tar.gz -C /root && ls -d /root/u-boot-src", timeout=300, tag="extract")
        sh("cd /root/u-boot-src && git rev-parse HEAD 2>/dev/null || echo '(archive, no .git)'")
        sh("freebsd-version; clang --version | head -1; gmake --version | head -1", tag="tools")

        rc = d.run_bg("uboot_defconfig",
                      f"cd /root/u-boot-src && gmake O=/root/uboot-build {UBOOT_MAKE_VARS} apple_m1_defconfig")
        drc = d.wait_bg("uboot_defconfig", poll=10, timeout=600)
        print(f"[uboot] defconfig rc={drc}", flush=True)
        if drc != 0:
            sh("tail -30 /root/uboot_defconfig.log", tag="defconfig-log")
            raise RuntimeError(f"defconfig failed rc={drc}")

        rc = d.run_bg("uboot_build",
                      f"cd /root/u-boot-src && gmake O=/root/uboot-build -j{args.jobs} {UBOOT_MAKE_VARS}")
        brc = d.wait_bg("uboot_build", poll=60, timeout=7200)
        print(f"[uboot] build rc={brc}", flush=True)
        sh("tail -30 /root/uboot_build.log | cut -c1-240", tag="tail")
        if brc != 0:
            raise RuntimeError(f"U-Boot build failed rc={brc}")

        sh("ls -lh /root/uboot-build/u-boot-nodtb.bin /root/uboot-build/u-boot.bin "
           "/root/uboot-build/u-boot.dtb 2>&1", tag="artifacts")
        sh("find /root/uboot-build -name '*.dtb' | head -40", tag="dtbs")
        sh("find /root/uboot-build -name '*.dtb' -print | sort > /root/uboot-apple-dtbs.list; "
           "sed 's#.*/##' /root/uboot-apple-dtbs.list | head -20", tag="dtb-list")

        # Collect the Apple DTBs from the build tree into one tarball.
        sh("cd /root/uboot-build/arch/arm/dts 2>/dev/null && "
           "tar -czf /root/uboot-apple-dtbs.tar.gz apple/*.dtb 2>/dev/null || "
           "(cd /root/uboot-build && find . -name '*.dtb' -print0 | tar --null -czf /root/uboot-apple-dtbs.tar.gz -T -)",
           timeout=300, tag="dtb-tar")

        # Facts + logs
        sh("(freebsd-version; uname -a; echo '---'; "
           "ls -l /root/uboot-build/u-boot-nodtb.bin /root/uboot-build/u-boot.bin; echo '---'; "
           "sha256 /root/uboot-build/u-boot-nodtb.bin /root/uboot-build/u-boot.bin "
           "/root/uboot-build/u-boot.dtb 2>/dev/null; echo '---'; "
           "sha256 /root/uboot-src.tar.gz) > /root/uboot-facts.txt", tag="facts")

        upload("/root/uboot-build/u-boot-nodtb.bin", "u-boot-nodtb.bin")
        upload("/root/uboot-build/u-boot.bin", "u-boot.bin")
        sh("test -f /root/uboot-build/u-boot.dtb && echo YES || echo NO")
        if "YES" in sh("test -f /root/uboot-build/u-boot.dtb && echo YES || echo NO"):
            upload("/root/uboot-build/u-boot.dtb", "u-boot.dtb")
        upload("/root/uboot-apple-dtbs.tar.gz", "uboot-apple-dtbs.tar.gz")
        upload("/root/uboot-facts.txt", "uboot-facts.txt")
        upload("/root/uboot_build.log", "uboot_build.log")
        validate_uboot_image(os.path.join(OUT_DIR, "u-boot-nodtb.bin"))
        validate_uboot_image(os.path.join(OUT_DIR, "u-boot.bin"))
        print("[done] U-Boot build artifacts uploaded to", OUT_DIR, flush=True)
    finally:
        try:
            ok = d.vm.poweroff(timeout=180) if d.vm else False
            if d.vm and not ok:
                d.vm.stop()
            print("poweroff clean:", ok, flush=True)
        except Exception as e:  # noqa: BLE001
            print("poweroff error:", e, flush=True)
        httpd.shutdown()
        d.uploads.stop()


if __name__ == "__main__":
    main()
