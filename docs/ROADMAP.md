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
- [x] Build a clean "SiliconBSD bootable VM image" (qcow2 + raw) from the built world/kernel and boot it: `scripts/build_vm_image.py` / `make clean-image` cleans a disposable overlay of the build disk (`/usr/src`, `/usr/obj`, logs removed, free blocks zeroed) and exports sparse qcow2 + raw baselines; both boot under QEMU/HVF snapshot with built kernel SHA-256 `402af02a…d50b3` and no source/obj (`tests/logs/vm-clean-manifest.txt`, `vm-clean-image-2026-12-31.log`, `vm-clean-qcow2-15.2.log`, `vm-clean-raw-15.2.log`, T18). Baseline is still FreeBSD userland with stale pkgbase DB, not a SiliconBSD Base installer.
- [ ] Evaluate Apple Virtualization.framework as an alternate backend (optional, QEMU/HVF already works).

Acceptance (Milestone 1): reproducible scripts exist; unmodified FreeBSD
ARM64 kernel and world build; bootable arm64 VM image exists; the VM boots
actual FreeBSD; serial console logged; procedures documented; Git contains
docs + infrastructure.

## Milestone 2 — Apple Silicon boot architecture (in progress)

- [x] Build m1n1 on the host (Homebrew LLVM, per m1n1 README) and record output (`tests/logs/host-boot-assets-build-2026-12-30.log`).
- [x] Build Asahi U-Boot (`apple_m1_defconfig`) in a FreeBSD arm64 VM (`scripts/uboot_vm_build.py`); PASS `rc=0` on 2026-12-31 with GNU ld (`aarch64-none-elf-binutils`), `u-boot-nodtb.bin`/`u-boot.bin` 698,072 bytes SHA-256 `70b1abfa…a2a9`, ARM64 Image `image_size=0x11c110 >= 0xaa6d8`. An earlier FreeBSD `ld.lld` link (695,136 bytes, `image_size=0x80000 < 0xa9b60`) was rejected because m1n1 `load_kernel()` asserts `size <= image_size` and `.bss` was misplaced at address 0; the script now enforces the header size check. Host macOS build remains impossible (Mach-O linker cannot link ELF host-tool `__start_*`/`__stop_*` symbols). Evidence: `tests/logs/uboot-vm-build-2026-12-31.log`, `uboot-build-2026-12-31.log`, `uboot-gnu-ld-inspect-2026-12-31.log`. **Compile/link only — not booted.**
- [x] Assemble `boot.bin` = `m1n1.bin` + sorted Apple DTBs + `u-boot-nodtb.bin.gz` with the real GNU-ld U-Boot artifact (`scripts/build-boot-bin.sh`); 9,604,294 bytes SHA-256 `8696e451…2e09`; payload structure validated on host (`tests/logs/boot-bin-assembly-2026-12-31.log`, manifest `boot-bin-manifest-2026-12-31.txt`). Added `scripts/validate-boot-artifacts.py` / `make check-boot`: emulates m1n1 payload scanning + `apple,j313` DTB selection, gzip U-Boot + ARM64 Image `image_size` assertion, GPT/CRC/FAT32/`loader.conf`/m1n1 payload checks on both ESP images (`tests/logs/boot-chain-static-2026-12-31.log`, T17). **Not installed or booted.**
- [~] Generate a FreeBSD-specific DT from Asahi DTS with required properties verified; `scripts/build-dtb.sh` builds `t8103-j313.dtb` from Asahi and FreeBSD DTS sources and checks `/chosen/stdout-path` + simple-framebuffer compatibility (`tests/logs/host-boot-assets-build-2026-12-30.log`); `scripts/build-dtb-all.sh` builds 51 Apple Mac DTBs (`t6*`, `t81*`) into `build/dt/apple/`. Added `scripts/check-apple-dtb.sh` / `make check-dtb` (preflight pass on preboot DTB, synthetic ready pass, negative test for U-Boot `stdout-path=/chosen/framebuffer` rewrite; `tests/logs/apple-dtb-preflight-2026-12-31.log`); `make check-boot` independently confirms the `apple,j313` DTB embedded in `boot.bin` matches `t8103-j313.dtb`. Added `scripts/simulate_apple_dtb.py` / `make simulate-dtb`: host-side model of m1n1 `dt_set_memory`/`dt_set_fb`/CPU-release fixups produces a DTB passing `ready` validation, and the modelled U-Boot `stdout-path` rewrite fails as expected (`tests/logs/apple-dtb-sim-2026-12-31.log`, T21; synthetic values, no m1n1/U-Boot execution). Remaining: capture/validate the actual post-m1n1/U-Boot DT (needs boot) and wire any required loader fixups; no hardware validation yet.
- [x] Validate FreeBSD `loader.efi` + kernel boot with a QEMU `virt` DT (FDT attach path): `make vm-fdt` (`scripts/vm_fdt_test.py`) boots with QEMU-generated DTB + `acpi=off`; loader prints `Using DTB provided by EFI`, kernel attaches `ofwbus0`, `simplebus0`, GICv3, PL011 `uart0`, generic timer and OFW PCI (`pci0: <OFW PCI bus>`), `acpi_count=0`. Evidence: `tests/logs/vm-fdt-15.2.log`. This validates the FreeBSD FDT plumbing on virtual hardware only, with a QEMU DTB, not an Apple DT.
- [~] Document FreeBSD kernel handoff (UEFI config table / `fdt` loader commands) and DT handoff from U-Boot. QEMU validation established: `-dtb` alone with ACPI enabled still boots FreeBSD via ACPI (EDK2 does not expose the EFI FDT table to loader); `acpi=off` exposes FDT; loader passes `MODINFOMD_DTBP`; kernel chooses ACPI when both exist unless `kern.cfg.order="fdt"`. Source review added: m1n1 jumps to U-Boot at its own EL; U-Boot `ft_board_setup()` rewrites `/chosen/stdout-path` to `/chosen/framebuffer` when not at EL1; `apple_m1_defconfig` lacks `CONFIG_GENERATE_ACPI_TABLE`, so U-Boot `efi_install_fdt()` should install the m1n1-provided FDT in the EFI config table; m1n1 `dt_set_fb()` fills `/chosen/framebuffer` and `/reserved-memory/framebuffer@<base>`. Remaining: verify these on Apple hardware.
- [x] Validate FreeBSD console override for a non-serial `stdout-path` (`make vm-fdt-console`, `scripts/vm_fdt_console_test.py`): rewritten QEMU DTB (`/pl011@9000000` → `/pl031@9010000`) boots with `hw.fdt.console="/pl011@9000000"` in disposable `/boot/loader.conf` (PL011 console restored, `kenv` set, `acpi_count=0`); without the override the kernel emits no serial banner. QEMU `virt` only; `tests/logs/vm-fdt-console-15.2.log`, `vm-fdt-console-negative-15.2.log`.
- [x] Build and validate a RAM-root ESP bring-up image in QEMU `virt` FDT-only mode: `scripts/build_native_image.py` builds a 32 MiB UFS2 `root.img` with static bring-up init + `/rescue/sh`, a host-built GPT/FAT32 ESP with `loader.efi`, locally built kernel and Lua loader support; `make vm-bringup` boots it with `acpi=off` and verifies `ofwbus0`, PL011 console, `md0` preloaded root, read-only `/dev/md0`, init banner, rescue shell and clean poweroff (`tests/logs/vm-bringup-15.2.log`, `tests/logs/native-bringup-manifest.txt`). Apple `j313` variant with `hw.fdt.console="/soc/serial@235200000"` and `/m1n1/boot.bin` is built host-side only; **not booted or installed**.
- [~] Prepare a recovery plan and native test image; request explicit user approval before any physical boot change. RAM-root test image is built and QEMU-validated; recovery plan (`docs/RECOVERY.md`) and serial-capture plan (`docs/SERIAL_CAPTURE.md`) written 2026-12-31; explicit user approval and read-only target inventory are still pending. No physical ESP/disk/NVRAM/boot config has been touched.
- [?] First physical boot of unmodified FreeBSD ARM64 kernel on MacBook Air M1 (requires user approval; not before all above).

