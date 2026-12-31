#!/usr/bin/env python3
"""Host-side static validation of SiliconBSD boot-chain artifacts.

This is an L1 (host-only) check.  It never touches an ESP, disk, NVRAM or
boot setting and it does not boot anything.  It emulates the parts of m1n1's
payload scanner that select the Apple DTB and load U-Boot, and checks both
host-built ESP images (GPT + FAT32 contents + loader.conf).

Checks performed:
  * boot.bin = m1n1.bin + sorted Apple DTBs + gzip(U-Boot)
  * the DTB selected by m1n1 for target-type J313 has root compatible
    "apple,j313" (and is build/dt/apple/t8103-j313.dtb of the Apple MacBook
    Air M1 2020 board)
  * the gzip stream decompresses to u-boot-nodtb.bin and the ARM64 Image
    header has magic "ARMd" at 0x38 and image_size >= decompressed size
    (m1n1 payload.c:load_kernel asserts size <= image_size)
  * each ESP image has a valid primary/backup GPT with one EFI System
    Partition; FAT32 files match the expected kernel, loader, RAM root and
    (Apple variant only) m1n1 boot.bin; loader.conf has the required keys
    and the variant-specific hw.fdt.console value
"""
import hashlib
import os
import re
import struct
import subprocess
import sys
import uuid
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
BUILD = os.path.join(PROJECT, "build")
BOOT_BIN = os.path.join(BUILD, "boot-assets", "boot.bin")
M1N1_BIN = os.path.join(BUILD, "boot-assets", "m1n1.bin")
UBOOT_NODTB = os.path.join(BUILD, "uboot-out", "u-boot-nodtb.bin")
DTB_DIR = os.path.join(BUILD, "dt", "apple")
BRINGUP = os.path.join(BUILD, "native-bringup")
MANIFEST = os.path.join(PROJECT, "tests", "logs", "native-bringup-manifest.txt")
ESP_IMAGES = {
    "qemu-virt": os.path.join(BRINGUP, "esp-qemu-virt.img"),
    "apple-j313": os.path.join(BRINGUP, "esp-apple-j313.img"),
}
ESP_SIZE = 128 * 1024 * 1024
SECTOR = 512
PART_START_LBA = 2048
PART_END_LBA = 262110
ESP_TYPE = uuid.UUID("C12A7328-F81F-11D2-BA4B-00A0C93EC93B")
TARGET = "J313"
EXPECT_COMPATIBLE = "apple," + TARGET.lower()
LOADER_KEY = {
    "qemu-virt": "/pl011@9000000",
    "apple-j313": "/soc/serial@235200000",
}
EXPECTED_CONF = {
    "autoboot_delay": "0",
    "kern.cfg.order": "fdt",
    "mdroot_load": "YES",
    "mdroot_type": "md_image",
    "mdroot_name": "/boot/root.img",
    "vfs.root.mountfrom": "ufs:/dev/md0",
}


def fail(msg):
    raise SystemExit(f"FAIL: {msg}")


def sha256_bytes(data):
    return hashlib.sha256(data).hexdigest()


def read_file(path):
    if not os.path.exists(path):
        fail(f"missing file: {path}")
    with open(path, "rb") as f:
        return f.read()


def fdt_root_props(data):
    """Return root-node properties of a flattened device tree blob."""
    if len(data) < 40:
        fail("FDT shorter than header")
    (magic, totalsize, off_struct, off_strings, _off_rsv, version,
     _last_comp, _boot_cpu, size_strings, size_struct) = struct.unpack_from(
        ">10I", data, 0)
    if magic != 0xD00DFEED:
        fail("FDT magic mismatch")
    if totalsize != len(data):
        fail(f"FDT totalsize {totalsize} != slice length {len(data)}")
    if version < 16:
        fail(f"unsupported FDT version {version}")
    strings = data[off_strings:off_strings + size_strings]
    struct_end = off_struct + size_struct
    pos = off_struct
    depth = 0
    props = {}
    while pos + 4 <= struct_end:
        token = struct.unpack_from(">I", data, pos)[0]
        pos += 4
        if token == 1:  # FDT_BEGIN_NODE
            depth += 1
            end = data.find(b"\x00", pos)
            if end < 0:
                fail("unterminated FDT node name")
            pos = (end + 1 + 3) & ~3
        elif token == 2:  # FDT_END_NODE
            depth -= 1
            if depth == 0:
                return props
        elif token == 3:  # FDT_PROP
            if pos + 8 > struct_end:
                fail("truncated FDT property header")
            plen, nameoff = struct.unpack_from(">II", data, pos)
            pos += 8
            name_end = strings.find(b"\x00", nameoff)
            if name_end < 0:
                fail("unterminated FDT property name")
            name = strings[nameoff:name_end].decode("ascii", "replace")
            value = data[pos:pos + plen]
            pos = (pos + plen + 3) & ~3
            if depth == 1:
                props[name] = value
        elif token == 4:  # FDT_NOP
            continue
        elif token == 5:  # FDT_END (only valid after root END_NODE)
            break
        else:
            fail(f"unknown FDT token 0x{token:x} at 0x{pos - 4:x}")
    fail("FDT ended without root node end")


