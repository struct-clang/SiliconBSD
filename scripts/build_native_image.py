#!/usr/bin/env python3
"""Build the SiliconBSD native bring-up ESP images (host-side only).

Produces reproducible, host-side test artifacts under build/native-bringup/:

  root.img        tiny FreeBSD UFS2 root filesystem (static bring-up init +
                  /rescue/rescue and selected applets); git-ignored
  kernel          locally built FreeBSD 15.2 arm64 GENERIC kernel
  loader.efi      FreeBSD EFI loader (matching FreeBSD 15.2 arm64)
  loader-support/ /boot/lua/*.lua + /boot/defaults/loader.conf from the
                  official FreeBSD 15.2 arm64 VM image
  esp-qemu-virt.img   128 MiB GPT disk with one ESP, configured for QEMU
                      virt (hw.fdt.console="/pl011@9000000")
  esp-apple-j313.img  128 MiB GPT disk with one ESP, configured for the
                      MacBook Air M1 boot layout (m1n1/boot.bin included;
                      hw.fdt.console="/soc/serial@235200000")

Neither image is installed anywhere.  Nothing touches a physical ESP, disk,
NVRAM, startup setting or boot container.  The Apple variant is only a
host-side artifact prepared for a later, explicitly approved experiment.

Workflow:
  1. Boot the official FreeBSD 15.2 arm64 base VM read-only (QEMU -snapshot),
     upload boot/freebsd/bringup/{init.c,build-rootfs.sh} over the host HTTP
     server, compile the static init and create root.img with makefs(8),
     download root.img and the /boot/lua + /boot/defaults support files.
  2. Boot the build VM read-only, download /boot/kernel/kernel (the locally
     built kernel) and /boot/loader.efi, and verify their SHA-256 values.
  3. Create GPT + FAT32 ESP images with mtools(1) and a Python GPT writer.

Usage:
  python3 scripts/build_native_image.py [--force]
"""
import argparse
import hashlib
import os
import re
import shutil
import struct
import subprocess
import sys
import tarfile
import threading
import time
import uuid
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
sys.path.insert(0, HERE)

from vm_serial import QemuVM  # noqa: E402

BASE_DISK = os.path.join(PROJECT, "build/vm/freebsd-15.2-base.qcow2")
BUILD_DISK = os.path.join(PROJECT, "build/vm/siliconbsd-build-15.2.qcow2")
OUT_DIR = os.path.join(PROJECT, "build/native-bringup")
BRINGUP_DIR = os.path.join(PROJECT, "boot/freebsd/bringup")
MANIFEST_OUT = os.path.join(PROJECT, "tests/logs/native-bringup-manifest.txt")
BOOT_BIN = os.path.join(PROJECT, "build/boot-assets/boot.bin")
KERNEL_SHA_EXPECTED = (
    "402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3"
)

HTTP_PORT = 8101
UPLOAD_PORT = 8098

ESP_SIZE = 128 * 1024 * 1024
SECTOR = 512
TOTAL_LBA = ESP_SIZE // SECTOR
PART_START_LBA = 2048
PART_END_LBA = TOTAL_LBA - 34
PART_LEN_LBA = PART_END_LBA - PART_START_LBA + 1

LOADER_CONF_QEMU = """\
# SiliconBSD native bring-up image -- QEMU virt test variant.
autoboot_delay="0"
kern.cfg.order="fdt"
hw.fdt.console="/pl011@9000000"
mdroot_load="YES"
mdroot_type="md_image"
mdroot_name="/boot/root.img"
vfs.root.mountfrom="ufs:/dev/md0"
"""
LOADER_CONF_APPLE = """\
# SiliconBSD native bring-up image -- MacBook Air M1 (j313) variant.
# Host-side artifact only; not installed to any physical ESP.
autoboot_delay="0"
kern.cfg.order="fdt"
hw.fdt.console="/soc/serial@235200000"
mdroot_load="YES"
mdroot_type="md_image"
mdroot_name="/boot/root.img"
vfs.root.mountfrom="ufs:/dev/md0"
"""


