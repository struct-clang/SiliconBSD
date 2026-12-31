# boot/ — boot chain and bring-up image

Contents:

* `freebsd/bringup/init.c` — static PID 1 for the RAM-root bring-up image
  (mounts `devfs`, opens `/dev/console`, prints identity banner, runs
  `/rescue/sh` in a loop, handles shutdown signals).
* `freebsd/bringup/build-rootfs.sh` — run inside a FreeBSD arm64 VM to
  compile the static init, collect `/rescue/rescue` applet symlinks and
  create the 32 MiB UFS2 `root.img` with `makefs(8)`.
* Host-side ESP assembly is in `scripts/build_native_image.py`
  (`make native-image`), producing `build/native-bringup/esp-qemu-virt.img`
  and `esp-apple-j313.img` (the latter includes `/m1n1/boot.bin`). Both are
  git-ignored, not installed anywhere, and only the QEMU variant has been
  booted (`make vm-bringup`, QEMU `virt` FDT only).

Planned / future contents:

* `m1n1/` — build glue/config for the m1n1 payload (AsahiLinux/m1n1,
  GPL-2.0-or-later; separate boot-stage program, not linked into FreeBSD).
* `u-boot/` — build glue for Asahi U-Boot (`apple_m1_defconfig`, UEFI).
* `freebsd/` — additional `loader.efi` configuration/fixups and assembly
  of the EFI System Partition tree.

Target chain: iBoot → m1n1 → U-Boot (UEFI, FDT) → `\EFI\BOOT\BOOTAA64.EFI`
(FreeBSD `loader.efi`) → FreeBSD arm64 kernel → RAM-root `md(4)` (bring-up)
or installed root filesystem (future).

Status: bring-up RAM-root image QEMU-validated; m1n1/U-Boot chain and Apple
ESP variant not booted. Nothing here modifies a Mac's boot container.
