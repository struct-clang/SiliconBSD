#!/usr/bin/env python3
"""Validate FreeBSD EFI loader + kernel FDT handoff under QEMU virt.

This does NOT boot an Apple device tree and says nothing about M1 hardware.
It proves the FreeBSD plumbing used by the Apple boot chain:

  EDK2 firmware --(EFI FDT config table)--> loader.efi --(DTB metadata)-->
  FreeBSD arm64 kernel using ofwbus/simplebus instead of ACPI.

Steps:
  1. Dump a QEMU virt DTB matching the VM topology (HVF, host CPU, -smp, -m).
     The DTB must match the machine options; a mismatched DTB makes EDK2's
     FdtPciHostBridgeLib assert during firmware init.
  2. Boot a disposable copy of the FreeBSD 15.2 base image once with ACPI and
     append `autoboot_delay="0"` to /boot/loader.conf.  With `acpi=off` the
     kernel's bus_probe() has no ACPI root pointer and selects FDT.
  3. Snapshot-boot that image with `-M virt,acpi=off -dtb <dtb>`.  EDK2 then
     exposes the QEMU DTB through the EFI FDT table, loader.efi prints
     "Using DTB provided by EFI at ...", and the kernel attaches ofwbus /
     simplebus / GIC / PL011 / PCI via FDT rather than ACPI.
  4. Verify the expected marker lines and save the complete serial log.

Outputs:
  build/vm/fdt-test-15.2.qcow2          disposable test disk (git-ignored)
  build/vm/qemu-virt-fdt.dtb            QEMU-generated test DTB (git-ignored)
  build/vm/fdt-prep.log                 prep-boot serial log (git-ignored)
  tests/logs/vm-fdt-15.2.log            final FDT boot serial log (tracked)

Usage: python3 scripts/vm_fdt_test.py [--force-disk] [--mem 2048] [--cpus 2]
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
WORK_DISK = os.path.join(PROJECT, "build/vm/fdt-test-15.2.qcow2")
DTB_PATH = os.path.join(PROJECT, "build/vm/qemu-virt-fdt.dtb")
PREP_LOG = os.path.join(PROJECT, "build/vm/fdt-prep.log")
FINAL_LOG = os.path.join(PROJECT, "tests/logs/vm-fdt-15.2.log")

# With acpi=off there is no ACPI root pointer, so the kernel's bus_probe()
# selects FDT automatically; only the autoboot delay needs to be persisted.
LOADER_CONF_LINES = (
    "\n# SiliconBSD FDT handoff test (disposable VM disk)\n"
    'autoboot_delay="0"\n'
)

SERIAL_CMDS = [
    "uname -a",
    "sysctl -n hw.ncpu; uname -m",
    "dmesg | grep -E 'Using DTB|ofwbus|simplebus|psci0|cpulist|gic0|"
    "generic_timer0|pcib0|pci0: <OFW|uart0|pmu0|virtio_pci0|vtnet0'",
    "echo acpi_count=$(dmesg | grep -c 'acpi0:')",
    "df -h / | tail -1",
]

REQUIRED_MARKERS = [
    b"Using DTB provided by EFI at",
    b"ofwbus0: <Open Firmware Device Tree>",
    b"simplebus0: <Flattened device tree simple bus> on ofwbus0",
    b"gic0: <ARM Generic Interrupt Controller v3.0>",
    b"pcib0: <Generic PCI host controller>",
    b"pci0: <OFW PCI bus> on pcib0",
    b"uart0: <PrimeCell UART (PL011)>",
    b"on ofwbus0",
]


def dump_dtb(mem, cpus):
    """Dump the QEMU virt DTB with the exact machine topology used to boot."""
    cmd = [
        QEMU,
        "-M", f"virt,dumpdtb={DTB_PATH}",
        "-accel", "hvf",
        "-cpu", "host",
        "-smp", str(cpus),
        "-m", str(mem),
        "-display", "none",
        "-netdev", "user,id=n0",
        "-device", "virtio-net-pci,netdev=n0",
        "-drive", f"if=virtio,format=qcow2,file={WORK_DISK}",
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE)
    if not os.path.exists(DTB_PATH):
        raise RuntimeError(f"QEMU did not create {DTB_PATH}")
    print(f"[dtb] {DTB_PATH} ({os.path.getsize(DTB_PATH)} bytes)", flush=True)


def prepare_disk(force=False):
    if force and os.path.exists(WORK_DISK):
        os.remove(WORK_DISK)
    if not os.path.exists(WORK_DISK):
        if not os.path.exists(BASE_DISK):
            raise SystemExit(f"missing base image: {BASE_DISK}")
        print(f"[disk] copying {BASE_DISK} -> {WORK_DISK}", flush=True)
        shutil.copyfile(BASE_DISK, WORK_DISK)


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


def configure_loader_conf(mem, cpus):
    """Boot with ACPI once and persist the FDT test settings in loader.conf."""
    vm = QemuVM(disk=WORK_DISK, log_path=PREP_LOG, mem=mem, cpus=cpus,
                snapshot=False)
    vm.start()
    try:
        login(vm, timeout=240)
        cmd = (
            "if [ ! -f /boot/loader.conf ] || "
            "! grep -q 'SiliconBSD FDT handoff test' /boot/loader.conf; then "
            f"printf '%s' '{LOADER_CONF_LINES}' >> /boot/loader.conf; fi; "
            "grep -A2 'SiliconBSD FDT handoff test' /boot/loader.conf"
        )
        out = vm.command(cmd, timeout=60)
        if out is None:
            raise RuntimeError("failed to update /boot/loader.conf")
        print("[prep] loader.conf test settings present", flush=True)
        if not vm.poweroff(timeout=120):
            raise RuntimeError("prep VM did not power off cleanly")
    finally:
        vm.stop()


def run_fdt_boot(mem, cpus):
    extra = ["-M", "virt,acpi=off", "-dtb", DTB_PATH]
    vm = QemuVM(disk=WORK_DISK, log_path=FINAL_LOG, mem=mem, cpus=cpus,
                extra_args=extra, snapshot=True)
    vm.start()
    rc = 0
    try:
        login(vm, timeout=240)
        for cmd in SERIAL_CMDS:
            out = vm.command(cmd, timeout=120)
            if out is None:
                print(f"[fdt] command timed out: {cmd}", flush=True)
                rc = 1
                break
            print(f">>> {cmd}", flush=True)
            print(out.decode("utf-8", "replace"), flush=True)
        if rc == 0:
            if not vm.poweroff(timeout=120):
                print("[fdt] warning: guest did not power off cleanly",
                      flush=True)
    finally:
        vm.stop()
    return rc


def verify_log():
    data = open(FINAL_LOG, "rb").read()
    missing = [m for m in REQUIRED_MARKERS if m not in data]
    if re.search(rb"(?m)^acpi0:", data):
        missing.append(b"unexpected acpi0: device line present")
    if missing:
        for m in missing:
            print(f"FAIL: missing marker: {m!r}", flush=True)
        return 1
    if b"acpi_count=0" not in data:
        print("FAIL: expected acpi_count=0 in dmesg check", flush=True)
        return 1
    print(f"PASS: FDT handoff verified; serial log: {FINAL_LOG}", flush=True)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--force-disk", action="store_true",
                    help="discard and recreate the disposable test disk")
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="2")
    args = ap.parse_args()

    os.makedirs(os.path.dirname(DTB_PATH), exist_ok=True)
    prepare_disk(args.force_disk)
    dump_dtb(args.mem, args.cpus)
    configure_loader_conf(args.mem, args.cpus)
    rc = run_fdt_boot(args.mem, args.cpus)
    if rc == 0:
        rc = verify_log()
    sys.exit(rc)


if __name__ == "__main__":
    main()