class HostFileServer(threading.Thread):
    """Tiny read-only HTTP server for guest fetch(1)."""

    def __init__(self, directory, port):
        super().__init__(daemon=True)
        self.directory = directory
        self.port = port
        self.httpd = None
        self.ready = threading.Event()

    def run(self):
        import functools
        import http.server
        import socketserver

        class Handler(http.server.SimpleHTTPRequestHandler):
            def log_message(self, fmt, *args):
                pass

        handler = functools.partial(Handler, directory=self.directory)
        socketserver.TCPServer.allow_reuse_address = True
        self.httpd = socketserver.ThreadingTCPServer(
            ("127.0.0.1", self.port), handler)
        self.httpd.daemon_threads = True
        self.ready.set()
        self.httpd.serve_forever()

    def stop(self):
        if self.httpd is not None:
            self.httpd.shutdown()
            self.httpd.server_close()


class UploadServer(threading.Thread):
    """Tiny TCP sink: guest sends 'FILE <name>\\n' then raw bytes."""

    def __init__(self, dest_dir, port):
        super().__init__(daemon=True)
        self.dest_dir = dest_dir
        self.port = port
        import socket

        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", port))
        self.sock.listen(8)
        self.sock.settimeout(0.5)
        self.stop_evt = threading.Event()
        self.received = []
        os.makedirs(dest_dir, exist_ok=True)

    def run(self):
        while not self.stop_evt.is_set():
            try:
                conn, _ = self.sock.accept()
            except Exception:
                continue
            with conn:
                data = bytearray()
                while True:
                    chunk = conn.recv(65536)
                    if not chunk:
                        break
                    data += chunk
                nl = data.find(b"\n")
                if nl == -1:
                    continue
                header = bytes(data[:nl]).decode("utf-8", "replace")
                body = bytes(data[nl + 1:])
                if header.startswith("FILE "):
                    name = os.path.basename(header[5:].strip())
                    path = os.path.join(self.dest_dir, name)
                    with open(path, "wb") as f:
                        f.write(body)
                    self.received.append((name, len(body)))
                    print(f"[upload] {name}: {len(body)} bytes", flush=True)

    def stop(self):
        self.stop_evt.set()
        try:
            self.sock.close()
        except OSError:
            pass


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def login(vm, timeout=300):
    if not vm.read_until(b"login:", timeout=timeout):
        raise RuntimeError("VM did not reach login prompt")
    vm.sendline("root")
    prompt = re.compile(rb"root@[^\n]*# ")
    m = vm.read_until([b"Password:", prompt], timeout=30)
    if m == b"Password:":
        vm.sendline("root")
        if not vm.read_until(prompt, timeout=30):
            raise RuntimeError("no root prompt after password")
    elif m is None:
        raise RuntimeError("no root prompt after login")


def guest_cmd(vm, cmd, timeout=180):
    out = vm.command(cmd, timeout=timeout)
    if out is None:
        raise RuntimeError(f"guest command timed out: {cmd}")
    return out.decode("utf-8", "replace")


def guest_upload(vm, remote, local_name, timeout=600):
    print(f"[guest] upload {remote} -> {local_name}", flush=True)
    out = guest_cmd(
        vm,
        f"(printf 'FILE {local_name}\\n'; cat {remote}) | "
        f"nc -N 10.0.2.2 {UPLOAD_PORT}",
        timeout=timeout,
    )
    if out.strip():
        print(out.rstrip(), flush=True)


def wait_for_upload(uploads, name, timeout=30):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if any(n == name for n, _ in uploads.received):
            return
        time.sleep(0.2)
    raise RuntimeError(f"upload did not complete: {name}")


