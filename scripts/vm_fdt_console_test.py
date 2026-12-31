#!/usr/bin/env python3
"""Validate FreeBSD's hw.fdt.console override for a non-serial stdout-path.

Why: Asahi U-Boot's arch/arm/mach-apple/board.c:ft_board_setup() rewrites
/chosen/stdout-path to /chosen/framebuffer when a keyboard is found, the
stdout env contains vidconsole and a framebuffer exists (i.e. on a normal
boot outside the m1n1 hypervisor). FreeBSD's uart_cpu_fdt_probe() then finds
no UART console because stdout-path points at a non-serial node, unless the
kernel env `hw.fdt.console` names the UART node explicitly.

This test uses the QEMU virt DTB from vm_fdt_test.py, rewrites
/chosen/stdout-path from the PL011 UART to the non-serial PL031 RTC node
(simulating U-Boot's rewrite), and boots with
`hw.fdt.console="/pl011@9000000"` in /boot/loader.conf. It proves the
override reaches the kernel as kenv and restores the serial console.

This is a QEMU virt test only; it says nothing about Apple hardware.
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from vm_serial import QemuVM, QEMU  # noqa: E402

BASE_DISK = os.path.join(PROJECT, "build/vm/freebsd-15.2-base.qcow2")
WORK_DISK = os.path.join(PROJECT, "build/vm/fdt-console-test-15.2.qcow2")
DTB_PATH = os.path.join(PROJECT, "build/vm/qemu-virt-fdt.dtb")
REWRITE_DTB = os.path.join(PROJECT, "build/vm/qemu-virt-fdt-uboot-rewrite.dtb")
PREP_LOG = os.path.join(PROJECT, "build/vm/fdt-console-prep.log")
FINAL_LOG = os.path.join(PROJECT, "tests/logs/vm-fdt-console-15.2.log")
NEG_DISK = os.path.join(PROJECT, "build/vm/fdt-console-negative-15.2.qcow2")
NEG_PREP_LOG = os.path.join(PROJECT, "build/vm/fdt-console-negative-prep.log")
NEG_LOG = os.path.join(PROJECT, "tests/logs/vm-fdt-console-negative-15.2.log")

UART_PATH = "/pl011@9000000"
NON_SERIAL_PATH = "/pl031@9010000"

LOADER_CONF_LINES = (
    "\n# SiliconBSD FDT console override test (disposable VM disk)\n"
    'autoboot_delay="0"\n'
    'hw.fdt.console="/pl011@9000000"\n'
)
NEG_LOADER_CONF_LINES = (
    "\n# SiliconBSD FDT console negative test (disposable VM disk)\n"
    'autoboot_delay="0"\n'
)

SERIAL_CMDS = [
    "uname -a",
    "kenv | grep -E 'hw.fdt.console|kern.cfg.order'",
    "dmesg | grep -E 'Using DTB|ofwbus|uart0|acpi0'",
    "echo acpi_count=$(dmesg | grep -c 'acpi0:')",
]


def login(vm, timeout=240):
    if not vm.read_until(b"login:", timeout=timeout):
        raise RuntimeError("VM did not reach login prompt")
    vm.sendline("root")
    m = vm.read_until([b"Password:", re.compile(rb"root@[^\n]*# ")],
                      timeout=30)
    if m == b"Password:":
        vm.sendline("root")
        if not vm.read_until(re.compile(rb"root@[^\n]*# "), timeout=30):
            raise RuntimeError("no root prompt after password")
    elif m is None:
        raise RuntimeError("no root prompt after login")


def make_overlay(disk, force=False):
    if force and os.path.exists(disk):
        os.remove(disk)
    if not os.path.exists(disk):
        if not os.path.exists(BASE_DISK):
            raise SystemExit(f"missing base image: {BASE_DISK}")
        subprocess.run([
            "qemu-img", "create", "-f", "qcow2", "-F", "qcow2",
            "-b", BASE_DISK, disk,
        ], check=True, stdout=subprocess.DEVNULL)


def dump_dtb(mem, cpus):
    cmd = [
        QEMU,
        "-M", f"virt,dumpdtb={DTB_PATH}",
        "-accel", "hvf",
        "-cpu", "host",
        "-smp", str(cpus),
        "-m", str(mem),
        "-display", "none",
        "-drive", f"if=virtio,format=qcow2,file={WORK_DISK}",
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE)
    if not os.path.exists(DTB_PATH):
        raise RuntimeError(f"QEMU did not create {DTB_PATH}")
    print(f"[dtb] {DTB_PATH} ({os.path.getsize(DTB_PATH)} bytes)", flush=True)


def configure_loader_conf(disk, log_path, marker, lines, mem, cpus):
    vm = QemuVM(disk=disk, log_path=log_path, mem=mem, cpus=cpus,
                snapshot=False)
    vm.start()
    try:
        login(vm, timeout=240)
        cmd = (
            "if [ ! -f /boot/loader.conf ] || "
            f"! grep -q '{marker}' /boot/loader.conf; then "
            f"printf '%s' '{lines}' >> /boot/loader.conf; fi; "
            f"grep -A4 '{marker}' /boot/loader.conf"
        )
        out = vm.command(cmd, timeout=60)
        if out is None:
            raise RuntimeError("failed to update /boot/loader.conf")
        print(f"[prep] {marker}: loader.conf settings present", flush=True)
        if not vm.poweroff(timeout=120):
            raise RuntimeError("prep VM did not power off cleanly")
    finally:
        vm.stop()


def rewrite_stdout_path():
    old = subprocess.check_output(
        ["fdtget", "-t", "s", DTB_PATH, "/chosen", "stdout-path"]
    ).decode().strip()
    if old != UART_PATH:
        raise RuntimeError(f"unexpected QEMU /chosen/stdout-path: {old!r}")
    shutil.copyfile(DTB_PATH, REWRITE_DTB)
    subprocess.run(
        ["fdtput", "-t", "s", REWRITE_DTB, "/chosen", "stdout-path",
         NON_SERIAL_PATH],
        check=True,
    )
    new = subprocess.check_output(
        ["fdtget", "-t", "s", REWRITE_DTB, "/chosen", "stdout-path"]
    ).decode().strip()
    if new != NON_SERIAL_PATH:
        raise RuntimeError(f"failed to rewrite stdout-path: {new!r}")
    print(f"[dtb] rewritten stdout-path: {old} -> {new}", flush=True)


def run_boot(mem, cpus):
    extra = ["-M", "virt,acpi=off", "-dtb", REWRITE_DTB]
    vm = QemuVM(disk=WORK_DISK, log_path=FINAL_LOG, mem=mem, cpus=cpus,
                extra_args=extra, snapshot=True)
    vm.start()
    rc = 0
    try:
        login(vm, timeout=240)
        for cmd in SERIAL_CMDS:
            out = vm.command(cmd, timeout=120)
            if out is None:
                print(f"[console] command timed out: {cmd}", flush=True)
                rc = 1
                break
            print(f">>> {cmd}", flush=True)
            print(out.decode("utf-8", "replace"), flush=True)
        if rc == 0:
            if not vm.poweroff(timeout=120):
                print("[console] warning: guest did not power off cleanly",
                      flush=True)
    finally:
        vm.stop()
    return rc


def run_negative_boot(mem, cpus):
    """Boot the rewritten DTB without hw.fdt.console; expect no kernel console."""
    extra = ["-M", "virt,acpi=off", "-dtb", REWRITE_DTB]
    vm = QemuVM(disk=NEG_DISK, log_path=NEG_LOG, mem=mem, cpus=cpus,
                extra_args=extra, snapshot=True)
    vm.start()
    try:
        if not vm.read_until(b"Using DTB provided by EFI at", timeout=240):
            raise RuntimeError("negative boot: loader did not hand off DTB")
        # Wait for a kernel banner; none should arrive on the serial console.
        vm.read_until(b"FreeBSD 15.2-RELEASE releng/15.2", timeout=30)
    finally:
        # Snapshot boot (-snapshot): no guest disk writes; stop QEMU directly.
        vm.stop()
    data = open(NEG_LOG, "rb").read()
    if b"Using DTB provided by EFI at" not in data or \
            b"Loading shutdown splash ok" not in data:
        print("FAIL: negative boot did not reach kernel handoff", flush=True)
        return 1
    # ---<<BOOT>>--- and the banner are kernel printfs (subr_prf.c). If the
    # kernel had selected a serial console they would appear here.
    if b"---<<BOOT>>---" in data or b"FreeBSD 15.2-RELEASE releng/15.2" in data:
        print("FAIL: kernel produced serial output despite non-serial "
              "stdout-path", flush=True)
        return 1
    print(f"PASS: non-serial stdout-path yields no kernel serial console; "
          f"log: {NEG_LOG}", flush=True)
    return 0


def verify_log():
    data = open(FINAL_LOG, "rb").read()
    required = [
        b"Using DTB provided by EFI at",
        b"ofwbus0: <Open Firmware Device Tree>",
        b"uart0: <PrimeCell UART (PL011)>",
    ]
    missing = [m for m in required if m not in data]
    if not re.search(rb"hw\.fdt\.console.*pl011@9000000", data):
        missing.append(b"hw.fdt.console=.../pl011@9000000 in kenv")
    if b"acpi_count=0" not in data:
        missing.append(b"acpi_count=0")
    if missing:
        for m in missing:
            print(f"FAIL: missing marker: {m!r}", flush=True)
        return 1
    print(f"PASS: hw.fdt.console override verified; log: {FINAL_LOG}",
          flush=True)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--force-disk", action="store_true")
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="2")
    args = ap.parse_args()

    os.makedirs(os.path.dirname(DTB_PATH), exist_ok=True)
    make_overlay(WORK_DISK, args.force_disk)
    dump_dtb(args.mem, args.cpus)
    rewrite_stdout_path()
    configure_loader_conf(WORK_DISK, PREP_LOG,
                          "SiliconBSD FDT console override test",
                          LOADER_CONF_LINES, args.mem, args.cpus)
    rc = run_boot(args.mem, args.cpus)
    if rc == 0:
        rc = verify_log()
    if rc == 0:
        make_overlay(NEG_DISK, args.force_disk)
        configure_loader_conf(NEG_DISK, NEG_PREP_LOG,
                              "SiliconBSD FDT console negative test",
                              NEG_LOADER_CONF_LINES, args.mem, args.cpus)
        rc = run_negative_boot(args.mem, args.cpus)
    sys.exit(rc)


if __name__ == "__main__":
    main()