## Milestone 3 — Basic platform support (in progress)

- [~] Native RTKit + SART + ASC mailbox core (`apple,asc-mailbox`, `apple,sart`).
  * [x] SART DMA filter ported to FreeBSD (`drivers/soc/apple_sart/`,
    MIT option of Asahi `sart.c`) with v0/v2/v3 register layouts, protected
    entry preservation and shutdown clearing; builds and `kldload`/
    `kldunload`s in snapshot QEMU `virt` (T19, `tests/logs/driver-sart-vm-build-2026-12-31.log`).
    **Compile + module load/unload only**; no SART device exists in QEMU so
    probe/hardware I/O was not exercised. Attach now calls
    `apple_pmgr_power_on_consumer()` with a `MODULE_DEPEND` on `apple_pmgr`
    (T24), but the call is unexecuted and domains are not powered off on
    detach.
  * [x] ASC/T8015/M3 mailbox driver ported to FreeBSD
    (`drivers/soc/apple_mailbox/`, MIT option of Asahi `mailbox.c`):
    ASC/T8015/M3 registers, A2I/I2A FIFOs, `recv-not-empty` IRQ handler,
    RX callback, polled TX with 500 ms timeout. Builds and `kldload`/
    `kldunload`s alongside SART in QEMU `virt` (T20,
    `tests/logs/drivers-vm-build-2026-12-31.log`). **Compile + module
    load/unload only**; no mailbox node exists in QEMU, so probe/attach,
    MMIO, IRQ and FIFO paths are unexecuted; attach calls
    `apple_pmgr_power_on_consumer()` with a `MODULE_DEPEND` on `apple_pmgr`
    (T24, unexecuted; no power-off on detach), and no runtime PM yet.
  * [x] Native RTKit core ported to FreeBSD
    (`drivers/soc/apple_rtkit/`, MIT option of Asahi `rtkit.c` +
    `rtkit-crashlog.c`): protocol v11-v12 management, endpoints, power
    states, syslog/iOS-log/ioreport/crashlog, ordered RX taskqueue,
    mutex/condvar completions, consumer callbacks. Builds and
    `kldload`/`kldunload`s after `apple_mailbox` in QEMU `virt` (T22,
    `tests/logs/drivers-vm-build-rtkit-2026-12-31.log`). **Compile +
    module load/unload only**; no RTKit node exists in QEMU, so protocol,
    shmem/buffer requests and crash handling are unexercised; RTKit is a
    library with no own PMGR handling (consumers must power their domains);
    `rtkit-helper` not ported; SMC core below is the first consumer, and the
    ANS2 driver supplies ops/shmem callbacks and creates an RTKit instance
    only after an explicit opt-in `dev.apple_ans.<unit>.boot=1` write
    (unexecuted); DCP/ACIO consumers do not exist; not hardware-tested.
  * [x] Wire SART region allocation into the ANS2 foundation's RTKit
    `shmem_setup`/`shmem_destroy` callbacks (`drivers/storage/apple_ans/`)
    using coherent single-segment busdma memory and
    `apple_sart_add_allowed_region()`/`apple_sart_remove_allowed_region()`.
    **Unexecuted**: an RTKit instance is created only by the explicit opt-in
    boot sysctl (below) and QEMU `virt` has no ANS2/SART node; compile +
    module load/unload only (T33,
    `tests/logs/drivers-vm-build-ans-2027-01-01.log`).
  * [ ] Validate SART region allocation with a live ANS2/RTKit boot path on
    physical hardware.
