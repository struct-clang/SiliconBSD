# SiliconBSD — Development Roadmap

Status key: `[x]` done and verified · `[~]` in progress · `[ ]` not started ·
`[!]` blocked · `[?]` needs user approval.

Milestones are sequential. Each item is only checked when there is evidence
in this repository (log, file, build output).

---

## Milestone 0 — Research (substantially complete)

- [x] Inspect FreeBSD ARM64 source (15.2 release tree in `Project/build/freebsd/release-15.2/usr/src`, audit in `docs/RESEARCH.md`, `docs/DRIVER_AUDIT.md`).
- [x] Inspect Asahi kernel, U-Boot, m1n1, docs checkout (revisions pinned in `docs/UPSTREAM.md`).
- [x] Study m1n1 (`src/smp.c`, `kboot.c`, `chainload.c`, `dcp*.c`), U-Boot (`arch/arm/mach-apple`, `configs/apple_m1_defconfig`).
- [x] Study M1 boot/hardware blocks via Asahi docs (`hw/cpu/smp.md`, `hw/soc/aic.md`, `platform/feature-support/m1.md`, `sw/u-boot.md`, ...).
- [x] Audit available drivers (FreeBSD vs Asahi, LinuxKPI gap, licensing).
- [x] Find existing FreeBSD Apple Silicon work (upstream commits/PRs, OpenBSD-derived drivers, `LinuxUser207/ProBSD` — scripts only).
- [x] Document licenses and provenance.
- [x] Create `docs/RESEARCH.md`, `docs/DRIVER_AUDIT.md`, `docs/ARCHITECTURE.md`, `docs/ROADMAP.md`, `docs/GPU_ROADMAP.md`.
- [ ] Secondary-source audit of OpenBSD `sys/arch/arm64/dev/apl*` and `freebsd-arm@` archives (open research task; not blocking M1).

## Milestone 1 — Reproducible development environment (in progress)

- [x] Initialize Git, `.gitignore`, branding preserved.
- [x] Inspect host tools (`docs/RESEARCH.md` §2).
- [x] Obtain and checksum-verify official FreeBSD 15.2 arm64 VM image.
- [x] Boot official FreeBSD 15.2 ARM64 image under QEMU/HVF; capture serial log (`tests/logs/vm-boot-15.2-smoke.log`).
- [x] Serial console automation (`scripts/vm_serial.py`).
- [x] Enlarge VM disk, first-boot growfs verified (38 GB root).
- [x] Fetch official `src.txz` into VM, SHA-256 verified against release `MANIFEST`.
- [ ] Build unmodified FreeBSD 15.2 ARM64 kernel (`make buildkernel KERNCONF=GENERIC`) — running.
- [ ] Build unmodified FreeBSD 15.2 ARM64 world (`make buildworld`) — pending.
- [ ] Install built world/kernel into a VM image, reboot, capture serial log showing the locally built `uname -v`.
- [ ] Save build logs and artifact checksums under `tests/logs/`; document in `docs/BUILDING.md`, `docs/TESTING.md`.
- [ ] Build a clean "SiliconBSD bootable VM image" (qcow2 + raw) from the built world/kernel and boot it (no installer prompt needed beyond login).
- [ ] Evaluate Apple Virtualization.framework as an alternate backend (optional, QEMU/HVF already works).

Acceptance (Milestone 1): reproducible scripts exist; unmodified FreeBSD
ARM64 kernel and world build; bootable arm64 VM image exists; the VM boots
actual FreeBSD; serial console logged; procedures documented; Git contains
docs + infrastructure.

## Milestone 2 — Apple Silicon boot architecture (not started)

- [ ] Build m1n1 on the host (Homebrew LLVM, per m1n1 README) and record output.
- [ ] Build Asahi U-Boot (`apple_m1_defconfig`) on the host/in a Linux container or FreeBSD VM; record output.
- [ ] Assemble `boot.bin` = `m1n1.bin` + Apple DTBs + `u-boot-nodtb.bin.gz` (reproducible script).
- [ ] Generate a FreeBSD-specific DT from Asahi DTS with required properties verified (`/chosen/stdout-path`, `cpu-release-addr`, reserved-memory, `simple-framebuffer`).
- [ ] Validate FreeBSD `loader.efi` + kernel boot with a QEMU `virt` DT (FDT attach path) — proves the FreeBSD FDT plumbing on virtual hardware.
- [ ] Document FreeBSD kernel handoff (UEFI config table / `fdt` loader commands) and DT handoff from U-Boot.
- [ ] Prepare a recovery plan and native test image; request explicit user approval before any physical boot change.
- [?] First physical boot of unmodified FreeBSD ARM64 kernel on MacBook Air M1 (requires user approval; not before all above).

## Milestone 3 — Basic platform support (not started)

- [ ] Native RTKit + SART + ASC mailbox core (`apple,asc-mailbox`, `apple,sart`).
- [ ] Native PMGR power-domain driver (needed by PCIe/USB/DCP/ANS).
- [ ] Native DART driver (bypass first, then page tables).
- [ ] Native Apple PCIe host driver (`apple,pcie`) exposing ECAM + MSI.
- [ ] Native ANS2 storage driver (`apple,t8103-nvme-ans2`) read path in isolated VM test, then hardware read-only.
- [ ] Native DWC3 glue (`apple,t8103-dwc3`) + ATC PHY for USB3 on Type-C ports; external USB keyboard/storage.
- [ ] Native SMC driver (`apple,smc`): poweroff/reboot, RTC.
- [ ] Keep all patches rebased on 15.2-RELEASE, stable/15, 14.5-RELEASE where applicable.

## Milestone 4 — Text console (not started)

- [ ] `simple-framebuffer` handoff from m1n1/U-Boot to FreeBSD `vt(4)`/`simplefb`; test `simplefb` with synthetic DT in QEMU.
- [ ] CPU-rendered TTY on the internal display.
- [ ] Serial console fallback documented.
- [ ] Internal keyboard (SPI + SPI-HID → `hidbus`/`hkbd`).
- [ ] Basic trackpad (SPI-HID → `hmt` or minimal pointer driver).

## Milestone 5 — Connectivity (not started)

- [ ] USB4/Thunderbolt (blocked: no FreeBSD USB4 subsystem; high effort).
- [ ] Wi-Fi (Broadcom via LinuxKPI, needs PCIe; optional for Base).
- [ ] Bluetooth (future).
- [ ] External storage over USB/Thunderbolt/NVMe.

## Milestone 6 — SiliconBSD Base (not started)

- [ ] Reproducible installation images (memstick/raw for USB/external disk; VM qcow2 for testing).
- [ ] Text installer based on `bsdinstall`/SiliconBSD profile; partition selection only, never automatic whole-disk erase.
- [ ] Base package manifest (`installer/profiles/base.pkglist`), no desktop packages.
- [ ] Boot-chain installer for the EFI System Partition and m1n1/U-Boot assets (explicit confirmation, backup of existing `boot.bin`).
- [ ] First-boot configuration (hostname, SSH keys, root password), standard FreeBSD `rc.conf`/`sysrc`.
- [ ] Installation guide (`docs/INSTALLATION.md`) and hardware support matrix (`docs/HARDWARE_SUPPORT.md`).
- [ ] Update mechanism (FreeBSD `freebsd-update`/pkgbase + SiliconBSD kernel patches).

## Future — SiliconBSD Desktop (out of scope now)

KDE Plasma, SDDM, Wayland, XWayland, KDE applications, Mesa Asahi, AGX GPU
(see `docs/GPU_ROADMAP.md`). Built from the same kernel, drivers, boot
infrastructure and update mechanism via package profiles only.