def build_rootfs(args):
    print("== step: root.img in FreeBSD base VM ==", flush=True)
    http = HostFileServer(BRINGUP_DIR, HTTP_PORT)
    http.start()
    http.ready.wait(5)
    uploads = UploadServer(OUT_DIR, UPLOAD_PORT)
    uploads.start()
    log = os.path.join(OUT_DIR, "build-rootfs-vm.log")
    vm = QemuVM(disk=args.base_disk, log_path=log, mem="2048", cpus=2,
                snapshot=True)
    try:
        vm.start()
        login(vm)
        guest_cmd(
            vm,
            f"fetch -q -o /tmp/bringup-init.c "
            f"http://10.0.2.2:{HTTP_PORT}/init.c && "
            f"fetch -q -o /tmp/build-rootfs.sh "
            f"http://10.0.2.2:{HTTP_PORT}/build-rootfs.sh && "
            f"ls -l /tmp/bringup-init.c /tmp/build-rootfs.sh",
        )
        out = guest_cmd(
            vm,
            "(sh /tmp/build-rootfs.sh /tmp/bringup-init.c /tmp/root.img; "
            "echo ROOTFS_RC=$?)",
            timeout=240,
        )
        print(out.rstrip(), flush=True)
        if "ROOTFS_RC=0" not in out:
            raise RuntimeError("root.img build failed in VM")
        sha_out = guest_cmd(vm, "sha256 /tmp/root.img")
        m = re.search(r"([0-9a-f]{64})", sha_out)
        if not m:
            raise RuntimeError(f"could not parse root.img sha256: {sha_out!r}")
        guest_sha = m.group(1)
        guest_upload(vm, "/tmp/root.img", "root.img")
        local_root = os.path.join(OUT_DIR, "root.img")
        wait_for_upload(uploads, "root.img", 30)
        local_sha = sha256_file(local_root)
        if local_sha != guest_sha:
            raise RuntimeError(
                f"root.img sha mismatch: guest={guest_sha} local={local_sha}")
        print(f"[root.img] {os.path.getsize(local_root)} bytes "
              f"sha256={local_sha}", flush=True)

        # Small loader support files (Lua loader + defaults) live on the UFS
        # root in a normal FreeBSD install; an ESP-only RAM-root boot needs
        # them on the ESP next to /boot/kernel/kernel.
        guest_cmd(
            vm,
            "tar -cf /tmp/loader-support.tar -C /boot defaults/loader.conf "
            "lua && ls -l /tmp/loader-support.tar",
        )
        guest_upload(vm, "/tmp/loader-support.tar", "loader-support.tar")
        tar_path = os.path.join(OUT_DIR, "loader-support.tar")
        wait_for_upload(uploads, "loader-support.tar", 30)
        support_dir = os.path.join(OUT_DIR, "loader-support")
        if os.path.exists(support_dir):
            shutil.rmtree(support_dir)
        os.makedirs(support_dir)
        with tarfile.open(tar_path, "r") as tf:
            tf.extractall(support_dir)
        print(f"[loader-support] extracted to {support_dir}", flush=True)
        guest_cmd(vm, "uname -a")
        if not vm.poweroff(timeout=120):
            raise RuntimeError("base VM did not power off cleanly")
    finally:
        vm.stop()
        uploads.stop()
        http.stop()