- [~] Native PMGR power-domain driver (needed by PCIe/USB/DCP/ANS).
  * [x] PMGR pwrstate/reset module ported to FreeBSD
    (`drivers/soc/apple_pmgr/`, MIT option of Asahi `pmgr-pwrstate.c`):
    pwrstate on/off/status, `PS_MIN`, force-disable/force-reset, always-on,
    externally-clocked, auto-PM, multi-parent `power-domains` recursion,
    `hwreset` OFW provider and phandle/consumer helpers. Builds and
    `kldload`/`kldunload`s alongside the other SoC modules in QEMU `virt`
    (T23, `tests/logs/drivers-vm-build-pmgr-2026-12-31.log`). **Compile +
    module load/unload only**; no PMGR node exists in QEMU, so probe/attach,
    syscon register access, power transitions, parent recursion and reset
    handling are unexecuted; not hardware-tested.
  * [x] Wire SART and mailbox attach to `apple_pmgr_power_on_consumer()`
    with `MODULE_DEPEND(..., apple_pmgr, 1, 1, 1)`; builds and loads in
    dependency order in QEMU `virt` (T24,
    `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`). **Unexecuted**
    in VM (no SART/mailbox/PMGR nodes); no power-off on detach; not
    hardware-tested.
  * [~] Wire remaining PMGR helpers into RTKit consumers (ANS2/DCP/ACIO) and
    future PCIe/USB/DCP/ANS consumers; validate on physical hardware.  The
    ANS2 driver (`drivers/storage/apple_ans/`) calls
    `apple_pmgr_power_on_consumer()` for its `ans`/`apcie0` domains and
    acquires its PMGR reset handle at attach; reset assert/deassert happens
    only via the explicit opt-in boot/reset path (unexecuted in VM and not
    hardware-tested).  DCP/ACIO consumers not started.
  * Not ported: `apple-pmgr-misc.c` (only t6000/t6020 compatibles, not M1)
    and cpufreq/cpuidle.
