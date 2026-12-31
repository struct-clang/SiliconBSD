#!/usr/bin/env python3
"""Validate FreeBSD vt(4)/simplefb with a synthetic /chosen framebuffer DTB.

m1n1's kboot patches fill the Apple DTB's existing /chosen/framebuffer node
with reg/width/height/stride/format and remove status; FreeBSD's vt_simplefb
driver looks for an enabled direct /chosen child compatible with
"simple-framebuffer" and maps its reg region.  This test reproduces that
handoff shape on QEMU virt:

  1. Dump a QEMU virt DTB matching the VM topology.
  2. Add a synthetic /chosen/framebuffer@70000000 node (1280x800, stride
     5120, format x8r8g8b8, reg 0x70000000..0x70400000) and a matching
     /reserved-memory/framebuffer@70000000 no-map reservation so the kernel
     excludes the region from usable RAM.  /chosen gets #address-cells/#size-cells
     = 2 like the Apple DTBs.
  3. Boot the disposable FreeBSD 15.2 disk copy with -M virt,acpi=off -dtb
     <modified DTB> and verify dmesg attaches VT(simplefb) at 1280x800,
     ofwbus0 + PL011 console are present, no ACPI device is used, and a
     ttyv(4) device exists.

This is a QEMU virt test only with a synthetic DT, not the Apple display
path or m1n1's framebuffer; it proves FreeBSD's simplefb probe/init shape.

Usage: python3 scripts/vm_simplefb_test.py [--force-disk] [--mem 2048] [--cpus 2]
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

BASE_DISK = os.path.join(PROJECT, "build/vm/freebsd-15.2-base.qcow2")
WORK_DISK = os.path.join(PROJECT, "build/vm/simplefb-test-15.2.qcow2")
DTB_PATH = os.path.join(PROJECT, "build/vm/qemu-virt-simplefb-fdt.dtb")
DTS_PATH = os.path.join(PROJECT, "build/vm/qemu-virt-simplefb-test.dts")
FB_DTB = os.path.join(PROJECT, "build/vm/qemu-virt-simplefb-test.dtb")
PREP_LOG = os.path.join(PROJECT, "build/vm/simplefb-prep.log")
FINAL_LOG = os.path.join(PROJECT, "tests/logs/vm-simplefb-15.2.log")

FB_BASE = 0x70000000
FB_SIZE = 0x400000
FB_WIDTH = 1280
FB_HEIGHT = 800
FB_STRIDE = 5120
FB_FORMAT = "x8r8g8b8"
FB_NODE = f"framebuffer@{FB_BASE:x}"

LOADER_CONF_LINES = (
    "\n# SiliconBSD synthetic simple-framebuffer test (disposable VM disk)\n"
    'autoboot_delay="0"\n'
    'hw.fdt.console="/pl011@9000000"\n'
)

SERIAL_CMDS = [
    "uname -a",
    "dmesg | grep -E 'Using DTB|VT\\(|simplefb|ofwbus|uart0|"
    "real memory|avail memory'",
    "ls -l /dev/ttyv0 /dev/ttyv1 2>&1",
    "echo acpi_count=$(dmesg | grep -c 'acpi0:')",
]


def make_overlay(force=False):
    if force and os.path.exists(WORK_DISK):
        os.remove(WORK_DISK)
    if not os.path.exists(WORK_DISK):
        if not os.path.exists(BASE_DISK):
            raise SystemExit(f"missing base image: {BASE_DISK}")
        subprocess.run([
            "qemu-img", "create", "-f", "qcow2", "-F", "qcow2",
            "-b", BASE_DISK, WORK_DISK,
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
        "-netdev", "user,id=n0",
        "-device", "virtio-net-pci,netdev=n0",
        "-drive", f"if=virtio,format=qcow2,file={WORK_DISK}",
    ]
    subprocess.run(cmd, check=True, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE)
    if not os.path.exists(DTB_PATH):
        raise RuntimeError(f"QEMU did not create {DTB_PATH}")
    print(f"[dtb] {DTB_PATH} ({os.path.getsize(DTB_PATH)} bytes)", flush=True)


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
    vm = QemuVM(disk=WORK_DISK, log_path=PREP_LOG, mem=mem, cpus=cpus,
                snapshot=False)
    vm.start()
    try:
        login(vm, timeout=240)
        cmd = (
            "if [ ! -f /boot/loader.conf ] || "
            "! grep -q 'SiliconBSD synthetic simple-framebuffer test' "
            "/boot/loader.conf; then "
            f"printf '%s' '{LOADER_CONF_LINES}' >> /boot/loader.conf; fi; "
            "grep -A3 'SiliconBSD synthetic simple-framebuffer test' "
            "/boot/loader.conf"
        )
        out = vm.command(cmd, timeout=60)
        if out is None:
            raise RuntimeError("failed to update /boot/loader.conf")
        print("[prep] loader.conf test settings present", flush=True)
        if not vm.poweroff(timeout=120):
            raise RuntimeError("prep VM did not power off cleanly")
    finally:
        vm.stop()


def build_fb_dtb():
    dts = subprocess.check_output(
        ["dtc", "-I", "dtb", "-O", "dts", DTB_PATH],
        stderr=subprocess.DEVNULL,
    ).decode()
    chosen = "\tchosen {\n"
    i = dts.index(chosen)
    j = dts.index("\n\t};", i)
    fb_node = (
        f"\n\n\t\t{FB_NODE} {{\n"
        '\t\t\tcompatible = "apple,simple-framebuffer", '
        '"simple-framebuffer";\n'
        f"\t\t\treg = <0x00 0x{FB_BASE:x} 0x00 0x{FB_SIZE:x}>;\n"
        f"\t\t\twidth = <{FB_WIDTH}>;\n"
        f"\t\t\theight = <{FB_HEIGHT}>;\n"
        f"\t\t\tstride = <{FB_STRIDE}>;\n"
        f'\t\t\tformat = "{FB_FORMAT}";\n'
        "\t\t};"
    )
    dts = dts[:j] + fb_node + dts[j:]
    dts = (
        dts[:i + len(chosen)]
        + "\t\t#address-cells = <0x02>;\n"
        + "\t\t#size-cells = <0x02>;\n"
        + dts[i + len(chosen):]
    )
    reserved = (
        "\treserved-memory {\n"
        "\t\t#address-cells = <0x02>;\n"
        "\t\t#size-cells = <0x02>;\n"
        "\t\tranges;\n\n"
        f"\t\t{FB_NODE} {{\n"
        '\t\t\tcompatible = "framebuffer";\n'
        f"\t\t\treg = <0x00 0x{FB_BASE:x} 0x00 0x{FB_SIZE:x}>;\n"
        "\t\t\tno-map;\n"
        "\t\t};\n"
        "\t};\n\n"
    )
    dts = dts[:i] + reserved + dts[i:]
    with open(DTS_PATH, "w") as f:
        f.write(dts)
    subprocess.run(
        ["dtc", "-I", "dts", "-O", "dtb", "-o", FB_DTB, DTS_PATH],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )

    def get(node, prop, typ="s"):
        return subprocess.check_output(
            ["fdtget", "-t", typ, FB_DTB, node, prop]
        ).decode().strip()

    compat = get(f"/chosen/{FB_NODE}", "compatible")
    if "simple-framebuffer" not in compat:
        raise RuntimeError(f"unexpected framebuffer compatible: {compat!r}")
    if get(f"/chosen/{FB_NODE}", "format") != FB_FORMAT:
        raise RuntimeError("framebuffer format property mismatch")
    if int(get(f"/chosen/{FB_NODE}", "width", "x"), 16) != FB_WIDTH:
        raise RuntimeError("framebuffer width property mismatch")
    if int(get(f"/chosen/{FB_NODE}", "height", "x"), 16) != FB_HEIGHT:
        raise RuntimeError("framebuffer height property mismatch")
    if int(get(f"/chosen/{FB_NODE}", "stride", "x"), 16) != FB_STRIDE:
        raise RuntimeError("framebuffer stride property mismatch")
    if get(f"/reserved-memory/{FB_NODE}", "compatible") != "framebuffer":
        raise RuntimeError("reserved-memory compatible mismatch")
    print(
        f"[dtb] synthetic /chosen/{FB_NODE}: {FB_WIDTH}x{FB_HEIGHT} "
        f"stride={FB_STRIDE} format={FB_FORMAT} reg=0x{FB_BASE:x}+0x{FB_SIZE:x}",
        flush=True,
    )


def run_boot(mem, cpus):
    extra = ["-M", "virt,acpi=off", "-dtb", FB_DTB]
    vm = QemuVM(disk=WORK_DISK, log_path=FINAL_LOG, mem=mem, cpus=cpus,
                extra_args=extra, snapshot=True)
    vm.start()
    rc = 0
    try:
        login(vm, timeout=240)
        for cmd in SERIAL_CMDS:
            out = vm.command(cmd, timeout=120)
            if out is None:
                print(f"[simplefb] command timed out: {cmd}", flush=True)
                rc = 1
                break
            print(f">>> {cmd}", flush=True)
            print(out.decode("utf-8", "replace"), flush=True)
        if rc == 0:
            if not vm.poweroff(timeout=120):
                print("[simplefb] warning: guest did not power off cleanly",
                      flush=True)
    finally:
        vm.stop()
    return rc


def verify_log():
    data = open(FINAL_LOG, "rb").read()
    required = [
        b"Using DTB provided by EFI at",
        b"ofwbus0: <Open Firmware Device Tree>",
        b"uart0: <PrimeCell UART (PL011)>",
        b"VT(simplefb): resolution 1280x800",
        b"/dev/ttyv0",
        b"acpi_count=0",
    ]
    missing = [m for m in required if m not in data]
    if b"VT: init without driver." in data:
        missing.append(b"unexpected 'VT: init without driver.' line")
    if re.search(rb"(?m)^acpi0:", data):
        missing.append(b"unexpected acpi0: device line present")
    if missing:
        for m in missing:
            print(f"FAIL: missing/invalid marker: {m!r}", flush=True)
        return 1
    print(f"PASS: synthetic simplefb VT attach verified; log: {FINAL_LOG}",
          flush=True)
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--force-disk", action="store_true",
                    help="recreate the disposable overlay disk")
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="2")
    args = ap.parse_args()

    os.makedirs(os.path.dirname(DTB_PATH), exist_ok=True)
    make_overlay(args.force_disk)
    dump_dtb(args.mem, args.cpus)
    configure_loader_conf(args.mem, args.cpus)
    build_fb_dtb()
    rc = run_boot(args.mem, args.cpus)
    if rc == 0:
        rc = verify_log()
    sys.exit(rc)


if __name__ == "__main__":
    main()
