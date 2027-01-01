# SiliconBSD — Testing

Last updated: 2027-01-01.

## 1. Policy: evidence over claims

* Every status in `README.md` / `docs/HARDWARE_SUPPORT.md` must be backed by
  a log, build output or document in this repository.
* **VM results never imply hardware results.** QEMU `virt` is not an Apple
  Silicon machine: it does not have AIC, Apple UART, ANS2, DART, DCP, SMC,
  SPI keyboard/trackpad or AGX. A "Tested in VM" item says nothing about
  those blocks.
* **No physical-hardware testing without explicit user approval.** This
  repository does not modify the Mac's boot configuration, partitions, NVRAM
  or recovery state. See §6.
* A driver is not called "working" because it compiles; it can be described
  as "Compiles" until there is a passing test, and only as "Tested on
  physical hardware" / "Partially functional" / "Fully functional" when
  hardware logs exist.

## 2. Test levels

| Level | What | Runs on | Current use |
|---|---|---|---|
| L0 | Documented provenance, pinned commits, checksums | host | `docs/UPSTREAM.md`, `scripts/fetch-*.sh` |
| L1 | Host tool check, script syntax check, `make` targets | host | `scripts/bootstrap.sh`, `Makefile` |
| L2 | VM build tests (kernel, world, install) | QEMU/HVF VM | `scripts/freebsd_vm_build.py` |
| L3 | VM boot / runtime tests | QEMU/HVF VM | `scripts/vm_serial.py`, `make vm-smoke`, `make vm-test`, `make vm-fdt`, `make vm-fdt-console`, `make vm-bringup`, `make vm-simplefb`, `make vm-drivers`, `make vm-ans-unit` |
| L4 | Physical Apple Silicon tests | MacBook Air M1 | **none yet — requires user approval** |

## 3. Milestone 1 test matrix and results (runs 2026-12-28 and 2026-12-30)

All commands were run from `Project/`. Logs are under `tests/logs/`.