- [~] Native DART driver (bypass first, then page tables).
  * [x] Bypass/disable foundation `drivers/soc/apple_dart/`: independent
    BSD-2-Clause reimplementation for `apple,t8103-dart`,
    `apple,t8103-usb4-dart`, `apple,t6000-dart`, `apple,t8110-dart`;
    parameter discovery, PMGR power-on, lock detection, unlocked reset,
    shared fault IRQ handler, exported bypass/disable API and per-device
    sysctls; no page tables or busdma/IOMMU integration yet. Builds and
    `kldload`/`kldunload`s in QEMU `virt` (T25,
    `tests/logs/drivers-vm-build-dart-2026-12-31.log`). **Compile + module
    load/unload only**: no DART/PMGR node exists in VM, so probe/attach,
    MMIO/PMGR/reset/IRQ/bypass paths are unexecuted; not hardware-tested.
    Host-side static DTB audit `make check-dart` (T26,
    `tests/logs/dart-dtb-audit-2026-12-31.log`) finds 22 `apple,t8103-dart`
    nodes in `t8103-j313.dtb` (16 enabled, 6 disabled): 14 enabled are `/soc`
    simple-bus children (8 distinct PMGR pwrstate phandles, 2 without
    power-domains), 2 enabled are nested under ACIO `cio@...` nodes and are
    not reachable by current simplebus attachment.  Loading the module on a
    live system resets unlocked DARTs and blocks DMA (TCR=0) until bypass or
    translation is programmed — do not load it on hardware with active DART
    consumers yet.
  * [ ] Add ACIO/simple-bus bridge or ofwbus attachment so the 2 nested USB4
    `cio@.../iommu@a80000` DART nodes become devices; not done.
  * [ ] DART page-table translation (T8020/T6000/T8110 formats, locked DART
    handoff, TLB management), busdma/IOMMU integration and per-consumer
    stream binding (DCP, DWC3/PCIe; ANS2 uses SART, not DART, on T8103);
    validate on hardware.
  * [ ] Wire DART bypass into a first consumer (after PMGR/PMGR-domain and
    SART/mailbox bring-up); not done.
