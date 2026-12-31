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

## Milestone 1 — Reproducible development environment (complete 2026-12-31)

- [x] Initialize Git, `.gitignore`, branding preserved.
- [x] Inspect host tools (`docs/RESEARCH.md` §2).
- [x] Obtain and checksum-verify official FreeBSD 15.2 arm64 VM image.
- [x] Boot official FreeBSD 15.2 ARM64 image under QEMU/HVF; capture serial log (`tests/logs/vm-boot-15.2-smoke.log`).
- [x] Serial console automation (`scripts/vm_serial.py`).
- [x] Enlarge VM disk, first-boot growfs verified (38 GB root).
- [x] Fetch official `src.txz` into VM, SHA-256 verified against release `MANIFEST`.
- [x] Build unmodified FreeBSD 15.2 ARM64 kernel (`make buildkernel KERNCONF=GENERIC`) — PASS `rc=0`, 386 s make time (clean disk 2026-12-30).
- [x] Build unmodified FreeBSD 15.2 ARM64 world (`make buildworld`) — PASS `rc=0`, 5527 s (~92 min).
- [x] Install built world/kernel into a VM image, reboot, capture serial log showing the locally built kernel (`uname -v`, kernel SHA-256 `402af02a…d50b3` matches `/usr/obj/.../kernel`; pkgbase override needed in disposable VM; see `docs/TESTING.md` T8).
- [x] Save build logs and artifact checksums under `tests/logs/` (complete huge logs archived under git-ignored `build/vm/raw-logs/` with summary/SHA-256 in `tests/logs/freebsd-15.2-build-logs-summary.txt`); documented in `docs/BUILDING.md`, `docs/TESTING.md`.
- [~] Build a clean "SiliconBSD bootable VM image" (qcow2 + raw) from the built world/kernel and boot it: build disk `build/vm/siliconbsd-build-15.2.qcow2` with installed built world/kernel boots cleanly (`vm-test-15.2.log`); still contains `/usr/src` + `/usr/obj`; minimal clean image and raw export pending.
- [ ] Evaluate Apple Virtualization.framework as an alternate backend (optional, QEMU/HVF already works).

Acceptance (Milestone 1): reproducible scripts exist; unmodified FreeBSD
ARM64 kernel and world build; bootable arm64 VM image exists; the VM boots
actual FreeBSD; serial console logged; procedures documented; Git contains
docs + infrastructure.

## Milestone 2 — Apple Silicon boot architecture (in progress)