def fetch_kernel_loader(args):
    print("== step: kernel + loader.efi from build VM ==", flush=True)
    disk = args.kernel_disk if os.path.exists(args.kernel_disk) else args.base_disk
    print(f"[kernel] source disk: {disk}", flush=True)
    uploads = UploadServer(OUT_DIR, UPLOAD_PORT)
    uploads.start()
    log = os.path.join(OUT_DIR, "fetch-kernel-vm.log")
    vm = QemuVM(disk=disk, log_path=log, mem="2048", cpus=2, snapshot=True)
    try:
        vm.start()
        login(vm)
        out = guest_cmd(vm, "sha256 /boot/kernel/kernel /boot/loader.efi")
        print(out.rstrip(), flush=True)
        shas = re.findall(r"([0-9a-f]{64})", out)
        if len(shas) < 2:
            raise RuntimeError(f"could not parse guest sha256 output: {out!r}")
        kernel_sha_guest, loader_sha_guest = shas[0], shas[1]
        guest_upload(vm, "/boot/kernel/kernel", "kernel")
        guest_upload(vm, "/boot/loader.efi", "loader.efi")
        local_kernel = os.path.join(OUT_DIR, "kernel")
        local_loader = os.path.join(OUT_DIR, "loader.efi")
        wait_for_upload(uploads, "kernel", 60)
        wait_for_upload(uploads, "loader.efi", 30)
        if sha256_file(local_kernel) != kernel_sha_guest:
            raise RuntimeError("kernel sha mismatch after upload")
        if sha256_file(local_loader) != loader_sha_guest:
            raise RuntimeError("loader.efi sha mismatch after upload")
        if kernel_sha_guest != KERNEL_SHA_EXPECTED:
            print(f"[kernel] WARNING: kernel sha {kernel_sha_guest} differs "
                  f"from Milestone 1 built kernel {KERNEL_SHA_EXPECTED}",
                  flush=True)
        else:
            print(f"[kernel] matches Milestone 1 built kernel "
                  f"{KERNEL_SHA_EXPECTED}", flush=True)
        print(f"[loader.efi] {os.path.getsize(local_loader)} bytes "
              f"sha256={loader_sha_guest}", flush=True)
        if not vm.poweroff(timeout=120):
            raise RuntimeError("kernel VM did not power off cleanly")
    finally:
        vm.stop()
        uploads.stop()


def mcopy_cmd(img, src, dst, timeout=120):
    subprocess.run(
        ["mcopy", "-o", "-i", f"{img}@@{PART_START_LBA * SECTOR}",
         src, dst],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
        timeout=timeout,
    )


def mmd_cmd(img, path):
    subprocess.run(
        ["mmd", "-i", f"{img}@@{PART_START_LBA * SECTOR}", path],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )


def gpt_entry_bytes(type_guid, unique_guid, first_lba, last_lba, name):
    name_utf16 = name.encode("utf-16-le")
    if len(name_utf16) > 72:
        name_utf16 = name_utf16[:72]
    name_field = name_utf16 + b"\x00" * (72 - len(name_utf16))
    return struct.pack(
        "<16s16sQQQ72s",
        uuid.UUID(type_guid).bytes_le,
        uuid.UUID(unique_guid).bytes_le,
        first_lba,
        last_lba,
        0,
        name_field,
    )


def gpt_header(current_lba, backup_lba, entry_lba, entries_crc,
               disk_guid, first_usable, last_usable):
    hdr = bytearray(struct.pack(
        "<8sIIIIQQQQ16sQIII",
        b"EFI PART",
        0x00010000,
        92,
        0,
        0,
        current_lba,
        backup_lba,
        first_usable,
        last_usable,
        uuid.UUID(disk_guid).bytes_le,
        entry_lba,
        128,
        128,
        entries_crc,
    ))
    assert len(hdr) == 92
    crc = zlib.crc32(hdr) & 0xFFFFFFFF
    struct.pack_into("<I", hdr, 16, crc)
    return bytes(hdr)