- [ ] Native Apple PCIe host driver (`apple,pcie`) exposing ECAM + MSI.
- [~] Native ANS2 storage driver (`apple,t8103-nvme-ans2`) read path in isolated VM test, then hardware read-only.
  * [x] Host-side static DTB audit `make check-ans` (`scripts/audit_ans_dtb.py`,
    T32, `tests/logs/ans-dtb-audit-2027-01-01.log`): one enabled
    `/soc/nvme@27bcc0000` node with `nvme`/`ans` windows, SART phandle
    `0xa4` (not DART), mailbox phandle `0xa3`, PMGR domains `ans2`/`apcie_st`
    and reset phandle `0x79`, DT order and required load order.
  * [x] `drivers/storage/apple_ans/` foundation (independent BSD-2-Clause
    implementation from hardware/register/NVMe facts; no GPL code copied):
    conservative attach (PMGR power-on, `nvme`/`ans` mapping, IRQ resource
    allocation without handler, SART/mailbox/PMGR-reset resolution),
    diagnostic sysctls, RTKit `shmem_setup`/`shmem_destroy` callbacks via
    coherent busdma + SART allow-list.  **Attach performs no RTKit
    init/boot/wake/shutdown, no reset assert/deassert and no register
    writes**; queue/NVMMU/TCB programming exists only behind the opt-in
    admin/identify probe below; no interrupt handler and no IO queue or
    disk/namespace attachment.  Builds and loads/unloads in QEMU `virt`
    (T33, `tests/logs/drivers-vm-build-ans-2027-01-01.log`); no hardware
    path executed; not hardware-tested.  The opt-in boot/reset path below
    is only triggered by an explicit sysctl write.
  * [x] Pure boot/TCB/queue and NVMe admin/identify helpers
    (`apple_ans_desc.h`) and userland unit harness with fake NVMe registers
    and a fake admin-queue controller model in the FreeBSD build VM
    (`make vm-ans-unit`, `scripts/ans_desc_test_vm.py`, T34,
    `tests/logs/ans-desc-unit-2027-01-01.log`): 1328 checks pass for boot
    status/action decisions, T8103 setup values, TCB layout/clearing/DMA
    flags, per-tag/per-queue isolation, admin 0..1 / IO 2..63 tag ranges,
    64-tag bounds, admin depth-2/IO depth-64 completion phase wrap, NVMMU
    invalidation, NVMe CC/CAP/CSTS helpers, SQE builders, one-/two-page PRP
    pairs, identify string/namespace parsing, active namespace list
    selection, and a simulated controller enable/admin queue/identify/
    create/delete/error sequence with CQ doorbell and TCB invalidation.
    Corrects the TCB geometry to a
    per-queue 64-slot `0x2000` array at `0x80` pitch (U-Boot's
    `0x4000`/count-127 discrepancy documented).  **Fake-register/
    controller-model unit test only** — helpers are not wired into attach;
    no Apple MMIO, busdma, SART, IRQ or hardware path executed; not
    hardware-tested.  The boot helpers drive the opt-in boot path and the
    queue/NVMe helpers drive the opt-in admin/identify probe.
  * [x] Explicit opt-in RTKit boot/reset path: write 1 to
    `dev.apple_ans.<unit>.boot` lazily creates RTKit, rejects crashed RTKit,
    cleanly shuts down a running RTKit before reset, asserts PMGR reset,
    calls `apple_rtkit_reinit()`, deasserts reset, sets coprocessor `RUN`
    and calls `apple_rtkit_boot()`, or uses `apple_rtkit_wake()` without
    resetting when CPU `RUN` is already set; polls boot status for
    `0xde71ce55` every 1 ms up to 1000 ms; rejects writes other than 1;
    detach shuts down/clears `RUN`/frees an RTKit instance created by the
    path.  Pure status/action helpers unit-tested in T34.  **Not triggered
    by attach, and not executed in VM or on hardware** (QEMU `virt` has no
    ANS2); compile + module load/unload T33 only.  No interrupt handler or
    IO queue/disk attachment.
  * [x] Explicit opt-in admin queue/controller init and read-only
    Identify Controller/Active Namespace List/Identify Namespace probe:
    write 1 to `dev.apple_ans.<unit>.probe` after `boot=1` (requires
    running non-crashed RTKit and boot status `0xde71ce55`; refuses an
    already-enabled controller; checks CAP MPSMIN/depth).  Allocates
    coherent page-aligned busdma admin SQ (depth 2), admin CQ (depth 2),
    `0x2000` TCB array and 4096-byte identify buffers, registers/removes
    them in SART; programs U-Boot/Linux T8103 registers (`UNKNOWN_CTRL`
    clear `PRP_NULL_CHECK`, `MODESEL=0`, `LINEAR_SQ_CTRL=1`,
    `MAX_PEND_CMDS=64|64<<16`, `NVMMU_NUM_TCBS=63`, `AQA=0x00010001`,
    ASQ/ACQ and NVMMU ASQ TCB bases, `CC=EN|IOSQES=6|IOCQES=4|MPS=0`) and
    polls `CSTS.RDY` (fatal check, 5 s); submits read-only Identify
    Controller (CNS=1), Active Namespace List (CNS=2) and Namespace
    (CNS=0, first active id) via the unit-tested helpers with tag 0,
    DMA sync, `LINEAR_ASQ_DB` doorbell, polled CQ (`apple_ans_cqe_take`,
    100 us/5 s), `NVMMU_TCB_INVAL`/`TCB_STAT` invalidation, `ACQ_DB`,
    CID/status checks and identify parsing into read-only sysctls
    (`nvme_cc`, `nvme_csts`, `probe_result`, `last_cqe_status`, `ctrl_*`,
    `nsid`, `ns_nsze`, `ns_lba_size`, `ns_capacity`); disables controller
    and frees SART/DMA buffers on failure, detach and before
    boot/reset.  **No interrupt handler, IO queue, read/write command or
    disk attachment; unexecuted in VM and on hardware** (T33 compile/load
    only, helpers unit-tested in T34).
  * [ ] Validate the opt-in RTKit boot and read-only admin/identify probe
    on physical M1 with user approval, then implement IO queue creation,
    NVMMU TCB IO submission, interrupt handling, disk attachment and
    writable root.
