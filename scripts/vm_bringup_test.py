#!/usr/bin/env python3
"""Boot the host-built RAM-root ESP image under QEMU virt with FDT only.

This validates the SiliconBSD native bring-up artifact layout end to end in
a VM:

  EDK2 UEFI -> /EFI/BOOT/BOOTAA64.EFI (FreeBSD loader.efi)
            -> /boot/kernel/kernel (locally built FreeBSD 15.2 GENERIC)
            -> /boot/root.img preloaded as md_image (md0)
            -> static /sbin/init from the RAM root mounts devfs, starts
               /rescue/sh on /dev/console

QEMU is run with `-M virt,acpi=off -dtb <QEMU virt DTB>`, so the kernel uses
the same FDT attachments as the Apple path (ofwbus/simplebus/PL011) instead
of ACPI.  The test variant of loader.conf sets hw.fdt.console to the QEMU
PL011 node and kern.cfg.order="fdt".

This is a QEMU virt test only.  It says nothing about Apple hardware, the
m1n1/U-Boot chain, the Apple DTB, ANS2 storage, display or keyboards.  The
Apple ESP image built by build_native_image.py is not booted here and has
not been installed anywhere.

Usage: python3 scripts/vm_bringup_test.py [--mem 2048] [--cpus 2]
"""
import argparse
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from vm_serial import QemuVM, QEMU  # noqa: E402

ESP_IMAGE = os.path.join(PROJECT, "build/native-bringup/esp-qemu-virt.img")
DTB_PATH = os.path.join(PROJECT, "build/vm/qemu-virt-bringup-fdt.dtb")
LOG_PATH = os.path.join(PROJECT, "tests/logs/vm-bringup-15.2.log")

PROMPT_RE = re.compile(rb"(?m)^# $")

COMMANDS = [
    "sysctl -n kern.ostype kern.osrelease kern.version hw.machine",
    "kenv",
    "mount",
    "df -h /",
    "ls -l /dev/console /dev/md0 /rescue/sh /sbin/init",
    "dmesg | tail -n 30",
    "echo userland-ok",
]


def dump_dtb(mem, cpus):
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
        "-drive", f"if=virtio,format=raw,file={ESP_IMAGE}",
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE)
    if not os.path.exists(DTB_PATH):
        raise RuntimeError(f"QEMU did not create {DTB_PATH}")
    print(f"[dtb] {DTB_PATH} ({os.path.getsize(DTB_PATH)} bytes)", flush=True)


def run_cmd(vm, cmd, timeout=90):
    vm.drain(quiet=0.2)
    start = len(vm.buf)
    if not vm.sendline(cmd):
        raise RuntimeError("could not send command")
    if not vm.read_until(PROMPT_RE, timeout=timeout):
        raise RuntimeError(f"no shell prompt after command: {cmd}")
    text = vm.buf[start:vm.pos].decode("utf-8", "replace")
    print(text.rstrip("\n"), flush=True)
    return text


def verify_log():
    data = open(LOG_PATH, "rb").read()
    required = [
        b"Using DTB provided by EFI at",
        b"ofwbus0: <Open Firmware Device Tree>",
        b"FreeBSD 15.2-RELEASE",
        b"md0: Preloaded image",
        b"/boot/root.img",
        b"SILICONBSD_BRINGUP_READY",
        b"SiliconBSD bring-up init",
        b"/dev/md0",
        b"userland-ok",
        b"hw.fdt.console",
        b"pl011@9000000",
        b"kern.cfg.order",
    ]
    missing = [m for m in required if m not in data]
    if re.search(rb"(?m)^acpi0:", data):
        missing.append(b"unexpected acpi0: device line present")
    if missing:
        for m in missing:
            print(f"FAIL: missing marker: {m!r}", flush=True)
        return 1
    print(f"PASS: RAM-root ESP boot verified in QEMU virt; log: {LOG_PATH}",
          flush=True)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="2")
    args = ap.parse_args()

    if not os.path.exists(ESP_IMAGE):
        raise SystemExit(
            f"missing {ESP_IMAGE}; run scripts/build_native_image.py first")
    os.makedirs(os.path.dirname(DTB_PATH), exist_ok=True)
    os.makedirs(os.path.dirname(LOG_PATH), exist_ok=True)
    dump_dtb(args.mem, args.cpus)

    extra = ["-M", "virt,acpi=off", "-dtb", DTB_PATH]
    vm = QemuVM(disk=ESP_IMAGE, disk_format="raw", log_path=LOG_PATH,
                mem=args.mem, cpus=args.cpus, extra_args=extra,
                snapshot=True)
    rc = 0
    vm.start()
    try:
        if not vm.read_until(b"SILICONBSD_BRINGUP_READY", timeout=300):
            print("FAIL: bring-up init did not reach READY marker",
                  flush=True)
            rc = 1
        elif not vm.read_until(PROMPT_RE, timeout=60):
            print("FAIL: no rescue shell prompt after bring-up init",
                  flush=True)
            rc = 1
        else:
            for cmd in COMMANDS:
                try:
                    run_cmd(vm, cmd)
                except Exception as exc:  # noqa: BLE001
                    print(f"FAIL: command failed: {cmd}: {exc}", flush=True)
                    rc = 1
                    break
            if rc == 0:
                vm.drain(quiet=0.2)
                vm.sendline("poweroff")
                if not vm.wait_poweroff(timeout=60):
                    print("[warn] guest did not power off; stopping QEMU",
                          flush=True)
    finally:
        vm.stop()

    if rc == 0:
        rc = verify_log()
    sys.exit(rc)


if __name__ == "__main__":
    main()