def compatible_list(value):
    return [s.decode("ascii", "replace") for s in value.split(b"\x00") if s]


def validate_boot_bin():
    print("== boot.bin / m1n1 payload scanner emulation ==")
    data = read_file(BOOT_BIN)
    m1n1 = read_file(M1N1_BIN)
    uboot = read_file(UBOOT_NODTB)
    if data[:len(m1n1)] != m1n1:
        fail("boot.bin does not start with m1n1.bin")
    print(f"  boot.bin: {len(data)} bytes sha256={sha256_bytes(data)}")
    print(f"  m1n1 prefix: {len(m1n1)} bytes sha256={sha256_bytes(m1n1)}")
    off = len(m1n1)
    dtbs = []
    selected = None
    uboot_gz = None
    while off < len(data):
        sig = data[off:off + 4]
        if sig == b"\xd0\x0d\xfe\xed":
            if off + 8 > len(data):
                fail("truncated FDT header")
            size = struct.unpack_from(">I", data, off + 4)[0]
            raw = data[off:off + size]
            if len(raw) != size:
                fail(f"truncated FDT at 0x{off:x}")
            props = fdt_root_props(raw)
            comps = compatible_list(props.get("compatible", b""))
            model = props.get("model", b"").split(b"\x00")[0].decode(
                "ascii", "replace")
            dtbs.append((off, size, comps, model))
            if EXPECT_COMPATIBLE in comps:
                selected = (off, size, comps, model, sha256_bytes(raw))
            off += size
        elif sig[:2] == b"\x1f\x8b":
            if uboot_gz is not None:
                fail("multiple gzip payloads in boot.bin")
            uboot_gz = data[off:]
            break
        else:
            fail(f"unknown payload magic {sig.hex()} at 0x{off:x}")
    if not dtbs:
        fail("no FDT payloads found")
    if selected is None:
        fail(f"no DTB with root compatible {EXPECT_COMPATIBLE!r} for target {TARGET}")
    if uboot_gz is None:
        fail("no gzip U-Boot payload after DTBs")
    board_dtb = read_file(os.path.join(DTB_DIR, "t8103-j313.dtb"))
    if selected[1] != len(board_dtb) or selected[4] != sha256_bytes(board_dtb):
        fail("selected apple,j313 DTB does not match build/dt/apple/t8103-j313.dtb")
    print(f"  DTBs: {len(dtbs)}; selected for target {TARGET} "
          f"({EXPECT_COMPATIBLE}): offset=0x{selected[0]:x} "
          f"size={selected[1]} model={selected[3]!r}")
    print(f"  selected DTB sha256={selected[4]} (matches t8103-j313.dtb)")

    dec = zlib.decompressobj(16 + zlib.MAX_WBITS)
    raw_uboot = dec.decompress(uboot_gz)
    raw_uboot += dec.flush()
    if not dec.eof:
        fail("truncated gzip U-Boot payload")
    consumed = len(uboot_gz) - len(dec.unused_data)
    if consumed != len(uboot_gz):
        fail(f"trailing bytes after gzip U-Boot payload: "
             f"{len(uboot_gz) - consumed}")
    if raw_uboot != uboot:
        fail("decompressed U-Boot payload does not match u-boot-nodtb.bin")
    if len(raw_uboot) < 0x40:
        fail("U-Boot image shorter than ARM64 Image header")
    if raw_uboot[0x38:0x3c] != b"ARMd":
        fail("U-Boot ARM64 Image header magic missing at 0x38")
    image_size = struct.unpack_from("<Q", raw_uboot, 0x10)[0]
    if image_size < len(raw_uboot):
        fail(f"U-Boot image_size=0x{image_size:x} < size=0x{len(raw_uboot):x}; "
             "m1n1 load_kernel() would assert")
    print(f"  gzip U-Boot: {consumed} bytes -> {len(raw_uboot)} bytes "
          f"sha256={sha256_bytes(raw_uboot)}")
    print(f"  ARM64 Image header: magic=ARMd image_size=0x{image_size:x} "
          f">= decompressed size=0x{len(raw_uboot):x} (m1n1 assertion OK)")
    return {
        "boot.bin": sha256_bytes(data),
        "DTB count": len(dtbs),
        "selected DTB": "t8103-j313.dtb",
        "U-Boot image_size": f"0x{image_size:x}",
    }