- [ ] Native DWC3 glue (`apple,t8103-dwc3`) + ATC PHY for USB3 on Type-C ports; external USB keyboard/storage.
- [~] Native SMC driver (`apple,smc`): core key protocol and read-only hwmon
  cell done; other cells remain.
  * [x] SMC core `drivers/soc/apple_smc/` (MIT option of Asahi
    `macsmc.c`/`macsmc.h`): RTKit endpoint `0x20` init over the mailbox,
    `sram` shared-memory callback, key read/write/RW, key-by-index
    enumeration, key info, key-exists, notifications logging, sequence-id
    reply correlation, crash handling, sysctls and an `ofw_bus` child-device
    framework (per-child devinfo, generic OFW getters,
    `bus_child_pnpinfo`/`bus_get_device_path`, exported
    `apple_smc_get_handle()`, children deleted first on detach). Builds and
    `kldload`/`kldunload`s after `apple_mailbox` in QEMU `virt` (T28,
    `tests/logs/drivers-vm-build-smc-2026-12-31.log`; final T31 log
    `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`).
    **Compile + module load/unload only**: no SMC/RTKit/mailbox/PMGR node
    exists in VM, so probe/attach, MMIO, RTKit setup, SRAM mapping, child
    device creation/attachment, protocol commands and sysctls are
    unexecuted; not hardware-tested. Host-side static DTB audit
    `make check-smc` (T27, `tests/logs/smc-dtb-audit-2026-12-31.log`) finds
    one `/soc/smc@23e400000` node with `smc`/`sram` windows and mailbox
    phandle 0x89 -> `/soc/mbox@23e408000`, and warns that the SMC node
    precedes its mailbox sibling in DT order (no deferred probe; load
    `apple_mailbox` first).
  * [x] SMC hwmon sensor cell `drivers/soc/apple_smc_hwmon/` (MIT option of
    Asahi `drivers/hwmon/macsmc-hwmon.c`): child device matched by
    `apple,smc-hwmon` under `apple_smc` (`MODULE_DEPEND` on `apple_smc`);
    DT `current-*`/`power-*`/`temperature-*`/`voltage-*`/`fan-*` sensors
    become read-only `dev.apple_smc_hwmon.<unit>.<name>` sysctl nodes with
    optional `label` and Linux hwmon units (`flt `/`ioft` conversions,
    absent keys skipped); fan `input`/`minimum`/`maximum`/`target` exposed
    read-only, upstream `fan_control` writes intentionally not ported.
    Static `make check-smc` audit (T29,
    `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`) validates 11 sensors
    on `t8103-j313` (`current=1`, `power=4`, `temp=4`, `voltage=2`; no fan
    nodes). Builds and `kldload`/`kldunload`s after `apple_smc` in QEMU
    `virt` (T30 initial log
    `tests/logs/drivers-vm-build-smc-hwmon-2026-12-31.log`; final T31 log
    `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`).
    **Compile + module load/unload only**: no SMC node in VM, so child
    attach, sensor registration, sysctl reads, key lookups and
    FLT/IOFT conversions are unexecuted; not hardware-tested.
  * [ ] Remaining SMC child cells: `apple,smc-gpio`, `apple,smc-reboot`
    (poweroff/reboot), `apple,smc-rtc`; fan-control writes and a real hwmon
    consumer interface are not implemented.
  * [ ] SMC atomic mode (`enter_atomic`/`write_atomic`) required for safe
    poweroff/reboot; consumer notification API.
  * [ ] Deferred-probe/attach-order handling for built-in SMC-before-mailbox
    DT order; validate SMC core and cells on physical hardware.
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