| ID | Test | Result | Evidence |
|---|---|---|---|
| T1 | Host tool inventory (M1, macOS 27.2.1, QEMU/HVF, EDK2, no bmake) | PASS | `docs/RESEARCH.md` §2 |
| T2 | Official FreeBSD 15.2-RELEASE arm64 VM image (UFS qcow2) boots under QEMU/HVF to login prompt | PASS | `tests/logs/vm-boot-15.2-smoke.log` |
| T3 | VM inspection: `uname -a`, `hw.model` (= QEMU `virt` MIDR 0x610f0000, not Apple hardware), `hw.ncpu`, available tools | PASS | `tests/logs/vm-inspect-15.2.log` |
| T4 | Enlarged 40 GiB build disk first boot: `growfs` to 38 GiB; guest→host HTTP (`10.0.2.2:8099`); guest HTTPS egress | PASS | `tests/logs/vm-build-resize-check.log` |
| T5 | Fetch official `src.txz` in guest, SHA-256 match against release `MANIFEST`, extract `/usr/src` | PASS | `tests/logs/vm-build-session.log` |
| T6 | `make -j4 buildkernel KERNCONF=GENERIC` (unmodified FreeBSD 15.2 arm64 source) | **PASS** run 1 (`rc=0`, ~432 s) and clean run 2026-12-30 (`rc=0`, make time 386 s / ~401 s wall, 50,042 log lines) | `tests/logs/freebsd-15.2-build-logs-summary.txt` (complete log archived in `build/vm/raw-logs/`) |
| T7 | `make -j4 buildworld` (unmodified FreeBSD 15.2 arm64 source), clean `/usr/obj` | **PASS** (`rc=0`, make time 5527 s ≈ 92 min, 293,267 log lines, completed 2026-12-30 20:06:40 UTC guest time) | `tests/logs/freebsd-15.2-build-logs-summary.txt`, `tests/logs/vm-build-session.log` |
| T8 | `make installworld installkernel KERNCONF=GENERIC`, reboot into locally built kernel, verify `uname -v` and kernel SHA-256 | **PASS** with pkgbase override in disposable VM (`rc=0`; first attempt blocked by FreeBSD's pkgbase safety check); rebooted into locally built kernel, `/boot/kernel/kernel` = `/usr/obj/.../GENERIC/kernel` SHA-256 `402af02a…d50b3` | `tests/logs/vm-build-session-install.log`, `tests/logs/freebsd-15.2-installed-facts.txt`, `tests/logs/vm-artifact-verify-15.2.log` |
| T9 | Snapshot boot of build disk via `scripts/vm_serial.py` (`make vm-test`) | **PASS** (`rc=0`; `uname -a`, kernel SHA-256, CPU, disk facts captured) | `tests/logs/vm-test-15.2.log` |
| T10 | Build Asahi U-Boot `apple_m1_defconfig` in a FreeBSD 15.2 arm64 VM (`scripts/uboot_vm_build.py`) with GNU ld (`aarch64-none-elf-binutils`), post-checking the m1n1 ARM64 Image size assertion | **PASS** (`rc=0`; `u-boot-nodtb.bin`/`u-boot.bin` 698,072 bytes SHA-256 `70b1abfa802e30962b607d42393e559c423e603965c7387f2299beb9fed4a2a9`; ARM64 Image header `image_size=0x11c110 >= 0xaa6d8`; compile/link only — not booted). An earlier `ld.lld` link (695,136 bytes SHA-256 `6f2d94ad…61f2`, `image_size=0x80000`) was rejected because m1n1 `load_kernel()` asserts `size <= image_size` | `tests/logs/uboot-vm-build-2026-12-31.log`, `tests/logs/uboot-build-2026-12-31.log`, `tests/logs/uboot-gnu-ld-inspect-2026-12-31.log` |
| T11 | Build 51 Apple Mac DTBs and assemble `boot.bin` with real m1n1 + GNU-ld U-Boot payloads (`make dtbs boot-bin`) | **PASS** payload structure validated on host (9,604,294 bytes SHA-256 `8696e451e07296772e10f21164b6d0d58d50929c34ac5e8a58949684e0512e09`; 51 DTBs + gzip(U-Boot) round-trip + ARM64 Image header check; not installed or booted) | `tests/logs/boot-bin-assembly-2026-12-31.log`, `tests/logs/boot-bin-manifest-2026-12-31.txt` |
| T12 | FreeBSD `loader.efi` → kernel FDT handoff under QEMU `virt` (`make vm-fdt`): dump matching QEMU DTB, boot disposable disk copy with `-M virt,acpi=off -dtb <dtb>` | **PASS** (`rc=0`; loader `Using DTB provided by EFI at 0x47def000`; kernel attaches `ofwbus0`, `simplebus0`, `psci0`, `cpulist0`, GICv3, `generic_timer0`, PL011 `uart0` on `ofwbus0`, `pcib0`/`pci0: <OFW PCI bus>`, `virtio_pci0`/`vtnet0`; `acpi_count=0`) | `tests/logs/vm-fdt-15.2.log` |
| T13 | Static preflight of Apple `t8103-j313` DTB (`make check-dtb`): serial alias + `/chosen/stdout-path`, `/chosen` simple-framebuffer node/properties, spin-table CPUs, memory, reserved-memory `no-map`, AIC/pinctrl/watchdog | **PASS** preboot Asahi DTB (`0 errors`; placeholders noted); synthetic `ready` fixture **PASS**; simulated U-Boot `stdout-path=/chosen/framebuffer` rewrite correctly **FAILS** | `tests/logs/apple-dtb-preflight-2026-12-31.log` |
| T14 | Simulate Asahi U-Boot `ft_board_setup()` rewriting `/chosen/stdout-path` to a non-serial node (`/pl031@9010000`); boot QEMU `virt` with the rewritten DTB (a) with `hw.fdt.console="/pl011@9000000"` in disposable `/boot/loader.conf`, (b) without it | **PASS** (a) `kenv` contains `hw.fdt.console="/pl011@9000000"`, kernel attaches `ofwbus0` + PL011 `uart0` console, `acpi_count=0`; (b) loader hands off the DTB but the kernel emits no serial `---<<BOOT>>---`/banner. QEMU `virt` only — console selection logic, not Apple hardware | `tests/logs/vm-fdt-console-15.2.log`, `tests/logs/vm-fdt-console-negative-15.2.log` |
| T15 | Build host-side RAM-root ESP images (`make native-image`: static bring-up init + `makefs` UFS2 `root.img` in FreeBSD VM, locally built kernel + `loader.efi` + Lua loader support, GPT/FAT32 ESP via `mtools`); boot the QEMU `virt` variant from the ESP under QEMU `virt` with `-M virt,acpi=off -dtb <QEMU DTB>`, `hw.fdt.console="/pl011@9000000"` and kernel `kern.cfg.order="fdt"`; run rescue-shell commands and power off | **PASS** (`rc=0`; loader `Using DTB provided by EFI at 0x47def000.`, kernel `ofwbus0` + PL011 `uart0` console and no ACPI, `md0: Preloaded image </boot/root.img>`, `Trying to mount root from ufs:/dev/md0`, root mounted read-only, init prints `SILICONBSD_BRINGUP_READY`, `/rescue/sh` prompt works, `kenv` contains `hw.fdt.console="/pl011@9000000"` and `kern.cfg.order="fdt"`, commands confirm kernel/userland; clean `poweroff`/`Uptime: 17s`). QEMU `virt` only. Apple `esp-apple-j313.img` built on host but **not booted or installed**. Manifest refreshed after the GNU-ld rebuild (`root.img` `a0445664…548d`, QEMU ESP `0f759b14…47a5`, Apple ESP `b59628ea…714e`), and T15 was re-run PASS on the rebuilt `esp-qemu-virt.img` | `tests/logs/vm-bringup-15.2.log`, `tests/logs/native-bringup-manifest.txt` |
| T16 | Boot QEMU `virt` with a synthetic `/chosen/framebuffer@70000000` node (compatible `apple,simple-framebuffer`, `simple-framebuffer`; 1280x800, stride 5120, format `x8r8g8b8`; `reg` 0x70000000+4 MiB) plus matching `/reserved-memory` `no-map` node, mirroring m1n1 `dt_set_fb()`; boot with `-M virt,acpi=off -dtb <modified DTB>` and `hw.fdt.console="/pl011@9000000"` (`make vm-simplefb`) | **PASS** (`rc=0`; synthetic node properties verified with `fdtget`; loader `Using DTB provided by EFI at 0x47def000.`; kernel attaches `VT(simplefb): resolution 1280x800`, `/dev/ttyv0` and `/dev/ttyv1` exist, `ofwbus0`/PL011 `uart0` console, `acpi_count=0`, no `VT: init without driver.`). QEMU `virt` + synthetic DT only — does not prove the Apple DCP/display framebuffer or m1n1 handoff | `tests/logs/vm-simplefb-15.2.log` |
| T17 | Host-side static boot-chain validation (`make check-boot`, `scripts/validate-boot-artifacts.py`): emulate m1n1 payload scanner over `boot.bin` and select the DTB for target `J313` (`apple,j313`); gzip-decompress U-Boot and check ARM64 Image magic/`image_size`; validate GPT primary/backup headers, CRCs and single ESP in both images; compare FAT32 loader/kernel/root.img/Lua files; parse `/boot/loader.conf`; check `/m1n1/boot.bin` presence and hash | **PASS** (DTB selected at offset `0x7a3187`, 70,043 bytes, model `Apple MacBook Air (M1, 2020)`, SHA-256 matches `t8103-j313.dtb`; gzip 328,658 → 698,072 bytes matches `u-boot-nodtb.bin`, `image_size=0x11c110 >= 0xaa6d8`; both ESP images have one FAT32 ESP at LBA 2048..262110, contents match `loader.efi`/`kernel`/`root.img`/Lua support, loader.conf values correct, `boot.bin` only in Apple variant and hash matches; manifest hashes consistent). Host-only; nothing installed, modified or booted | `tests/logs/boot-chain-static-2026-12-31.log` |
| T18 | Build clean VM baseline images from the build disk (`make clean-image`, `scripts/build_vm_image.py`) and boot-test both qcow2 and raw exports (`make vm-clean-test`, `scripts/vm_clean_test.py`) | **PASS** (`rc=0`; overlay cleanup removes `/usr/src` 1.7G, `/usr/obj` 10G and build logs, zeroes free blocks, exports sparse qcow2 + raw; both boot under QEMU/HVF snapshot to login, kernel SHA-256 `402af02a…d50b3`, `/usr/src`+`/usr/obj` absent (`CLEAN_OK`), disk 2.5G/38G used, clean `poweroff`). VM baseline only; not a SiliconBSD Base installer or Apple boot artifact | `tests/logs/vm-clean-image-2026-12-31.log`, `tests/logs/vm-clean-manifest.txt`, `tests/logs/vm-clean-qcow2-15.2.log`, `tests/logs/vm-clean-raw-15.2.log` |
| T19 | Build out-of-tree `drivers/soc/apple_sart` kernel module against FreeBSD 15.2 sources and `kldload`/`kldunload` it in a snapshot of the build VM (`make vm-drivers`, `scripts/build_drivers_vm.py`) | **PASS** (`rc=0`; module 14,392 bytes SHA-256 `17a65c73…ec8a`; `kldload -v` OK id=2, `kldstat -v` shows `simplebus/apple_sart`, `kldunload -v` OK, unload check clean, guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SART node and no Apple hardware is touched; probe/attach/MMIO path not executed | `tests/logs/driver-sart-vm-build-2026-12-31.log` |
| T20 | Build all `drivers/soc/` out-of-tree kernel modules (`apple_sart`, `apple_mailbox`) against FreeBSD 15.2 sources and `kldload`/`kldunload` each in a snapshot of the build VM (`make vm-drivers`, `scripts/build_drivers_vm.py`) | **PASS** (`rc=0`; `apple_sart.ko` 14,392 bytes SHA-256 `17a65c73…ec8a`, unchanged; `apple_mailbox.ko` 15,040 bytes SHA-256 `102f1026…5b7c`; both `kldload -v` OK, `kldstat -v` shows `simplebus/apple_sart` and `simplebus/apple_mailbox`, both `kldunload -v` OK, unload checks clean, guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SART or mailbox FDT nodes and no Apple hardware is touched; probe/attach/MMIO/IRQ/FIFO paths are not executed | `tests/logs/drivers-vm-build-2026-12-31.log` |
| T21 | Host-side simulation of m1n1 + U-Boot DT fixups on `t8103-j313` (`make simulate-dtb`, `scripts/simulate_apple_dtb.py`): apply modelled m1n1 `dt_set_memory`/`dt_set_fb`/CPU spin-table `cpu-release-addr` changes to the compiled Asahi DTB and validate with `check-apple-dtb.sh --stage ready`; also model U-Boot `ft_board_setup` `stdout-path` rewrite as a negative control | **PASS (simulation only)** (`input` SHA-256 `75c0fc72…525d`; post-m1n1 DTB 70,120 bytes SHA-256 `e321a5c5…f1e7` passes `ready` with 1 warning for zero-size `isp-heap@0` placeholder; U-Boot rewrite DTB 70,132 bytes SHA-256 `d35cf9d1…bf9f` fails `ready` as expected with non-serial `/chosen/stdout-path`; synthetic memory `0x800000000`/`0x1f0000000`, framebuffer `0x900000000` 2560x1600 stride 10240 format `x8r8g8b8`, CPU release `0x9e0000010..0x9e00001d0`). **Host-side text transform only** — does not execute m1n1/U-Boot, does not prove real fixup output, no hardware | `tests/logs/apple-dtb-sim-2026-12-31.log` |
| T22 | Build all `drivers/soc/` modules (`apple_sart`, `apple_mailbox`, `apple_rtkit`) against FreeBSD 15.2 sources and `kldload`/`kldunload` them in dependency order in a snapshot of the build VM (`make vm-drivers`, `scripts/build_drivers_vm.py`) | **PASS** (`rc=0`; `apple_sart.ko` 14,392 bytes SHA-256 `17a65c73…ec8a`, unchanged; `apple_mailbox.ko` 15,256 bytes SHA-256 `d34f642f…eaa` after RX drain callback rework; `apple_rtkit.ko` 22,400 bytes SHA-256 `462a3423…a3e0`; all three `kldload -v` OK in order id=2/3/4, `kldstat -v` shows `simplebus/apple_sart`, `simplebus/apple_mailbox` and `apple_rtkit`; unloaded reverse order id=4/3/2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SART/mailbox/RTKit nodes and no Apple hardware is touched; probe/attach/MMIO/IRQ/FIFO paths and all RTKit protocol/shmem/crash handling are unexecuted | `tests/logs/drivers-vm-build-rtkit-2026-12-31.log` |
| T23 | Build all `drivers/soc/` modules (`apple_sart`, `apple_mailbox`, `apple_rtkit`, `apple_pmgr`) against FreeBSD 15.2 sources and `kldload`/`kldunload` them in dependency order in a snapshot of the build VM (`make vm-drivers`, `scripts/build_drivers_vm.py`) | **PASS** (`rc=0`; `apple_sart.ko` 14,392 bytes SHA-256 `17a65c73…ec8a`, unchanged; `apple_mailbox.ko` 15,256 bytes SHA-256 `d34f642f…eaa`, unchanged; `apple_rtkit.ko` 22,400 bytes SHA-256 `462a3423…a3e0`, unchanged; `apple_pmgr.ko` 18,872 bytes SHA-256 `ac0c6d2a…7b5c`; all four `kldload -v` OK in order id=2/3/4/5, `kldstat -v` shows `simplebus/apple_sart`, `simplebus/apple_mailbox`, `apple_rtkit` and `simplebus/apple_pmgr`; unloaded reverse order id=5/4/3/2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SART/mailbox/RTKit/PMGR nodes and no Apple hardware is touched; probe/attach/MMIO/IRQ/FIFO paths, all RTKit protocol/shmem/crash handling, and all PMGR syscon register access, power-state transitions, parent-domain recursion and `hwreset` provider calls are unexecuted | `tests/logs/drivers-vm-build-pmgr-2026-12-31.log` |
| T24 | Build all `drivers/soc/` modules after wiring `apple_sart`/`apple_mailbox` attach to `apple_pmgr_power_on_consumer()` (`MODULE_DEPEND` on `apple_pmgr`), then `kldload`/`kldunload` in dependency order in a snapshot of the build VM (`make vm-drivers`, `scripts/build_drivers_vm.py`) | **PASS** (`rc=0`; `apple_pmgr.ko` 18,872 bytes SHA-256 `ac0c6d2a…7b5c`, unchanged; `apple_sart.ko` 14,928 bytes SHA-256 `284fcac5…4a82`; `apple_mailbox.ko` 15,816 bytes SHA-256 `ea9b2922…bc51`; `apple_rtkit.ko` 22,400 bytes SHA-256 `462a3423…a3e0`, unchanged; all four `kldload -v` OK in order id=2/3/4/5 (`apple_pmgr` refcount reached 3 from the two `MODULE_DEPEND` consumers), `kldstat -v` shows `simplebus/apple_pmgr`, `simplebus/apple_sart`, `simplebus/apple_mailbox` and `apple_rtkit`; unloaded reverse order id=5/4/3/2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple PMGR/SART/mailbox/RTKit nodes, so the attach-time PMGR power-on calls, probe/attach, MMIO/IRQ/FIFO, RTKit protocol/shmem/crash and PMGR syscon power/reset/parent-recursion paths are all unexecuted; no Apple hardware touched; not hardware-tested | `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log` |
| T25 | Build all `drivers/soc/` modules including the new bypass-first `apple_dart` DART driver against FreeBSD 15.2 sources and `kldload`/`kldunload` them in dependency order in a snapshot of the build VM (`make vm-drivers`, `scripts/build_drivers_vm.py`) | **PASS** (`rc=0`; `apple_pmgr.ko` 18,872 bytes SHA-256 `ac0c6d2a…7b5c`, unchanged; `apple_sart.ko` 14,928 bytes SHA-256 `284fcac5…4a82`, unchanged; `apple_mailbox.ko` 15,816 bytes SHA-256 `ea9b2922…bc51`, unchanged; `apple_rtkit.ko` 22,400 bytes SHA-256 `462a3423…a3e0`, unchanged; `apple_dart.ko` 18,632 bytes SHA-256 `99f1d44a…e1b7`; all five `kldload -v` OK in order id=2/3/4/5/6, `kldstat -v` shows `simplebus/apple_pmgr`, `simplebus/apple_sart`, `simplebus/apple_mailbox`, `apple_rtkit` and `simplebus/apple_dart`; unloaded reverse order id=6/5/4/3/2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple DART/PMGR/SART/mailbox/RTKit nodes, so DART probe/attach, MMIO reads, PMGR power-on, reset, fault IRQ handling, bypass programming and all other hardware paths are unexecuted; no Apple hardware touched; not hardware-tested | `tests/logs/drivers-vm-build-dart-2026-12-31.log` |
| T26 | Host-side static audit of DART nodes in `build/dt/t8103-j313.dtb` against `apple_dart` assumptions (`make check-dart`, `scripts/audit_dart_dtb.py`) | **PASS** (22 `apple,t8103-dart` nodes; 16 enabled, 6 disabled; 14 enabled direct `/soc` simple-bus children with supported compatible, 0x4000 MMIO, interrupt, `#iommu-cells` 1/5, no clocks or `apple,dma-range`; 8 distinct PMGR pwrstate phandles resolve with `#power-domain-cells=0`; 2 enabled DARTs nested under `/soc/cio@...` ACIO nodes are not simple-bus children and will not be probed by `DRIVER_MODULE(apple_dart, simplebus, ...)`; static DTB check only, no driver/MMIO/PMGR/IRQ path executed, no hardware touched) | `tests/logs/dart-dtb-audit-2026-12-31.log` |
| T27 | Host-side static audit of the SMC node in `build/dt/t8103-j313.dtb` against `apple_smc` assumptions (`make check-smc`, `scripts/audit_smc_dtb.py`) | **PASS** (DTB SHA-256 `75c0fc72…525d`; one `/soc/smc@23e400000` node, compatible `apple,t8103-smc`/`apple,smc`, `smc` 0x23e400000+0x4000 and `sram` 0x23fe00000+0x100000 windows, one mailbox phandle 0x89 -> `/soc/mbox@23e408000` (`apple,t8103-asc-mailbox`, 0x23e408000+0x4000, 4 IRQ names); four unimplemented children gpio/reboot/hwmon/rtc; warnings for DT order (`smc_index=44` before `mbox_index=45`, no deferred probe) and unimplemented children; static DTB check only, no driver/RTKit/SRAM/IRQ/protocol path executed, no hardware touched) | `tests/logs/smc-dtb-audit-2026-12-31.log` |
| T28 | Build all `drivers/soc/` modules including the new `apple_smc` SMC core driver against FreeBSD 15.2 sources and `kldload`/`kldunload` them in dependency order in a snapshot of the build VM (`scripts/build_drivers_vm.py --log ...`) | **PASS** (`rc=0`; source archive SHA-256 `efab8edd…a31b`; `apple_pmgr.ko` 18,872 bytes `ac0c6d2a…7b5c`, `apple_sart.ko` 14,928 bytes `284fcac5…4a82`, `apple_mailbox.ko` 15,816 bytes `ea9b2922…bc51`, `apple_rtkit.ko` 22,400 bytes `462a3423…a3e0`, `apple_dart.ko` 18,632 bytes `99f1d44a…e1b7` all unchanged; `apple_smc.ko` 23,456 bytes SHA-256 `2aedeabd…f9eb`; all six `kldload -v` OK in order id=2..7, `kldstat -v` shows `simplebus/apple_pmgr`, `simplebus/apple_sart`, `simplebus/apple_mailbox`, `apple_rtkit`, `simplebus/apple_dart` and `simplebus/apple_smc` at id=7; unloaded reverse order id=7..2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SMC/mailbox/RTKit/PMGR nodes, so SMC probe/attach, MMIO, RTKit/SMEM/SRAM mapping, protocol/key/notification/sysctl paths and all other hardware paths are unexecuted; no Apple hardware touched; not hardware-tested | `tests/logs/drivers-vm-build-smc-2026-12-31.log` |
| T29 | Host-side static audit of the SMC DT node and hwmon child sensors in `build/dt/t8103-j313.dtb` against `apple_smc`/`apple_smc_hwmon` assumptions (`make check-smc`, `scripts/audit_smc_dtb.py`) | **PASS** (DTB SHA-256 `75c0fc72…525d`; one `/soc/smc@23e400000` node; `/soc/smc@23e400000/hwmon` compatible `apple,smc-hwmon` with 11 sensor children validated for a supported name prefix and 4-character `apple,key-id` string (`current=1`, `power=4`, `temp=4`, `voltage=2`; no fan nodes on j313); child cells `gpio`, `reboot`, `rtc` reported unimplemented; warnings for DT order (`smc_index=44`, `mbox_index=45`, no deferred probe) and unimplemented cells; static DTB check only — no driver, RTKit, SRAM, IRQ, protocol, sysctl or conversion path executed; no hardware touched) | `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log` |
| T30 | Build all `drivers/soc/` modules after adding the `apple_smc` child-cell framework and the new `apple_smc_hwmon` child cell against FreeBSD 15.2 sources and `kldload`/`kldunload` them in dependency order in a snapshot of the build VM (`scripts/build_drivers_vm.py --log ...`) | **PASS** (initial pre-review build; source archive SHA-256 `fc884fc6…c486`; prior five modules unchanged (`apple_pmgr.ko` 18,872 bytes `ac0c6d2a…7b5c`, `apple_sart.ko` 14,928 bytes `284fcac5…4a82`, `apple_mailbox.ko` 15,816 bytes `ea9b2922…bc51`, `apple_rtkit.ko` 22,400 bytes `462a3423…a3e0`, `apple_dart.ko` 18,632 bytes `99f1d44a…e1b7`); `apple_smc.ko` 27,456 bytes SHA-256 `d7d69278…8587`; `apple_smc_hwmon.ko` 14,528 bytes SHA-256 `040bcd0d…3e94`; all seven `kldload -v` OK in order id=2..8 (`apple_smc` id=7, `apple_smc_hwmon` id=8), `kldstat -v` shows `simplebus/apple_smc` and `apple_smc/apple_smc_hwmon`; unloaded reverse order id=8..2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SMC/mailbox/RTKit/PMGR node, so child attach, sensor registration, sysctls and all hardware paths are unexecuted; no Apple hardware touched; not hardware-tested; superseded by the post-review rebuild T31 | `tests/logs/drivers-vm-build-smc-hwmon-2026-12-31.log` |
| T31 | Rebuild all `drivers/soc/` modules after code review polish (`apple_smc` `bus_get_device_path`, comments; `apple_smc_hwmon` key-id/BUS validation and comments) and repeat the `kldload`/`kldunload` dependency-order test in a snapshot of the build VM (`scripts/build_drivers_vm.py --log ...`) | **PASS** (`rc=0`; source archive SHA-256 `9015253c…232b`; prior five modules unchanged (hashes as T30); `apple_smc.ko` 28,008 bytes SHA-256 `088124a8…901f`; `apple_smc_hwmon.ko` 14,320 bytes SHA-256 `99dfa911…7548`; all seven `kldload -v` OK in order id=2..8 (`apple_smc` id=7, `apple_smc_hwmon` id=8), `kldstat -v` shows `simplebus/apple_smc` and `apple_smc/apple_smc_hwmon`; unloaded reverse order id=8..2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no Apple SMC/mailbox/RTKit/PMGR node, so hwmon child attach, sensor registration, sysctl reads, key lookups and FLT/IOFT conversion paths are unexecuted; no Apple hardware touched; not hardware-tested | `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log` |
| T32 | Host-side static audit of the ANS2 NVMe node in `build/dt/t8103-j313.dtb` against `apple_ans` assumptions (`make check-ans`, `scripts/audit_ans_dtb.py`) | **PASS** (DTB SHA-256 `75c0fc72…525d`; one enabled `/soc/nvme@27bcc0000` simple-bus child, compatibles `apple,t8103-nvme-ans2`/`apple,nvme-ans2`; `nvme` 0x27bcc0000+0x40000 and `ans` 0x277400000+0x4000 windows; one 3-cell IRQ (specifier `0,590,4`); `apple,sart` phandle 0xa4 -> `/soc/iommu@27bc50000` (`apple,t8103-sart`, 0x27bc50000+0x10000; not DART); `mboxes` phandle 0xa3 -> `/soc/mbox@277408000` (`apple,t8103-asc-mailbox`/`apple,asc-mailbox-v4`, 0x277408000+0x4000, `#mbox-cells=0`, 4 IRQ names); PMGR domains `ans` -> `ans2` (0x79) and `apcie0` -> `apcie_st` (0xa5), both enabled `apple,pmgr-pwrstate` with `#power-domain-cells=0`; PMGR reset 0x79 (`#reset-cells=0`); DT order mbox 63, SART 64, ANS2 65 (no warnings); static DTB check only — no driver, PMGR, SART, mailbox, RTKit, MMIO, IRQ or queue path executed; no hardware touched) | `tests/logs/ans-dtb-audit-2027-01-01.log` |
| T33 | Build all `drivers/` modules including the `apple_ans` ANS2 foundation with its explicit opt-in RTKit boot/reset path, admin queue/controller init and read-only identify probe plus pure NVMe admin/identify helpers against FreeBSD 15.2 sources and `kldload`/`kldunload` them in dependency order in a snapshot of the build VM (`scripts/build_drivers_vm.py --log tests/logs/drivers-vm-build-ans-2027-01-01.log`) | **PASS** (`rc=0`; source archive SHA-256 `3e3f423a…51c0` (final tree after correcting the identify receive buffer to use a pre-read DMA sync, prior probe archive `d6347dac…f5cd`, `0d56d99e…b64e`, before that `08348169…4494` after pure NVMe controller/SQE/CQE/PRP/identify helpers and fake-controller test, `b1977f1b…88e7` after opt-in RTKit boot/reset, `d818a77c…2886` after `apple_ans_desc.h`, initial `6bca4138…b89b`; `apple_pmgr.ko` 18,872 bytes `ac0c6d2a…7b5c`, `apple_sart.ko` 14,928 bytes `284fcac5…4a82`, `apple_mailbox.ko` 15,816 bytes `ea9b2922…bc51`, `apple_rtkit.ko` 22,400 bytes `462a3423…a3e0`, `apple_dart.ko` 18,632 bytes `99f1d44a…e1b7`, `apple_smc.ko` 28,008 bytes `088124a8…901f`, `apple_smc_hwmon.ko` 14,320 bytes `99dfa911…7548` unchanged and `apple_ans.ko` now 32,728 bytes SHA-256 `ebc54ee0…8543`; all eight `kldload -v` OK in order id=2..9 (`apple_ans` id=6, `apple_dart` id=7, `apple_smc` id=8, `apple_smc_hwmon` id=9), `kldstat -v` shows `simplebus/apple_ans`; unloaded reverse order id=9..2 with RC=0 and clean unload checks; guest poweroff clean). **Compile + module registration/load/unload only**: QEMU `virt` has no ANS2/SART/mailbox/RTKit/PMGR/SMC/DART nodes, so `apple_ans` probe/attach, PMGR power-on, MMIO mapping, IRQ allocation, SART/mailbox/reset lookup, busdma/SART shmem callbacks, opt-in RTKit/reset/boot path, opt-in admin queue/controller init and identify probe (admin SQ/CQ/TCB/identify DMA buffers, SART registration, controller MMIO writes, doorbells, NVMMU invalidation) and all other hardware paths are unexecuted; no Apple hardware touched; not hardware-tested | `tests/logs/drivers-vm-build-ans-2027-01-01.log` |
| T34 | Build and run the userland ANS2 boot-decision, TCB/queue and NVMe admin/identify helper unit test (`tests/unit/ans_desc_test.c`) against `apple_ans.h`/`apple_ans_desc.h`, a fake NVMe register/TCB model and a small fake admin-queue controller model inside a snapshot of the FreeBSD 15.2 build VM (`make vm-ans-unit`, `scripts/ans_desc_test_vm.py`) | **PASS** (`rc=0`; source archive SHA-256 `7ea7c3cb…2474` after adding active-namespace-list selection, CQE acquire ordering and five new checks, prior archive `58a76d18…8596`; compiled with `cc -std=gnu11 -O2 -Wall -Wextra -Werror`; `ANS_DESC_UNIT_RESULT=PASS checks=1328 failures=0`, `UNIT_RC=0`; covers boot status `0xde71ce55` recognition, clean-shutdown-before-reset and reset-vs-wake decisions, T8103 setup values `LINEAR_SQ_CTRL=1`, `MAX_PEND_CMDS=0x00400040`, `NVMMU_NUM=63`, `AQA(2)=0x00010001`; TCB layout offsets/size/array `0x2000`, clearing, opcode 0, command_id/length/PRPs and DMA flags 0/from-device bit0/to-device bit1; admin/IO shared tag ranges (0..1 vs 2..63), 64-tag bounds and per-queue TCB isolation; admin depth-2 and IO depth-64 completion-ring phase/head wrap and NVMMU invalidation; NVMe register offsets, CC enable/disable/shutdown values, CAP/CSTS decode, SQE/CQE struct layout, admin identify/create-CQ/create-SQ/delete-SQ/delete-CQ SQE builders, one-/two-page PRP pairs, identify string trimming, namespace LBA-size/capacity parsing, active namespace list selection (first non-zero/empty/NULL/zero-length cases), CQE status decode and take/no-pending/bounds; simulated controller enable (`CAP`, `LINEAR_SQ_CTRL`, `MAX_PEND_CMDS`, `NVMMU_NUM`, `AQA`, `ASQ`/`ACQ`, TCB bases, `CC`, `CSTS.RDY`) and admin sequence (Identify Controller, Identify Namespace, Create IO CQ, Create IO SQ, Delete IO SQ, Delete IO CQ, unknown-opcode error completion) with CQ doorbell, CQ phase wrap and NVMMU TCB invalidation; guest poweroff clean). **Userland fake-register/controller-model unit test only**: no Apple MMIO, `bus_space`, busdma, SART, IRQ, reset or driver probe/attach/admin-path execution; no Apple hardware touched; not hardware-tested | `tests/logs/ans-desc-unit-2027-01-01.log` |

### 3.1 How each test is reproduced

```sh
cd Project
make deps            # T1
make fetch           # T2-T4 inputs (download + verify)
make vm-smoke        # T2/T3-like boot of pristine base image, read-only (-snapshot)
make build           # T5 -> T6 -> T7 -> export logs
make install         # T8: installworld/installkernel, reboot, collect facts
make vm-test         # T9: boot build disk read-only and print uname/facts
make vm-fdt          # T12: QEMU virt -dtb + acpi=off; verify FDT attach path
make vm-fdt-console  # T14: rewritten stdout-path; hw.fdt.console override
make native-image    # T15 inputs: build root.img + esp-qemu-virt.img + esp-apple-j313.img
make vm-bringup      # T15: boot RAM-root ESP under QEMU virt FDT (acpi=off)
make vm-simplefb     # T16: vt(4)/simplefb attach with synthetic /chosen framebuffer DTB
make check-boot      # T17: static host check of boot.bin + both ESP images
make simulate-dtb    # T21: simulate m1n1 + U-Boot DT fixups on t8103-j313 (host only)
make check-dart      # T26: static audit of DART nodes / assumptions in t8103-j313.dtb
make check-smc       # T27/T29: static audit of SMC node / mailbox / SRAM / hwmon sensors in t8103-j313.dtb
make check-ans       # T32: static audit of ANS2 node / SART / mailbox / PMGR refs in t8103-j313.dtb
make clean-image     # T18: clean qcow2 + raw VM baseline from build disk
make vm-clean-test   # T18: snapshot-boot clean qcow2 and raw images
make vm-drivers      # T19/T31/T33: compile + kldload/kldunload drivers/ (soc+storage) in VM
make vm-ans-unit     # T34: build+run ANS2 boot/TCB/queue/NVMe helper unit test with fake registers/controller model in VM
```

`make native-image` (`scripts/build_native_image.py`) is a host-side build
step that uses two disposable VM snapshots: it boots the official base VM
(`-snapshot`) to compile `boot/freebsd/bringup/init.c` statically, build
`root.img` with `makefs -t ffs -o version=2`, and export
`/boot/defaults/loader.conf` + `/boot/lua/*.lua`; then it boots the build
VM (`-snapshot`) to export `/boot/kernel/kernel` (verified SHA-256
`402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3`) and
`/boot/loader.efi`. It assembles two deterministic-GPT 128 MiB FAT32 ESP
images with `mtools`: `esp-qemu-virt.img` (PL011 console path) and
`esp-apple-j313.img` (`hw.fdt.console="/soc/serial@235200000"` plus
`/m1n1/boot.bin`). Artifacts and hashes are recorded in
`tests/logs/native-bringup-manifest.txt`; the images themselves stay under
git-ignored `build/native-bringup/`. The Apple image is never booted by
this test.

`make vm-bringup` (`scripts/vm_bringup_test.py`) dumps a matching QEMU
`virt` DTB, boots the QEMU RAM-root ESP with `-M virt,acpi=off -dtb ...`,
and checks the full chain: EDK2 UEFI → FreeBSD `loader.efi` →
`/boot/kernel/kernel` → preloaded `/boot/root.img` as `md_image`/`md0` →
static `/sbin/init` → `/rescue/sh`. It verifies the loader's
`Using DTB provided by EFI` message, `ofwbus0` + PL011 console, the
`md0: Preloaded image </boot/root.img>` line, read-only `/dev/md0` root,
`SILICONBSD_BRINGUP_READY`, `kenv` values (`hw.fdt.console`,
`kern.cfg.order`), `mount`, `df`, `/dev/console`, `/sbin/init`, `/rescue/sh`,
and absence of an `acpi0` device. It ends with guest `poweroff`; the
bring-up init's signal handlers invoke `reboot(RB_POWEROFF)` and the VM
powers off cleanly. **The static bring-up init is not a general-purpose
`init(8)`**: it runs no `/etc/rc`, mounts no other filesystems, and provides
only a rescue shell for diagnostics.**

`make check-dtb` (alias for `sh scripts/check-apple-dtb.sh --stage preboot build/dt/t8103-j313.dtb`) statically validates the Apple DTB against requirements read from FreeBSD 15.2 source; `--stage ready` checks a DTB as it should appear after m1n1/U-Boot fixups. It is a host-side static check (`L1`), not a boot test. `make simulate-dtb` (`scripts/simulate_apple_dtb.py`) goes one step further on the host only: it decompiles `t8103-j313.dtb`, applies models of m1n1 `dt_set_memory` (usable `/memory reg`), `dt_set_fb` (`/chosen/framebuffer` reg/name/width/height/stride/format, `status` removed) and per-CPU spin-table `cpu-release-addr`, recompiles `build/dt/apple-sim/t8103-j313-post-m1n1.dtb`, and validates it with `--stage ready`. A second variant models U-Boot `ft_board_setup()` rewriting `/chosen/stdout-path` to `/chosen/framebuffer` and is asserted to fail `ready` (remediable via `hw.fdt.console`). Values are synthetic defaults (8 GiB-class RAM range, 2560x1600 framebuffer, 0x9e0000000 release table); it does not execute m1n1 or U-Boot and cannot replace a captured post-m1n1/U-Boot DTB.

`make vm-fdt` uses a disposable copy of the base image
(`build/vm/fdt-test-15.2.qcow2`) and a QEMU-generated DTB matching the VM
topology (`build/vm/qemu-virt-fdt.dtb`). **It tests FreeBSD's FDT plumbing
with a QEMU `virt` device tree, not an Apple `t8103` DT and not Apple
hardware.** Two measured constraints: (1) the QEMU DTB must match the
machine's `-smp`/`-m`/accelerator topology, otherwise EDK2's
`FdtPciHostBridgeLib` asserts during firmware init; (2) passing `-dtb`
while ACPI is enabled still leaves FreeBSD booting via ACPI (EDK2 does not
expose the EFI FDT table to loader in that configuration), so `acpi=off` is
required for the test. In the QEMU log the loader message appears as
`Using DTB provided by EFI at 0x47def000.`; the kernel receives the DTB via
`MODINFOMD_DTBP` and attaches devices from FDT. On configurations that
provide both ACPI and FDT, the kernel's `bus_probe()` prefers ACPI unless
`kern.cfg.order` (e.g. `kern.cfg.order="fdt"`) selects FDT.

`make vm-fdt-console` (`scripts/vm_fdt_console_test.py`) exercises the
console-selection consequence of U-Boot's Apple `ft_board_setup()`: that
function rewrites `/chosen/stdout-path` to `/chosen/framebuffer` when a
keyboard is present, `stdout` includes `vidconsole`, and the framebuffer is
enabled (i.e. when U-Boot is not running at EL1 under the m1n1 hypervisor).
The test copies QEMU's DTB and points `/chosen/stdout-path` at the non-serial
PL031 RTC node `/pl031@9010000`. It then boots two disposable disk copies:
with `hw.fdt.console="/pl011@9000000"` in `/boot/loader.conf`, FreeBSD's
`uart_bus_fdt.c:uart_cpu_fdt_probe()` reads the `kenv` override and restores
the PL011 UART console; without the override, the loader still hands off
the DTB but the kernel produces no serial boot banner. **This validates the
FreeBSD override mechanism on QEMU `virt`; it does not prove the Apple
handoff or the real `/soc/serial@235200000` path — that requires hardware
evidence.**

The raw QEMU command line used by every VM test is written as the first
line (`$ qemu-system-aarch64 ...`) of each serial log.

`make vm-simplefb` (`scripts/vm_simplefb_test.py`) tests FreeBSD's
upstream `vt(4)` `vt_simplefb` driver against a synthetic framebuffer node
shaped like m1n1's `kboot.c:dt_set_fb()` output: the script dumps a matching
QEMU `virt` DTB, adds `/chosen/framebuffer@70000000` (compatible
`apple,simple-framebuffer`, `simple-framebuffer`, 1280x800, stride 5120,
format `x8r8g8b8`) and a matching `/reserved-memory/framebuffer@70000000`
`no-map` region, then boots a disposable disk copy with `acpi=off`. The
kernel attaches `VT(simplefb): resolution 1280x800` and creates
`/dev/ttyv0`; the PL011 serial console and `ofwbus0` remain present and no
`acpi0` device appears. **This validates only FreeBSD's simplefb probe/init
with a QEMU DT; it does not touch Apple DCP, the Apple framebuffer address,
m1n1's actual fixup output, or an Apple display.**

`make check-boot` (`scripts/validate-boot-artifacts.py`) is a host-only
static validator (`L1`), not a boot test. It emulates the m1n1 payload
scanner's DTB selection (`target-type J313` → root compatible `apple,j313`,
matching `build/dt/apple/t8103-j313.dtb`), gzip U-Boot loading and the ARM64
Image header `image_size >= size` check that m1n1's `load_kernel()` enforces.
It also checks both host-built ESP images: protective MBR, primary/backup
GPT headers and CRCs, one EFI System Partition at LBA 2048..262110, FAT32
contents matching `loader.efi`, `kernel`, `root.img` and Lua support files,
`loader.conf` keys including the variant-specific `hw.fdt.console` value,
`/m1n1/boot.bin` present only in the Apple variant with the current `boot.bin`
hash, and manifest/image hash consistency. It never writes to an ESP, disk,
NVRAM or boot setting and does not boot anything.

`make clean-image` (`scripts/build_vm_image.py`) boots a disposable qcow2
overlay backed by `build/vm/siliconbsd-build-15.2.qcow2` (the build disk is
never modified), removes `/usr/src`, `/usr/obj`, `/root/*.log`/`.rc`, package
caches and temp files, zeroes the filesystem's free blocks, powers off
cleanly, and exports two standalone images under `build/vm/`: a sparse
`siliconbsd-15.2-clean.qcow2` and a sparse raw `siliconbsd-15.2-clean.raw`
(logical size 40 GiB, physical ~3 GiB). `make vm-clean-test` boots each with
`-snapshot` and verifies the locally built kernel hash, `/usr/src` and
`/usr/obj` absence, `/root` contents and clean disk usage before poweroff.
The image is a **clean VM test/development baseline**, not a SiliconBSD Base
installer and not an Apple boot artifact; its pkgbase database is stale
after `make installworld` (see §5). Evidence: `tests/logs/vm-clean-image-2026-12-31.log`,
`tests/logs/vm-clean-manifest.txt`, `tests/logs/vm-clean-qcow2-15.2.log`,
`tests/logs/vm-clean-raw-15.2.log`.

### 3.2 Expected observations for a passing build

* `/root/src.txz` SHA-256 equals
  `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d`.
* `/root/buildkernel.rc` and `/root/buildworld.rc` contain `0`;
  `/root/installworld.rc` contains `0`.
* Built kernel: `/usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel` exists.
* After install + reboot: `/boot/kernel/kernel` SHA-256 equals the SHA-256
  of the built kernel (`/usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel`),
  in this run `402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3`,
  and `uname -v` reports `FreeBSD 15.2-RELEASE GENERIC`. (The local
  src.txz build has no SCM revision metadata, so the revision string from
  the packaged image disappears from `uname -v`; the binary is new, dated
  Dec 30 18:34.) The serial transcript
  (`tests/logs/vm-build-session-install.log`) contains the full boot
  sequence after the reboot command. `kernel.bin` is not produced on 15.2
  arm64.

## 4. Captured logs (`tests/logs/`)

| File | What it is |
|---|---|
| `vm-boot-15.2-smoke.log` | First boot of the official FreeBSD 15.2-RELEASE arm64 image under QEMU/HVF to login |
| `vm-inspect-15.2.log` | Commands run in the smoke VM: `uname -a`, `hw.model`, `hw.ncpu`, tool availability |
| `vm-build-resize-check.log` | First boot of the 40 GiB build disk: growfs, network checks |
| `vm-debug-src.log` | Debug session that found the shell-quoting bug in the first background-job launcher; shows `src.txz` checksum and `tar -tf` count (120,808) |
| `vm-build-session-world-attempt2.log` | Run-2 world resume failure: zero-byte `.depend.*` files left by the interrupted run (`Zero byte read from file`) |
| `vm-repair-session.log` | Single-user fsck of the corrupted UFS root, inspection of zero-byte `/usr/obj` files, source re-fetch verification, cleanup of `/usr/obj` |
| `vm-fsck-recovery-summary.log` | Human-readable summary of the UFS corruption and fsck passes (raw ANSI/NUL transcript archived under `build/vm/raw-logs/`, git-ignored) |
| `vm-clean-session.log` | Final cleanup before the clean rebuild: `/usr/obj` removed, `/usr/src` re-extracted, root 3.8G/38G used |
| `vm-build-session.log` | Serial transcript of the clean rebuild (2026-12-30): source check, buildkernel, buildworld (rc=0) |
| `vm-build-session-install.log` | Serial transcript of installworld/installkernel: first attempt blocked by pkgbase check, second with override succeeded, reboot into locally built kernel |
| `vm-artifact-verify-15.2.log` | Snapshot boot verifying `/usr/obj/.../kernel` and `/boot/kernel/kernel` SHA-256, sizes, disk usage |
| `freebsd-15.2-build-logs-summary.txt` | Sizes, line counts, SHA-256 and tails of complete buildkernel/buildworld/installworld logs (which are archived git-ignored under `build/vm/raw-logs/`) |
| `freebsd-15.2-build-facts.txt` | Clean build facts: source checksum, timings, kernel paths/SHA-256, disk usage |
| `freebsd-15.2-installed-facts.txt` | Auto-captured pre/post-reboot evidence (raw output; `hw.model` command in older script was not `sysctl`) |
| `vm-test-15.2.log` | Snapshot boot of the final build disk (`make vm-test`): `uname -a`, kernel SHA-256, CPU count/model, disk |
| `host-boot-assets-build-2026-12-30.log` | Host-side m1n1 + Apple DTB build results/hashes; macOS U-Boot host-build attempt failure (Mach-O linker cannot link ELF host tools) |
| `uboot-vm-build-2026-12-31.log` | Asahi U-Boot `apple_m1_defconfig` build record (GNU ld): FreeBSD VM facts, attempt history incl. rejected `ld.lld` link, artifact sizes/SHA-256, ARM64 Image header check, not booted |
| `uboot-build-2026-12-31.log` | Complete U-Boot compile/link log from the FreeBSD VM with GNU ld (27 KB) |
| `uboot-gnu-ld-inspect-2026-12-31.log` | Serial log inspecting the GNU-ld U-Boot ELF: `.rela.dyn`/`.bss` overlay addresses, `__bss_start`/`__bss_end`, `_kernel_size_le_lo32=0x11c110`, GNU ld 2.44 version, artifact SHA-256 |
| `boot-bin-assembly-2026-12-31.log` | `boot.bin` inputs, sizes and SHA-256; structural validation result; not installed or booted |
| `boot-bin-manifest-2026-12-31.txt` | Full `boot.bin` manifest: m1n1 hash, GNU-ld U-Boot hash, all 51 Apple DTB sizes and SHA-256 |
| `boot-chain-static-2026-12-31.log` | `make check-boot` host-side static validation of `boot.bin` (payload scanner emulation, DTB selection, U-Boot gzip/header check) and both ESP images (GPT/CRC/FAT32/loader.conf/m1n1 payload/manifest consistency) (T17) |
| `vm-clean-image-2026-12-31.log` | Serial transcript of the clean VM baseline build: build-disk facts, removal of `/usr/src` + `/usr/obj` + logs, free-space zeroing, `CLEAN_OK`, clean poweroff |
| `vm-clean-manifest.txt` | Clean qcow2 + raw image sizes, sparse physical blocks, virtual size, SHA-256 and kernel hash |
| `vm-clean-qcow2-15.2.log` | Snapshot boot of `siliconbsd-15.2-clean.qcow2`: kernel SHA-256, `/usr/src`/`/usr/obj` absent, `CLEAN_OK`, clean poweroff (T18) |
| `vm-clean-raw-15.2.log` | Snapshot boot of `siliconbsd-15.2-clean.raw`: same checks as qcow2 (T18) |
| `vm-fdt-15.2.log` | QEMU `virt` FDT handoff test (`make vm-fdt`): loader `Using DTB provided by EFI`, kernel `ofwbus`/`simplebus`/GICv3/PL011/OFW-PCI attach, `acpi_count=0` |
| `apple-dtb-preflight-2026-12-31.log` | Static preflight of `t8103-j313.dtb` (preboot pass, simulated U-Boot stdout-path rewrite fail, synthetic ready fixture pass — not hardware capture) |
| `apple-dtb-sim-2026-12-31.log` | `make simulate-dtb` host-side simulation: compiled `t8103-j313.dtb` → modelled m1n1 fixup DTB (passes `ready`), U-Boot `stdout-path` rewrite variant (fails `ready`), property assertions; synthetic values, not hardware capture (T21) |
| `vm-fdt-console-15.2.log` | QEMU `virt` test with rewritten `/chosen/stdout-path` and `hw.fdt.console` override: kenv, PL011 console and `ofwbus` attach pass |
| `vm-fdt-console-negative-15.2.log` | Same rewritten DTB without `hw.fdt.console`: loader hands off DTB, kernel emits no serial console output (negative control) |
| `native-bringup-manifest.txt` | RAM-root bring-up artifacts: loader/kernel/root.img sizes and SHA-256, both ESP image sizes/SHA-256, ESP GPT/ESP layout details, note that Apple image is not booted/installed |
| `vm-bringup-15.2.log` | QEMU `virt` FDT-only boot of the RAM-root ESP: loader, kernel, `md0` preloaded root, static init banner, rescue shell command outputs, clean poweroff (T15) |
| `vm-simplefb-15.2.log` | QEMU `virt` boot with synthetic `/chosen/framebuffer@70000000` + reserved-memory `no-map`: `VT(simplefb): resolution 1280x800`, `/dev/ttyv0`, PL011 console, `acpi_count=0` (T16) |
| `driver-sart-vm-build-2026-12-31.log` | `make vm-drivers` serial transcript: FreeBSD 15.2 build VM, source archive SHA-256, `apple_sart.ko` build with `-Werror`, guest+host `.ko` SHA-256, `kldload`/`kldstat`/`kldunload`, clean poweroff (T19) |
| `drivers-vm-build-2026-12-31.log` | `make vm-drivers` recursive `drivers/soc/` build transcript: builds and `kldload`/`kldunload`s both `apple_sart.ko` and `apple_mailbox.ko` in QEMU `virt`, with guest+host hashes and clean poweroff (T20) |
| `drivers-vm-build-rtkit-2026-12-31.log` | `make vm-drivers` transcript with `apple_rtkit` added: builds `apple_sart.ko`, reworked `apple_mailbox.ko` and `apple_rtkit.ko`, loads in dependency order, unloads in reverse order, guest+host hashes and clean poweroff (T22) |
| `drivers-vm-build-pmgr-2026-12-31.log` | `make vm-drivers` transcript with `apple_pmgr` added: builds all four SoC modules (`apple_sart.ko`, `apple_mailbox.ko`, `apple_rtkit.ko`, `apple_pmgr.ko`), loads in dependency order, unloads in reverse order, guest+host hashes and clean poweroff (T23) |
| `drivers-vm-build-pmgr-wiring-2026-12-31.log` | `make vm-drivers` transcript after wiring `apple_sart`/`apple_mailbox` attach to `apple_pmgr`: builds all four modules, loads `apple_pmgr` first and `apple_rtkit` last, checks `MODULE_DEPEND` refcounts, unloads in reverse order, guest+host hashes and clean poweroff (T24) |
| `drivers-vm-build-dart-2026-12-31.log` | `make vm-drivers` transcript with `apple_dart` added: builds all five modules, loads `apple_pmgr` first and `apple_dart` last, unloads in reverse order, guest+host hashes and clean poweroff (T25) |
| `dart-dtb-audit-2026-12-31.log` | `make check-dart` host-side audit of `t8103-j313.dtb` DART nodes, properties, PMGR phandles and simple-bus reachability (T26) |
| `drivers-vm-build-smc-2026-12-31.log` | `scripts/build_drivers_vm.py` transcript with `apple_smc` added: builds all six SoC modules, loads `apple_pmgr` first and `apple_smc` last (id=7), unloads in reverse order, guest+host hashes and clean poweroff (T28) |
| `smc-dtb-audit-2026-12-31.log` | `make check-smc` host-side audit of the `t8103-j313.dtb` SMC node, `smc`/`sram` register windows, mailbox phandle, child nodes and DT-order warning (T27) |
| `smc-hwmon-dtb-audit-2026-12-31.log` | `make check-smc` host-side audit of the `t8103-j313.dtb` SMC node including the `apple,smc-hwmon` child and its 11 sensors (`current=1`, `power=4`, `temp=4`, `voltage=2`), unimplemented gpio/reboot/rtc warnings and DT-order warning (T29) |
| `drivers-vm-build-smc-hwmon-2026-12-31.log` | Initial `scripts/build_drivers_vm.py` transcript with `apple_smc_hwmon` added: builds all seven SoC modules, loads in order id=2..8, `kldstat -v` shows `apple_smc/apple_smc_hwmon`, unloads reverse order, guest+host hashes and clean poweroff (T30, pre-review) |
| `drivers-vm-build-smc-hwmon-final-2026-12-31.log` | Final post-review `scripts/build_drivers_vm.py` transcript with `apple_smc_hwmon`: builds all seven SoC modules, loads in order id=2..8, checks `apple_smc/apple_smc_hwmon`, unloads reverse order, guest+host hashes and clean poweroff (T31) |
| `ans-dtb-audit-2027-01-01.log` | `make check-ans` host-side audit of the `t8103-j313.dtb` ANS2 NVMe node, `nvme`/`ans` windows, SART/mailbox phandles (SART not DART), PMGR domains and reset, DT order and required module load order (T32) |
| `drivers-vm-build-ans-2027-01-01.log` | `scripts/build_drivers_vm.py` transcript with `drivers/storage/apple_ans` (foundation + opt-in RTKit boot/reset + opt-in admin/identify probe): builds all eight modules (`soc/` + `storage/`), loads in order `apple_pmgr`, `apple_sart`, `apple_mailbox`, `apple_rtkit`, `apple_ans` (id=6), `apple_dart`, `apple_smc`, `apple_smc_hwmon` (id=9), checks `simplebus/apple_ans`, unloads reverse order, guest+host hashes and clean poweroff (T33; compile/load only, no hardware; opt-in boot/reset and admin/identify probe paths unexecuted) |
| `ans-desc-unit-2027-01-01.log` | `make vm-ans-unit` transcript: builds and runs the userland ANS2 boot-decision, TCB/queue and NVMe admin/identify helper unit test against fake registers, TCB arrays and a fake admin-queue controller model in the build VM; 1328 checks pass, clean poweroff (T34; fake-register unit test only, no driver/hardware path) |

Logs are plain text and tracked in Git (small). The complete
buildkernel/buildworld/installworld logs are 11 MB / 74 MB / 4.5 MB and are
therefore archived under git-ignored `build/vm/raw-logs/` with their sizes and
SHA-256 recorded in `freebsd-15.2-build-logs-summary.txt` instead of being
committed. VM disks, `src.txz`, source trees and `/root/*.log` copies inside
the VM are git-ignored.

## 5. Debugging notes from the first build attempts

* **pkgbase guard blocked the first `installworld` (2026-12-31).** The
  official 15.2-RELEASE VM image is a pkgbase-installed system, so
  `Makefile.inc1` refuses in-place `installworld`/`installkernel` against
  `${LOCALBASE}/sbin/pkg-static` (`FreeBSD-runtime` installed) unless
  `ALLOW_PKGBASE_INSTALLWORLD=yes` / `ALLOW_PKGBASE_INSTALLKERNEL=yes`.
  The build driver gained `--allow-pkgbase` for the disposable build VM
  (`scripts/freebsd_vm_build.py --phases install --allow-pkgbase`); the
  package database becomes stale and `pkg(8)` should not be used afterwards
  in that VM. The separate U-Boot VM uses a fresh base image. Evidence:
  first failure in `vm-build-session-install.log`, success in
  `freebsd-15.2-installed-facts.txt` and `vm-artifact-verify-15.2.log`.

* **Host sleep killed the first world build (2026-12-29/30).** QEMU was
  terminated mid-write; the next boot dropped to single-user and `fsck -y`
  removed 932 unallocated inodes (all build intermediates under
  `/usr/obj/.../lib/clang`) plus generated `Driver/Options.inc` and
  `StaticAnalyzer/Checkers/Checkers.inc`. A resume attempt then failed on a
  zero-byte `.depend.*` (`Zero byte read from file` in `includes`). Recovery:
  remove `/usr/obj`, re-fetch/re-extract `src.txz`, rebuild cleanly under
  `caffeinate -dimsu`, always power off the guest gracefully
  (`shutdown -p now`) instead of killing QEMU. Evidence:
  `vm-fsck-recovery-summary.log`, `vm-build-session-world-attempt2.log`,
  `vm-repair-session.log`, `vm-clean-session.log`.

* The first background-job launcher wrapped commands in
  `nohup sh -c '...'` without escaping nested single quotes. The guest shell
  therefore swallowed the remainder of the pipeline and waited on stdin;
  the console was idle with a partially downloaded `src.txz`.
  Fix: strict POSIX single-quoting helper (`_shquote`) and explicit
  `< /dev/null` on background jobs; the download, checksum verification and
  extraction were split into separate resumable background jobs with log and
  rc files (`scripts/freebsd_vm_build.py`). Evidence of the faulty state is
  in `tests/logs/vm-debug-src.log`; the fix is in the same commit series.
* `cat /root/<name>.rc` can transiently return an empty line while the file
  is being created by `echo $? > rc`; the poller treats "no status token" as
  still-running (status `None` in the host log) and polls again.

* **U-Boot build toolchain in the FreeBSD VM (2026-12-31).** Host macOS
  still cannot link U-Boot's ELF host tools, so `scripts/uboot_vm_build.py`
  builds in a FreeBSD 15.2 arm64 VM. The initial build required five fixes,
  all preserved as session logs under `build/uboot-out/`; fixes now encoded
  in the script:
  1. `bison` missing -> install `bison flex` via `pkg`.
  2. `stdbool.h` not found under `-nostdinc` (FreeBSD base clang keeps it in
     `/usr/include`) -> `KCFLAGS=-idirafter\ /usr/include`.
  3. Host tool `mkeficapsule` needs GnuTLS -> install `gnutls`.
  4. U-Boot's Makefile adds `-no-integrated-as` for clang + `CROSS_COMPILE`,
     invoking a missing `aarch64-linux-gnu-as` -> override
     `CLANG_FLAGS=--target=aarch64-linux-gnu` (keeps integrated assembler).
  5. U-Boot kbuild invokes `env bash` -> install `bash`.
  Final build PASS `rc=0`. Summary in `uboot-vm-build-2026-12-31.log`;
  compile log in `uboot-build-2026-12-31.log`.

* **U-Boot must be linked with GNU ld, not FreeBSD `ld.lld` (2026-12-31
  boot-chain audit).** The initial `ld.lld`-linked `u-boot-nodtb.bin`
  (695,136 bytes) had `.bss` at address 0 (`__bss_start=0`) instead of in
  U-Boot's `.bss ADDR(.rela.dyn) (OVERLAY)` area, and its ARM64 Image header
  `image_size` was `0x80000` — smaller than the `0xa9b60` binary. m1n1's
  `payload.c:load_kernel()` asserts `size <= kernel->image_size`, so U-Boot
  could not load that image (and clearing `.bss` at address 0 would zero the
  start of U-Boot's text). Fix: install `aarch64-none-elf-binutils` in the
  build VM, pass `LD=/usr/local/bin/aarch64-none-elf-ld` (GNU ld 2.44), and
  add a host post-link check in `scripts/uboot_vm_build.py` (+ the same
  check in `scripts/build-boot-bin.sh`) enforcing `image_size >= file size`.
  Rebuilt U-Boot: 698,072 bytes, SHA-256 `70b1abfa…a2a9`, `image_size=0x11c110`;
  ELF symbols/sections in `tests/logs/uboot-gnu-ld-inspect-2026-12-31.log`.

## 6. Physical hardware testing policy (not yet applicable)

Physical testing on the MacBook Air M1 will only happen when **all** of the
following hold:

1. The user has given explicit approval for the specific test.
2. A written recovery plan exists (macOS recovery/DFU, how to restore the
   existing boot payload, which partitions are touched and which are not).
   Draft: `docs/RECOVERY.md` (not yet executed); serial capture plan:
   `docs/SERIAL_CAPTURE.md`.
3. A bootable medium / payload has been built and verified as far as
   possible without touching the machine (e.g. m1n1/U-Boot artifacts
   inspected, hashes recorded).
4. The test is read-only by default: no writes to the internal SSD until a
   read-only boot and hardware detection have been captured over serial.
5. The test is designed to capture serial console output without relying on
   the internal display or keyboard.

Every physical test will get its own log under `tests/logs/` (prefix
`hw-`), and `docs/HARDWARE_SUPPORT.md` will be updated from those logs only.

## 7. Planned additional tests (future milestones)

| Milestone | Test | Level |
|---|---|---|
| 2 | Build m1n1 / U-Boot `apple_m1_defconfig` at pinned revisions; record artifacts + hashes (m1n1 built on host 2026-12-30; U-Boot built in FreeBSD VM 2026-12-31 with GNU ld after `ld.lld` image-header rejection) — **done**; booting U-Boot still pending | L0/L1 |
| 2 | Build/validate Apple DTBs (`t8103-j313.dtb` for MacBook Air M1; 51 Mac DTBs built 2026-12-31) and DT validation/fixup script; `boot.bin` assembled and validated by `make check-boot` (m1n1 scanner emulation + ESP/GPT/FAT checks) — **done** 2026-12-31 (`tests/logs/boot-chain-static-2026-12-31.log`) | L1 |
| 2 | Static Apple DTB preflight (`make check-dtb`, `scripts/check-apple-dtb.sh`): preboot pass + synthetic ready pass + negative stdout-path rewrite check — **done** 2026-12-31 (`tests/logs/apple-dtb-preflight-2026-12-31.log`); actual m1n1/U-Boot DT still to be captured | L1 |
| 2 | Host-side post-m1n1/U-Boot DTB fixup simulation (`make simulate-dtb`, `scripts/simulate_apple_dtb.py`): modelled memory/framebuffer/CPU-release transform passes `ready`; modelled U-Boot stdout-path rewrite fails as expected — **done** 2026-12-31 (`tests/logs/apple-dtb-sim-2026-12-31.log`); synthetic values, actual m1n1/U-Boot DT still to be captured | L1 |
| 2 | Console override mitigation test (`make vm-fdt-console`): rewritten `stdout-path` + `hw.fdt.console` — **done** 2026-12-31 (QEMU `virt`; `tests/logs/vm-fdt-console-15.2.log`, `vm-fdt-console-negative-15.2.log`); Apple node path still needs hardware capture | L3 |
| 2 | RAM-root ESP bring-up image (`make native-image`, `make vm-bringup`): ESP-only layout, preloaded `md_image` root, static init + rescue shell — **done** 2026-12-31 (QEMU `virt` only; `tests/logs/vm-bringup-15.2.log`); Apple image assembled but not booted | L2/L3 |
| 2 | Boot FreeBSD `loader.efi` + kernel under QEMU with an explicit `-dtb` (FDT attach path instead of ACPI) — **done** 2026-12-31 (`make vm-fdt`, `tests/logs/vm-fdt-15.2.log`; QEMU DT, not Apple DT) | L3 |
| 3 | Unit-test ANS2 boot-decision, TCB/queue and NVMe admin/identify helpers (with fake register window, TCB arrays and fake admin-queue controller model) in VM — **done** 2027-01-01 (`make vm-ans-unit`, T34, `tests/logs/ans-desc-unit-2027-01-01.log`, 1328 checks; fake registers/model only, no hardware/driver path); opt-in RTKit boot/reset and admin/identify probe implementations are wired but unexecuted, physical validation requires approval | L3 |
| 4 | Boot FreeBSD + `vt_simplefb` with a synthetic `/chosen` `simple-framebuffer` node in QEMU — **done** 2026-12-31 (`make vm-simplefb`, `tests/logs/vm-simplefb-15.2.log`; synthetic DT only) | L3 |
| 4-6 | Physical M1: serial-first bring-up, read-only storage probe, then installer tests | L4 (approval required) |