def fat_offset(img):
    if os.path.getsize(img) != ESP_SIZE:
        fail(f"{img}: size {os.path.getsize(img)} != {ESP_SIZE}")
    with open(img, "rb") as f:
        data = f.read()
    if data[510:512] != b"\x55\xaa" or data[450] != 0xEE:
        fail(f"{img}: invalid protective MBR")
    hdr = data[SECTOR:SECTOR + 92]
    if hdr[:8] != b"EFI PART":
        fail(f"{img}: missing primary GPT header")
    hdr_size = struct.unpack_from("<I", hdr, 12)[0]
    hdr_crc = struct.unpack_from("<I", hdr, 16)[0]
    if hdr_size < 92:
        fail(f"{img}: bad GPT header size")
    check = bytearray(hdr[:hdr_size])
    struct.pack_into("<I", check, 16, 0)
    if (zlib.crc32(check) & 0xFFFFFFFF) != hdr_crc:
        fail(f"{img}: primary GPT header CRC mismatch")
    backup_lba = struct.unpack_from("<Q", hdr, 32)[0]
    if backup_lba != ESP_SIZE // SECTOR - 1:
        fail(f"{img}: unexpected backup GPT LBA {backup_lba}")
    if data[backup_lba * SECTOR:backup_lba * SECTOR + 8] != b"EFI PART":
        fail(f"{img}: missing backup GPT header")
    entry_lba = struct.unpack_from("<Q", hdr, 72)[0]
    num_entries = struct.unpack_from("<I", hdr, 80)[0]
    entry_size = struct.unpack_from("<I", hdr, 84)[0]
    entries_crc = struct.unpack_from("<I", hdr, 88)[0]
    entries = data[entry_lba * SECTOR:entry_lba * SECTOR + num_entries * entry_size]
    if (zlib.crc32(entries) & 0xFFFFFFFF) != entries_crc:
        fail(f"{img}: GPT entry array CRC mismatch")
    used = []
    for i in range(num_entries):
        e = entries[i * entry_size:(i + 1) * entry_size]
        if e[:16] == b"\x00" * 16:
            continue
        typ = uuid.UUID(bytes_le=e[:16])
        first = struct.unpack_from("<Q", e, 32)[0]
        last = struct.unpack_from("<Q", e, 40)[0]
        name = e[56:128].decode("utf-16-le", "replace").rstrip("\x00")
        used.append((typ, first, last, name))
    if len(used) != 1 or used[0][0] != ESP_TYPE:
        fail(f"{img}: expected one EFI System Partition entry, got {used}")
    first, last, name = used[0][1], used[0][2], used[0][3]
    if (first, last) != (PART_START_LBA, PART_END_LBA):
        fail(f"{img}: EFI partition LBA {first}..{last} unexpected")
    fat_off = first * SECTOR
    if data[fat_off + 510:fat_off + 512] != b"\x55\xaa":
        fail(f"{img}: FAT boot sector signature missing")
    if data[fat_off + 82:fat_off + 90] != b"FAT32   ":
        fail(f"{img}: not a FAT32 filesystem")
    return fat_off, name


