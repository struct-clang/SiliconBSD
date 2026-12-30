# boot/ — boot chain

Planned contents (Milestone 2, not built yet):

* `m1n1/` — build glue/config for the m1n1 payload (AsahiLinux/m1n1,
  GPL-2.0-or-later; separate boot-stage program, not linked into FreeBSD).
* `u-boot/` — build glue for Asahi U-Boot (`apple_m1_defconfig`, UEFI).
* `freebsd/` — `loader.efi` configuration (`loader.conf`, `fdt` commands if
  needed) and assembly of the EFI System Partition tree.

Target chain: iBoot → m1n1 → U-Boot (UEFI, FDT) → `\EFI\BOOT\BOOTAA64.EFI`
(FreeBSD `loader.efi`) → FreeBSD arm64 kernel.

Status: research/design only. Nothing here modifies a Mac's boot container.