- [x] Build m1n1 on the host (Homebrew LLVM, per m1n1 README) and record output (`tests/logs/host-boot-assets-build-2026-12-30.log`).
- [x] Build Asahi U-Boot (`apple_m1_defconfig`) in a FreeBSD arm64 VM (`scripts/uboot_vm_build.py`); PASS `rc=0` on 2026-12-31 with GNU ld (`aarch64-none-elf-binutils`), `u-boot-nodtb.bin`/`u-boot.bin` 698,072 bytes SHA-256 `70b1abfa…a2a9`, ARM64 Image `image_size=0x11c110 >= 0xaa6d8`. An earlier FreeBSD `ld.lld` link (695,136 bytes, `image_size=0x80000 < 0xa9b60`) was rejected because m1n1 `load_kernel()` asserts `size <= image_size` and `.bss` was misplaced at address 0; the script now enforces the header size check. Host macOS build remains impossible (Mach-O linker cannot link ELF host-tool `__start_*`/`__stop_*` symbols). Evidence: `tests/logs/uboot-vm-build-2026-12-31.log`, `uboot-build-2026-12-31.log`, `uboot-gnu-ld-inspect-2026-12-31.log`. **Compile/link only — not booted.**
- [x] Assemble `boot.bin` = `m1n1.bin` + sorted Apple DTBs + `u-boot-nodtb.bin.gz` with the real GNU-ld U-Boot artifact (`scripts/build-boot-bin.sh`); 9,604,294 bytes SHA-256 `8696e451…2e09`; payload structure validated on host (`tests/logs/boot-bin-assembly-2026-12-31.log`, manifest `boot-bin-manifest-2026-12-31.txt`). Added `scripts/validate-boot-artifacts.py` / `make check-boot`: emulates m1n1 payload scanning + `apple,j313` DTB selection, gzip U-Boot + ARM64 Image `image_size` assertion, GPT/CRC/FAT32/`loader.conf`/m1n1 payload checks on both ESP images (`tests/logs/boot-chain-static-2026-12-31.log`, T17). **Not installed or booted.**
- [~] Generate a FreeBSD-specific DT from Asahi DTS with required properties verified; `scripts/build-dtb.sh` builds `t8103-j313.dtb` from Asahi and FreeBSD DTS sources and checks `/chosen/stdout-path` + simple-framebuffer compatibility (`tests/logs/host-boot-assets-build-2026-12-30.log`); `scripts/build-dtb-all.sh` builds 51 Apple Mac DTBs (`t6*`, `t81*`) into `build/dt/apple/`. Added `scripts/check-apple-dtb.sh` / `make check-dtb` (preflight pass on preboot DTB, synthetic ready pass, negative test for U-Boot `stdout-path=/chosen/framebuffer` rewrite; `tests/logs/apple-dtb-preflight-2026-12-31.log`); `make check-boot` independently confirms the `apple,j313` DTB embedded in `boot.bin` matches `t8103-j313.dtb`. Remaining: capture/validate the actual post-m1n1/U-Boot DT (needs boot) and wire any required loader fixups; no hardware validation yet.
- [x] Validate FreeBSD `loader.efi` + kernel boot with a QEMU `virt` DT (FDT attach path): `make vm-fdt` (`scripts/vm_fdt_test.py`) boots with QEMU-generated DTB + `acpi=off`; loader prints `Using DTB provided by EFI`, kernel attaches `ofwbus0`, `simplebus0`, GICv3, PL011 `uart0`, generic timer and OFW PCI (`pci0: <OFW PCI bus>`), `acpi_count=0`. Evidence: `tests/logs/vm-fdt-15.2.log`. This validates the FreeBSD FDT plumbing on virtual hardware only, with a QEMU DTB, not an Apple DT.
- [~] Document FreeBSD kernel handoff (UEFI config table / `fdt` loader commands) and DT handoff from U-Boot. QEMU validation established: `-dtb` alone with ACPI enabled still boots FreeBSD via ACPI (EDK2 does not expose the EFI FDT table to loader); `acpi=off` exposes FDT; loader passes `MODINFOMD_DTBP`; kernel chooses ACPI when both exist unless `kern.cfg.order="fdt"`. Source review added: m1n1 jumps to U-Boot at its own EL; U-Boot `ft_board_setup()` rewrites `/chosen/stdout-path` to `/chosen/framebuffer` when not at EL1; `apple_m1_defconfig` lacks `CONFIG_GENERATE_ACPI_TABLE`, so U-Boot `efi_install_fdt()` should install the m1n1-provided FDT in the EFI config table; m1n1 `dt_set_fb()` fills `/chosen/framebuffer` and `/reserved-memory/framebuffer@<base>`. Remaining: verify these on Apple hardware.
- [x] Validate FreeBSD console override for a non-serial `stdout-path` (`make vm-fdt-console`, `scripts/vm_fdt_console_test.py`): rewritten QEMU DTB (`/pl011@9000000` → `/pl031@9010000`) boots with `hw.fdt.console="/pl011@9000000"` in disposable `/boot/loader.conf` (PL011 console restored, `kenv` set, `acpi_count=0`); without the override the kernel emits no serial banner. QEMU `virt` only; `tests/logs/vm-fdt-console-15.2.log`, `vm-fdt-console-negative-15.2.log`.
- [x] Build and validate a RAM-root ESP bring-up image in QEMU `virt` FDT-only mode: `scripts/build_native_image.py` builds a 32 MiB UFS2 `root.img` with static bring-up init + `/rescue/sh`, a host-built GPT/FAT32 ESP with `loader.efi`, locally built kernel and Lua loader support; `make vm-bringup` boots it with `acpi=off` and verifies `ofwbus0`, PL011 console, `md0` preloaded root, read-only `/dev/md0`, init banner, rescue shell and clean poweroff (`tests/logs/vm-bringup-15.2.log`, `tests/logs/native-bringup-manifest.txt`). Apple `j313` variant with `hw.fdt.console="/soc/serial@235200000"` and `/m1n1/boot.bin` is built host-side only; **not booted or installed**.
- [~] Prepare a recovery plan and native test image; request explicit user approval before any physical boot change. RAM-root test image is built and QEMU-validated; recovery plan, serial-capture plan and user approval are still pending.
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

- [x] Validate FreeBSD `vt_simplefb` with a synthetic `/chosen/framebuffer` + reserved-memory `no-map` DT in QEMU `virt` (`make vm-simplefb`, `tests/logs/vm-simplefb-15.2.log`; synthetic QEMU DT only, T16).
- [ ] `simple-framebuffer` handoff from m1n1/U-Boot to FreeBSD `vt(4)`/`simplefb` on Apple hardware (needs physical boot approval).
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