def write_gpt(img_path, disk_guid, part_guid):
    total_lba = TOTAL_LBA
    entries = bytearray(128 * 128)
    entry = gpt_entry_bytes(
        "C12A7328-F81F-11D2-BA4B-00A0C93EC93B",
        part_guid,
        PART_START_LBA,
        PART_END_LBA,
        "EFI System Partition",
    )
    entries[:len(entry)] = entry
    entries_crc = zlib.crc32(entries) & 0xFFFFFFFF

    mbr = bytearray(512)
    # One protective GPT partition entry (type 0xEE), covering LBA 1..end.
    mbr[446] = 0x00
    mbr[447:450] = b"\x00\x02\x00"      # CHS start
    mbr[450] = 0xEE
    mbr[451:454] = b"\xff\xff\xff"      # CHS end
    struct.pack_into("<I", mbr, 454, 1)
    struct.pack_into("<I", mbr, 458, min(total_lba - 1, 0xFFFFFFFF))
    mbr[510:512] = b"\x55\xaa"

    primary_hdr = gpt_header(1, total_lba - 1, 2, entries_crc, disk_guid,
                             34, total_lba - 34)
    backup_hdr = gpt_header(total_lba - 1, 1, total_lba - 33, entries_crc,
                            disk_guid, 34, total_lba - 34)

    with open(img_path, "r+b") as f:
        f.seek(0)
        f.write(mbr)
        f.seek(1 * SECTOR)
        f.write(primary_hdr)
        f.seek(2 * SECTOR)
        f.write(entries)
        f.seek((total_lba - 33) * SECTOR)
        f.write(entries)
        f.seek((total_lba - 1) * SECTOR)
        f.write(backup_hdr)

    # Self-check: signatures and CRCs read back from the image.
    data = open(img_path, "rb").read()
    assert data[510:512] == b"\x55\xaa"
    assert data[1 * SECTOR:1 * SECTOR + 8] == b"EFI PART"
    assert data[(total_lba - 1) * SECTOR:(total_lba - 1) * SECTOR + 8] == b"EFI PART"
    h = bytearray(data[1 * SECTOR:1 * SECTOR + 92])
    got = struct.unpack_from("<I", h, 16)[0]
    struct.pack_into("<I", h, 16, 0)
    assert (zlib.crc32(h) & 0xFFFFFFFF) == got, "primary GPT header CRC mismatch"
    ent = data[2 * SECTOR:2 * SECTOR + 128 * 128]
    assert (zlib.crc32(ent) & 0xFFFFFFFF) == entries_crc, "entry array CRC mismatch"
    assert struct.unpack_from("<Q", data, 2 * SECTOR + 32)[0] == PART_START_LBA
    assert struct.unpack_from("<Q", data, 2 * SECTOR + 40)[0] == PART_END_LBA


def build_esp(out_path, loader_conf, include_apple_payload):
    print(f"== step: assemble {os.path.basename(out_path)} ==", flush=True)
    if os.path.exists(out_path):
        os.remove(out_path)
    with open(out_path, "wb") as f:
        f.truncate(ESP_SIZE)

    fat_off = PART_START_LBA * SECTOR
    subprocess.run(
        ["mformat", "-i", f"{out_path}@@{fat_off}", "-F",
         "-v", "SILICONBSD", "-T", str(PART_LEN_LBA)],
        check=True, stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
    )
    for d in ["::/EFI", "::/EFI/BOOT", "::/boot", "::/boot/kernel",
              "::/boot/lua", "::/boot/defaults"]:
        mmd_cmd(out_path, d)

    mcopy_cmd(out_path, os.path.join(OUT_DIR, "loader.efi"),
              "::/EFI/BOOT/BOOTAA64.EFI")
    mcopy_cmd(out_path, os.path.join(OUT_DIR, "kernel"),
              "::/boot/kernel/kernel")
    mcopy_cmd(out_path, os.path.join(OUT_DIR, "root.img"),
              "::/boot/root.img")

    conf_path = os.path.join(OUT_DIR, "loader.conf.tmp")
    with open(conf_path, "w") as f:
        f.write(loader_conf)
    mcopy_cmd(out_path, conf_path, "::/boot/loader.conf")
    os.remove(conf_path)

    support = os.path.join(OUT_DIR, "loader-support")
    mcopy_cmd(out_path, os.path.join(support, "defaults/loader.conf"),
              "::/boot/defaults/loader.conf")
    lua_dir = os.path.join(support, "lua")
    for name in sorted(os.listdir(lua_dir)):
        if name.endswith(".lua"):
            mcopy_cmd(out_path, os.path.join(lua_dir, name),
                      f"::/boot/lua/{name}")

    if include_apple_payload:
        if not os.path.exists(BOOT_BIN):
            raise RuntimeError(
                f"missing {BOOT_BIN}; run scripts/build-boot-bin.sh first")
        mmd_cmd(out_path, "::/m1n1")
        mcopy_cmd(out_path, BOOT_BIN, "::/m1n1/boot.bin")

    # Deterministic UUIDs derived from the variant name.
    seed = hashlib.sha256(os.path.basename(out_path).encode()).hexdigest()
    disk_guid = str(uuid.UUID(seed[:32]))
    part_guid = str(uuid.UUID(seed[32:64]))
    write_gpt(out_path, disk_guid, part_guid)

    listing = subprocess.run(
        ["mdir", "-i", f"{out_path}@@{fat_off}", "-/", "::/"],
        check=True, capture_output=True, text=True,
    ).stdout
    print(listing, flush=True)
    with open(os.path.join(OUT_DIR,
                           os.path.basename(out_path) + ".tree.txt"), "w") as f:
        f.write(listing)
    return out_path