def fat_read(img, fat_off, path):
    res = subprocess.run(
        ["mtype", "-i", f"{img}@@{fat_off}", path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    if res.returncode != 0:
        fail(f"{os.path.basename(img)}: cannot read {path}: "
             f"{res.stderr.decode('utf-8', 'replace').strip()}")
    return res.stdout


def fat_has(img, fat_off, path):
    res = subprocess.run(
        ["mdir", "-i", f"{img}@@{fat_off}", "-b", path],
        stdout=subprocess.PIPE, stderr=subprocess.PIPE,
    )
    return res.returncode == 0 and bool(res.stdout.strip())


def parse_conf(text):
    conf = {}
    for line in text.splitlines():
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        m = re.match(r'^([A-Za-z0-9_.]+)="(.*)"$', line)
        if m:
            conf[m.group(1)] = m.group(2)
    return conf


def validate_esp(name, img):
    print(f"== ESP image: {name} ({os.path.basename(img)}) ==")
    print(f"  image: {os.path.getsize(img)} bytes sha256={sha256_bytes(read_file(img))}")
    fat_off, part_name = fat_offset(img)
    print(f"  GPT: one EFI System Partition '{part_name}', "
          f"LBA {PART_START_LBA}..{PART_END_LBA}, FAT32 at byte 0x{fat_off:x}")

    expected = {
        "/EFI/BOOT/BOOTAA64.EFI": os.path.join(BRINGUP, "loader.efi"),
        "/boot/kernel/kernel": os.path.join(BRINGUP, "kernel"),
        "/boot/root.img": os.path.join(BRINGUP, "root.img"),
    }
    for guest_path, source in expected.items():
        raw = fat_read(img, fat_off, "::" + guest_path)
        src = read_file(source)
        if raw != src:
            fail(f"{name}: {guest_path} does not match {source}")
        print(f"  {guest_path}: {len(raw)} bytes sha256={sha256_bytes(raw)} "
              f"(matches {os.path.basename(source)})")

    conf_raw = fat_read(img, fat_off, "::/boot/loader.conf")
    conf = parse_conf(conf_raw.decode("utf-8", "replace"))
    for key, want in EXPECTED_CONF.items():
        if conf.get(key) != want:
            fail(f"{name}: loader.conf {key}={conf.get(key)!r}, expected {want!r}")
    if conf.get("hw.fdt.console") != LOADER_KEY[name]:
        fail(f"{name}: loader.conf hw.fdt.console={conf.get('hw.fdt.console')!r}, "
             f"expected {LOADER_KEY[name]!r}")
    print(f"  /boot/loader.conf: {len(conf_raw)} bytes; "
          f"hw.fdt.console={conf['hw.fdt.console']!r}, kern.cfg.order="
          f"{conf['kern.cfg.order']!r}, mdroot_type={conf['mdroot_type']!r}, "
          f"vfs.root.mountfrom={conf['vfs.root.mountfrom']!r}")

    defaults = fat_read(img, fat_off, "::/boot/defaults/loader.conf")
    if not defaults.strip():
        fail(f"{name}: empty /boot/defaults/loader.conf")
    lua_src = os.path.join(BRINGUP, "loader-support", "lua")
    lua_files = sorted(f for f in os.listdir(lua_src) if f.endswith(".lua"))
    for fn in lua_files:
        got = fat_read(img, fat_off, f"::/boot/lua/{fn}")
        if got != read_file(os.path.join(lua_src, fn)):
            fail(f"{name}: /boot/lua/{fn} mismatch")
    print(f"  /boot/defaults/loader.conf + {len(lua_files)} /boot/lua/*.lua "
          f"files match loader-support")

    boot_bin = read_file(BOOT_BIN)
    has_m1n1 = fat_has(img, fat_off, "::/m1n1/boot.bin")
    if name == "apple-j313":
        if not has_m1n1:
            fail("apple-j313: /m1n1/boot.bin missing")
        got = fat_read(img, fat_off, "::/m1n1/boot.bin")
        if got != boot_bin:
            fail("apple-j313: /m1n1/boot.bin does not match boot.bin")
        print(f"  /m1n1/boot.bin: {len(got)} bytes "
              f"sha256={sha256_bytes(got)} (matches boot.bin)")
    else:
        if has_m1n1:
            fail("qemu-virt: unexpected /m1n1/boot.bin present")
        print("  /m1n1/boot.bin: absent (expected for QEMU variant)")
    return {"image sha256": sha256_bytes(read_file(img)),
            "hw.fdt.console": conf["hw.fdt.console"]}


def validate_manifest(results):
    text = read_file(MANIFEST).decode("utf-8", "replace")
    for key, sub in (("qemu-virt", "esp-qemu-virt.img"),
                     ("apple-j313", "esp-apple-j313.img")):
        m = re.search(rf"^\s*{re.escape(key)}: {re.escape(sub)} \d+ bytes "
                      rf"sha256=([0-9a-f]{{64}})$", text, re.M)
        if not m:
            fail(f"manifest missing entry for {key}")
        if m.group(1) != results[key]["image sha256"]:
            fail(f"manifest sha256 for {key} does not match image")
    m = re.search(r"m1n1/boot\.bin \(apple image only\): \d+ bytes "
                  r"sha256=([0-9a-f]{64})", text)
    if not m or m.group(1) != results["boot.bin"]:
        fail("manifest boot.bin sha256 does not match boot.bin")
    print("== manifest consistency ==")
    print(f"  {MANIFEST}: image hashes and boot.bin hash match")


def main():
    boot = validate_boot_bin()
    results = {"boot.bin": boot["boot.bin"]}
    for name, img in ESP_IMAGES.items():
        results[name] = validate_esp(name, img)
    validate_manifest(results)
    print("PASS: static boot-chain validation (host-side only; nothing booted, "
          "no ESP/disk/NVRAM modified)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