def write_manifest(images):
    lines = []
    lines.append("SiliconBSD native bring-up ESP image manifest")
    lines.append(f"generated_utc: "
                 f"{time.strftime('%Y-%m-%dT%H:%M:%SZ', time.gmtime())}")
    lines.append("")
    lines.append("contents:")
    for name in ("loader.efi", "kernel", "root.img"):
        p = os.path.join(OUT_DIR, name)
        lines.append(f"  {name}: {os.path.getsize(p)} bytes "
                     f"sha256={sha256_file(p)}")
    if os.path.exists(BOOT_BIN):
        lines.append(f"  m1n1/boot.bin (apple image only): "
                     f"{os.path.getsize(BOOT_BIN)} bytes "
                     f"sha256={sha256_file(BOOT_BIN)}")
    lines.append("")
    lines.append("images (host-side artifacts, git-ignored; never installed):")
    for label, path in images:
        lines.append(f"  {label}: {os.path.basename(path)} "
                     f"{os.path.getsize(path)} bytes "
                     f"sha256={sha256_file(path)}")
    lines.append("")
    lines.append("layout (both images):")
    lines.append("  GPT disk 128 MiB, 512-byte sectors, one EFI System Partition")
    lines.append(f"  ESP LBA {PART_START_LBA}..{PART_END_LBA}, FAT32")
    lines.append("  /EFI/BOOT/BOOTAA64.EFI   FreeBSD loader.efi")
    lines.append("  /boot/kernel/kernel      FreeBSD 15.2 arm64 kernel")
    lines.append("  /boot/root.img           UFS2 RAM root (md_image)")
    lines.append("  /boot/loader.conf        loader settings")
    lines.append("  /boot/defaults/loader.conf")
    lines.append("  /boot/lua/*.lua          FreeBSD Lua loader scripts")
    lines.append("  /m1n1/boot.bin           Apple variant only")
    lines.append("")
    lines.append("Apple variant is a host-side artifact only; not booted or")
    lines.append("installed. Physical boot requires explicit user approval.")
    text = "\n".join(lines) + "\n"
    with open(os.path.join(OUT_DIR, "manifest.txt"), "w") as f:
        f.write(text)
    with open(MANIFEST_OUT, "w") as f:
        f.write(text)
    print(f"[manifest] wrote {MANIFEST_OUT}", flush=True)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--base-disk", default=BASE_DISK)
    ap.add_argument("--kernel-disk", default=BUILD_DISK)
    ap.add_argument("--force", action="store_true",
                    help="rebuild even if artifacts exist")
    args = ap.parse_args()

    os.makedirs(OUT_DIR, exist_ok=True)
    os.makedirs(os.path.dirname(MANIFEST_OUT), exist_ok=True)

    build_rootfs(args)
    fetch_kernel_loader(args)

    qemu_img = build_esp(
        os.path.join(OUT_DIR, "esp-qemu-virt.img"),
        LOADER_CONF_QEMU, include_apple_payload=False)
    apple_img = build_esp(
        os.path.join(OUT_DIR, "esp-apple-j313.img"),
        LOADER_CONF_APPLE, include_apple_payload=True)
    write_manifest([("qemu-virt", qemu_img), ("apple-j313", apple_img)])
    print("OK: host-side ESP images built under", OUT_DIR, flush=True)
    print("NOTE: not installed to any ESP/disk; Apple image not booted.",
          flush=True)


if __name__ == "__main__":
    main()
