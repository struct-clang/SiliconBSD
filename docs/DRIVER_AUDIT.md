# SiliconBSD — Hardware & Driver Audit

Status: living document, last reviewed 2026-12-31.
Target machine: **MacBook Air (M1, 2020)** — Apple M1 (`T8103`), board `j313`.

This document inventories every hardware block relevant to SiliconBSD Base and
records: what Asahi Linux has, what FreeBSD 15.2 already has, which Linux
APIs are required, whether LinuxKPI covers them, and the chosen integration
approach. "Status" uses the project status vocabulary (see README).

---

## 1. Inventory summary

| # | Subsystem | Asahi reference (`AsahiLinux/linux` `asahi`) | FreeBSD 15.2 (verified in `src.txz`) | Approach | Status |
|---|---|---|---|---|---|
| 1 | CPU bring-up / SMP / timers | `arch/arm64` + `irq-apple-aic.c` | FIQs, spin-table, M1/M2 part IDs, AIC v1, FIQ timer, `std.apple` | Reuse FreeBSD arm64 + AIC; validate in Milestone 2 | Researching |
| 2 | Interrupt controller (AIC v1) | `drivers/irqchip/irq-apple-aic.c` | `sys/arm64/apple/apple_aic.c` (`apple,aic`) | Already upstream; test on hardware later | In upstream (not hardware-tested) |
| 3 | Interrupt controller (AIC v2) | same (t602x multi-die) | none (v1 driver has untested die scaffolding) | Not needed for M1; future | Not researched |
| 4 | UART (serial console) | `tty/serial/samsung_tty.c` (s5l) | `sys/arm64/apple/exynos_uart.c` (`apple,s5l-uart`) | Already upstream | In upstream (not hardware-tested) |
| 5 | Watchdog / reset | `drivers/watchdog/apple_wdt.c` | `sys/arm64/apple/apple_wdog.c` (`apple,wdt`) | Already upstream | In upstream (not hardware-tested) |
| 6 | GPIO / pinctrl | `drivers/pinctrl/pinctrl-apple-gpio.c` | `sys/arm64/apple/apple_pinctrl.c` (`apple,pinctrl`) | Already upstream (no GPIO IRQs) | In upstream (not hardware-tested) |
| 7 | DART IOMMU | `drivers/iommu/apple-dart.c` (GPL-2.0-only) | none | Native FreeBSD `apple_dart` module in `drivers/soc/apple_dart/` (independent reimplementation from register interface, no code copied); bypass/disable foundation only, no page tables, no busdma | Compiles; Tested in VM (module load/unload only) |
| 8 | Internal storage (ANS2 NVMe) | `drivers/nvme/host/apple.c` (GPL-2.0) + `soc/apple/{rtkit,sart}.c` | PCI NVMe only (T2 quirks); no ANS platform driver | Native FreeBSD `apple_ans` foundation in `drivers/storage/apple_ans/` (independent BSD-2-Clause reimplementation from hardware behaviour/register facts; no GPL code copied) reusing PMGR/SART/mailbox/RTKit primitives; conservative attach + RTKit shmem callbacks + diagnostics + explicit opt-in RTKit boot/reset path (unexecuted) + explicit opt-in admin queue/controller init and read-only identify probe using pure helpers (unexecuted on hardware); pure boot/TCB/queue/NVMe admin+identify helpers with a fake-controller model test; no IO queue/disk yet; FreeBSD NVMe core for later queues | Compiles; Tested in VM (module load/unload only, QEMU virt); static `make check-ans` DT audit; userland fake-register descriptor/NVMe helper unit test in VM (`make vm-ans-unit`, T34) |
| 9 | PCIe host bridge | `drivers/pci/controller/pcie-apple.c` | `pci_host_generic_fdt.c` lacks `apple,pcie`; no Apple host driver | Native FreeBSD host driver (ECAM core + Apple init + MSI) | Not implemented |
| 10 | USB3 / USB-C (DWC3 + ATC PHY) | `usb/dwc3/dwc3-apple.c`, `phy/apple/atc.c`, `dptx.c` | `dwc3.c` core + Rockchip/Allwinner glue; no ATC PHY | Native glue driver + USB PHY/Type-C work | Not implemented |
| 11 | Thunderbolt / USB4 | `drivers/thunderbolt/apple.c` + Linux Thunderbolt/USB4 core | none | Research only; depends on a USB4 subsystem that does not exist in FreeBSD | Not implemented (blocked on subsystem) |
| 12 | Internal keyboard | `hid/spi-hid/spi-hid-apple-*.c` + `spi/spi-apple.c` | `spibus`, `hidbus`, `hkbd`; no Apple SPI driver / SPI-HID | Port `spi-apple` + SPI-HID transport to `spibus`/`hidbus` | Not implemented |
| 13 | Trackpad | same SPI-HID stack | `hmt` exists for HID multitouch; no SPI-HID | Port SPI-HID + HID multitouch quirks | Not implemented |
| 14 | Display / TTY | `gpu/drm/apple/dcp.c` + IOMFB; or m1n1 framebuffer | `vt(4)` + `simplefb` (FDT `simple-framebuffer`) | Phase 1: simple framebuffer handoff from m1n1/U-Boot; Phase 2: native DCP | Not implemented |
| 15 | SMC / reboot / sensors / RTC | `mfd/macsmc.c`, `rtc-macsmc.c`, `macsmc-hwmon.c`, reboot | none | Native FreeBSD `apple_smc` core module (`drivers/soc/apple_smc/`, MIT option of Asahi `macsmc.c`/`macsmc.h`) with an `ofw_bus` child-cell framework, plus `apple_smc_hwmon` sensor child module (`drivers/soc/apple_smc_hwmon/`, MIT option of Asahi `macsmc-hwmon.c`); read-only sensor sysctls, no fan-control writes; RTC/reboot/GPIO cells and atomic mode not ported | Compiles; Tested in VM (kldload/kldunload only, QEMU virt, no hardware probe; static `make check-smc` audit for SMC DT and hwmon sensors) |
| 16 | SPMI / PMIC / regulators / battery | `spmi/spmi-apple-controller.c`, PMIC drivers | none | Native SPMI controller + regulator framework work | Not implemented |
| 17 | PMGR power states / reset, cpufreq / cpuidle | `pmdomain/apple/pmgr-pwrstate.c` (dual GPL-2.0-only/MIT); `cpufreq/apple-soc-cpufreq.c`; `soc/apple/apple-pmgr-misc.c` (t6000/t6020 only) | none (no PMGR/cpufreq on Apple) | Native `apple_pmgr` pwrstate + `hwreset` module in `drivers/soc/apple_pmgr/` (reused under MIT with attribution); `apple-pmgr-misc.c` not applicable to M1 and not ported; cpufreq/cpuidle not implemented | Compiles; Tested in VM (kldload/kldunload only, QEMU virt, no hardware probe) |
| 18 | SART DMA address filter | `soc/apple/sart.c` (GPL-2.0-only OR MIT) | none | Native FreeBSD `apple_sart` module in `drivers/soc/apple_sart/` (reused under MIT with attribution); attach calls `apple_pmgr_power_on_consumer()` | Compiles; Tested in VM (kldload/kldunload only, QEMU virt, no hardware probe) |
| 19 | ASC / T8015 / M3 mailbox | `soc/apple/mailbox.c` (GPL-2.0-only OR MIT) | none | Native FreeBSD `apple_mailbox` module in `drivers/soc/apple_mailbox/` (reused under MIT with attribution); attach calls `apple_pmgr_power_on_consumer()` | Compiles; Tested in VM (kldload/kldunload only, QEMU virt, no hardware probe) |
| 20 | RTKit coprocessor IPC core | `soc/apple/rtkit.c`, `rtkit-crashlog.c`, `rtkit-helper.c`, `rtkit-internal.h` (GPL-2.0-only OR MIT) | none | Native FreeBSD `apple_rtkit` module in `drivers/soc/apple_rtkit/` (reused under MIT with attribution); SMC core is the first consumer; `rtkit-helper` not ported; ANS2 supplies ops/shmem callbacks and creates an RTKit instance only after an explicit opt-in `dev.apple_ans.<unit>.boot=1` write (unexecuted); DCP/ACIO consumers not ported | Compiles; Tested in VM (kldload/kldunload only, QEMU virt, no hardware probe) |
| 21 | Ethernet (Mac mini/iMac only) | `stmmac` glue | `bge` mentioned in `std.apple` | Not applicable to MacBook Air; out of scope | Not researched |
| 22 | Wi-Fi (Broadcom) | brcmfmac (upstream) | LinuxKPI `linuxkpi_wlan` exists in base; no arm64 port wiring | Future; LinuxKPI Wi-Fi possible | Not implemented |
| 23 | Bluetooth | hci_bcm (upstream) | none | Future | Not implemented |
| 24 | GPU (AGX) | `gpu/drm/asahi` (Rust, DRM) | none usable on arm64 (DRM ports amd64-only) | Future; see `GPU_ROADMAP.md` | Future |
| 25 | Audio / speakers / mic / camera | ASoC Apple codecs | none | Future | Not implemented |

Legend: "In upstream" means the code exists in FreeBSD 15.2 source and
compiles in `GENERIC`; it has **not** been tested on physical Apple hardware
by this project.

---

## 2. Per-subsystem analysis

### 2.1 Boot, CPU initialization, SMP, timers (Priority 1)

* **Hardware**: Apple M1 `T8103`: 4 performance cores (Firestorm) + 4
  efficiency cores (Icestorm); no EL3; iBoot starts m1n1 at EL2; architected
  generic timer interrupts are routed to FIQ; secondary cores start at an
  RVBAR set through PMGR registers (`/arm-io/pmgr`, CPU start block offset
  `0x54000` on M1) and then spin on a release address.
* **Asahi**: m1n1 `src/smp.c` + `src/cpu_regs.h` + `src/pmgr.c` set RVBAR,
  start secondary cores, provide a spin table and patch `cpu-release-addr` into
  the DT (`src/kboot.c`). U-Boot does not reimplement SMP bring-up; it boots on
  the boot CPU and relies on the DT.
* **FreeBSD 15.2**: has FIQ support, spin-table (`mp_machdep.c` probes
  `enable-method = "spin-table"` and `cpu-release-addr`), Apple CPU part IDs
  (M1/M2), `SOC_APPLE_T8103`, `apple_aic.c` with FIQ-based timers and IPIs.
  PSCI is preferred when present; Apple DT uses spin-table.
* **Required Linux APIs**: none for FreeBSD — this is native arm64 code.
* **Gaps / work**: verify DT handoff preserves `cpu-release-addr` and spin
  table convention from m1n1 through U-Boot; validate `hw.ncpu == 8` on
  hardware; check `kern.cfg.order` and memory map handling; add M3/M4 part
  IDs only when upstream accepts them.
* **Approach**: reuse FreeBSD arm64 + AIC; integrate m1n1/U-Boot in
  Milestone 2.
* **Status**: Researching (source-level audit done; VM baseline tested;
  physical boot not attempted).

### 2.2 Interrupt controller — AIC

* **Hardware**: Apple Interrupt Controller (AIC v1 on T8103): per-IRQ target
  CPU masks, set/clear register pairs, IPI registers (`IPI_SEND`, `IPI_ACK`,
  `IPI_MASK_SET/CLR`), event register (`AIC_EVENT`), EL1 system register IPI
  status. Apple timer interrupts bypass AIC and go straight to FIQ.
* **Asahi**: `drivers/irqchip/irq-apple-aic.c` (supports AIC v1 and v2).
* **FreeBSD**: `sys/arm64/apple/apple_aic.c`, compatible `apple,aic`,
  compiled with `SOC_APPLE_T8103`. Prints `Found %d interrupts, %d die`
  at attach. Fast IPIs use `s3_5_c15_c0_0/1` etc.
* **LinuxKPI**: not applicable (native driver exists).
* **Approach**: keep upstream driver; fix bugs upstream where found; AIC v2 is
  future (M2 Pro/Max and later; not needed for MacBook Air M1).
* **Status**: In upstream (compiles in GENERIC; not hardware-tested).

### 2.3 UART console

* **Hardware**: `apple,s5l-uart` (Samsung-style UART with Apple-specific
  differences); used for the M1 debug serial console (accessible through the
  USB-C debug port on M1 machines with a specialized cable/adapter — verify
  exact requirement) and as `/dev/ttyu0` if exposed via DT `stdout-path`.
* **FreeBSD**: `sys/arm64/apple/exynos_uart.c` (compat `apple,s5l-uart`).
* **Approach**: reuse; ensure U-Boot's DT `/chosen/stdout-path` selects the
  UART node when a serial console is wanted.
* **Status**: In upstream (not hardware-tested).

### 2.4 Watchdog / reset

* **FreeBSD**: `apple_wdog.c` (`apple,wdt`), disarms on attach, provides
  `watchdog(9)` and a reset handler. Note: a proper poweroff likely needs the
  SMC driver/cells (§2.13).
* **Status**: In upstream (not hardware-tested).

### 2.5 GPIO / pinctrl

* **FreeBSD**: `apple_pinctrl.c` (`apple,pinctrl`), ported from OpenBSD;
  provides GPIO get/set, no interrupt support. Used by PCIe PERST and other
  signals once those drivers exist.
* **Gap**: GPIO interrupts (needed by some peripherals, e.g. Type-C/DP alt
  mode, possibly trackpad IRQ? — trackpad uses SPI IRQ via AIC).
* **Status**: In upstream (no IRQ support).

### 2.6 DART IOMMU

* **Asahi**: `drivers/iommu/apple-dart.c` (1787 lines), `GPL-2.0-only`.
  Variants: DART (DMA), DART-DCP, DART-DISP0, DART-DISP1, DART-DCPEXT,
  DART-USB? (check `apple_dart_hw` table). Linux IOMMU framework based.
* **FreeBSD**: no DART driver. `sys/arm64/iommu` is SMMUv3-specific;
  `sys/dev/iommu` provides busdma/iommu domain hooks.
* **LinuxKPI**: none needed/available for IOMMU; porting is native work.
* **Strategy**: Start with "bypass" mode for DARTs that allow it (as planned
  in the original FreeBSD `std.apple` commit, D39823), then implement a proper
  DART driver with page tables for the stream IDs used by consumers such as
  DCP and DWC3.  ANS2 on T8103 uses SART (`apple,sart`), **not** DART: its
  DT node has no DART reference.  Until then, driver DMA must be physically
  contiguous or restricted to RAM the DART can access (check whether bypass
  is enabled by default from iBoot/m1n1 for each DART).
* **Implemented (first stage)**: `drivers/soc/apple_dart/apple_dart.c/.h` /
  `Makefile` — native FreeBSD module for `apple,t8103-dart`,
  `apple,t8103-usb4-dart`, `apple,t6000-dart`, `apple,t8110-dart`.
  Independent reimplementation written for FreeBSD from the hardware
  register interface (the GPL-2.0-only Asahi `apple-dart.c` was used only as
  a register/behaviour reference; no code is copied; project code
  BSD-2-Clause).  Implements parameter discovery (PARAMS1/2; T8110 PARAMS3
  VA/PA widths and PARAMS4 9-bit `NUM_SIDS`), PMGR power-on during attach
  (`MODULE_DEPEND` on `apple_pmgr`, no power-off on detach), 16 KiB MMIO
  validation, lock-bit detection (`CONFIG_LOCK` bit 15 on 0x60 /
  T8110 `PROTECT` 0x200 bit 0 `PROTECT_TTBR_TCR`), unlocked-DART reset
  (TCR=0 on all streams, all TTBR slots cleared, global stream-enable words
  set, error cleared, TLB invalidated using T8020 `STREAM_COMMAND` or
  T8110 per-stream `FLUSH_SID`), shared fault-IRQ ithread
  (T8020/T6000/T8110 fault status/address/stream decoding, error clear,
  `ppsratecheck` logging), bypass/disable exported API and per-device
  sysctls.  Locked DARTs never have TCR/TTBR/protect written; their fault
  IRQ handler still clears error status.  It does **not** implement page
  tables, IOMMU/busdma attachment, per-consumer stream selection, or TLB
  range invalidation yet.  Loading the module on a live system resets every
  unlocked DART it attaches to and blocks DMA on all its streams (TCR=0)
  until bypass/translation is programmed, so it is not yet safe to load on
  hardware with active DART consumers.
* **FreeBSD verification (T25/T26)**: builds with `-Werror` and
  `kldload`/`kldunload`s as the fifth module in snapshot QEMU `virt` (T25,
  log `tests/logs/drivers-vm-build-dart-2026-12-31.log`). **Compile +
  module load/unload only**: QEMU `virt` has no DART/PMGR node, so
  probe/attach, MMIO reads, PMGR power-on, reset, IRQ/fault handling and
  bypass programming have never executed.  Host-side static DTB audit
  `make check-dart` (`scripts/audit_dart_dtb.py`, T26, log
  `tests/logs/dart-dtb-audit-2026-12-31.log`) inspects `t8103-j313.dtb`:
  22 `apple,t8103-dart` nodes, 16 enabled / 6 disabled, all enabled
  simple-bus DARTs have supported compatible, 0x4000 MMIO, interrupt,
  `#iommu-cells` 1/5, no clocks/`apple,dma-range`; 14 enabled DARTs attach
  under `/soc` simple-bus (8 distinct PMGR pwrstate phandles resolve with
  0 cells; 2 have no power-domains), while 2 enabled DARTs are nested under
  `/soc/cio@...` ACIO nodes and are **not** visible to
  `DRIVER_MODULE(apple_dart, simplebus, ...)` until an ACIO/simple-bus
  bridge exists.  No driver or hardware path was executed by this audit; no
  hardware testing.
* **Status**: Compiles; Tested in VM (module load/unload only) — bypass/disable
  foundation; page tables, busdma/IOMMU integration and consumer binding not
  implemented.

### 2.7 Internal storage — Apple ANS2 (Priority 2)

* **Hardware**: Apple's own NVMe-compatible controller ("ANS2") on T8103,
  DT node `apple,t8103-nvme-ans2`. Not a PCI device. It is an RTKit
  coprocessor with:
  * coprocessor control (`APPLE_ANS_COPROC_CPU_CONTROL` 0x44),
  * boot status (`0x1300`, OK = `0xde71ce55`),
  * admin/IO queue doorbells (`0x1004`, `0x100c`),
  * linear SQ registers for T8103 (`0x24908`), NVMMU (`0x28100`),
  * per-command TCBs with NVMMU permission bits and DMA flags,
  * SART (Apple's DMA address filter) to allow buffers the coprocessor/NVMMU
    accesses.  The T8103 DT node references `apple,sart = <&sart>` only; it
    has **no** DART phandle (ANS2 does not use DART on this SoC).
* **Asahi**: `drivers/nvme/host/apple.c` (1831 lines, `GPL-2.0`) + RTKit/SART
  (`drivers/soc/apple/rtkit.c`, `sart.c`, dual MIT). It implements
  `nvme_ctrl_ops` with its own queue handling; on shutdown it stops the
  firmware (matching U-Boot/m1n1 convention that ANS is handed off with
  firmware shut down). No firmware blob is loaded by the driver.
* **FreeBSD 15.2**: `nvme(4)` supports PCI-attached NVMe and Apple T2 ANS2
  quirks (`QUIRK_APPLE_SHARED_CID_SPACE`, `QUIRK_APPLE_NO_ASYNC_EVENT`,
  `QUIRK_APPLE_SINGLE_VECTOR`, `QUIRK_APPLE_IDENTIFY_CNS_BROKEN`), but there
  is no platform/Apple Si driver.
* **LinuxKPI feasibility**: poor. The driver is deeply tied to Linux
  `nvme_ctrl_ops`, blk-mq, dma-mapping, and RTKit. Reusing it via LinuxKPI
  would require porting the NVMe core and blk-mq to FreeBSD's LinuxKPI — not
  practical.
* **Chosen approach**: native FreeBSD driver (`apple_ans` in
  `drivers/storage/apple_ans/`) built on the existing PMGR, SART, ASC
  mailbox and RTKit primitives, with later queue handling modelled on
  FreeBSD `nvme(4)`'s command/completion structures. The explicit opt-in
  RTKit boot/reset sequence and an explicit opt-in admin queue/controller
  init plus read-only Identify Controller/Namespace probe are implemented in
  the foundation but unexecuted; remaining pieces: IO queue creation and
  NVMMU/TCB IO submission, interrupt handling, shutdown convention,
  read/write disk support and namespace/disk attachment.
* **Licensing decision**: independent BSD-2-Clause FreeBSD implementation
  written from the hardware behaviour and register/protocol facts documented
  here, in the NVMe specification and in the GPL-2.0 Asahi `apple.c` /
  GPL-2.0+ U-Boot `nvme_apple.c` (used only as factual references for
  offsets, bit positions, boot-status values and descriptor layout; no code
  copied).  The driver source keeps the BSD-2-Clause SPDX header and states
  the clean-room basis.
* **Testing**: Milestone 1–2: none on hardware.  Static DT audit T32
  (`make check-ans`, `tests/logs/ans-dtb-audit-2027-01-01.log`) validates
  the ANS2 node, SART/mailbox phandles, PMGR domains and reset reference.
  T33 (`tests/logs/drivers-vm-build-ans-2027-01-01.log`) compiles and
  `kldload`/`kldunload`s `apple_ans.ko` in QEMU `virt` only (no ANS2 node,
  so no probe/attach/MMIO/IRQ/SART/DMA path executed); no Apple hardware was
  touched.  T34 (`make vm-ans-unit`,
  `tests/logs/ans-desc-unit-2027-01-01.log`) compiles and runs a userland
  unit test of the pure boot-decision, TCB/queue and NVMe admin/identify
  helpers against fake NVMe registers, TCB arrays and a fake admin-queue
  controller model in the FreeBSD build VM (1328 checks: boot status/action
  decisions, register setup values, TCB layout/clearing/DMA flags,
  tag/queue isolation, admin depth-2 and IO depth-64 CQ phase wrap, NVMMU
  invalidation, NVMe CC/CAP/CSTS helpers, SQE builders, PRP pairs, identify
  string/namespace parsing, active namespace list selection and a simulated
  controller enable/admin queue/identify/create/delete/error sequence with
  CQ doorbell and TCB invalidation).  This is a fake-register/controller-model
  unit test only —
  no Apple MMIO, busdma, SART, IRQ or hardware path executed.  Real
  validation requires physical M1 with user approval (read-only first).
* **Implemented (foundation + descriptor/boot/NVMe helpers + opt-in
  RTKit boot/reset, 2027-01-01)**: `drivers/storage/apple_ans/apple_ans.c`,
  `apple_ans.h`, `apple_ans_desc.h`, `Makefile`.
  Probes enabled `apple,t8103-nvme-ans2` / `apple,nvme-ans2` simple-bus
  nodes; powers `power-domains` via `apple_pmgr_power_on_consumer()`; maps
  the `nvme` (`>= 0x40000`) and `ans` (`>= 0x4000`) `reg-names` windows;
  allocates IRQ resource 0 without a handler; resolves `apple,sart` through
  `apple_sart_from_phandle()`, mailbox via `apple_mbox_get(dev, 0)`, and
  PMGR reset via `hwreset_get_by_ofw_idx(dev, node, 0)`; exposes sysctls
  `nvme_base`, `nvme_size`, `ans_base`, `ans_size`, `irq`, on-demand
  read-only `boot_status`, `coproc_ctrl`, `nvme_cap`, plus `boot_result`,
  `last_boot_status` and the `boot` opt-in action; implements RTKit
  `shmem_setup`/`shmem_destroy` callbacks using coherent single-segment
  busdma memory plus `apple_sart_add_allowed_region()` /
  `apple_sart_remove_allowed_region()`.  `MODULE_DEPEND` on `apple_pmgr`,
  `apple_sart`, `apple_mailbox`, `apple_rtkit`.
  **Attach is still conservative**: no RTKit init, no reset assert/deassert,
  no register writes, no queue/NVMMU/TCB programming (that is only behind
  the opt-in probe described below), no interrupt handler, no namespace/disk
  attachment.  **Explicit opt-in boot/reset**: writing 1
  to `dev.apple_ans.<unit>.boot` lazily calls `apple_rtkit_init()`,
  rejects a crashed RTKit, cleanly shuts down a running RTKit instance and
  clears coprocessor `RUN` before asserting PMGR reset, calls
  `apple_rtkit_reinit()` while reset is held, deasserts reset, sets `RUN`
  and calls `apple_rtkit_boot()`, or calls `apple_rtkit_wake()` without
  reset when `RUN` is already set; polls `boot_status` every 1 ms up to
  1000 ms for `0xde71ce55`; values other than 1 are rejected; detach shuts
  down/clears `RUN`/frees any RTKit instance created by this path.  This
  opt-in path is **not executed** in VM or on hardware.
  `apple_ans.h` records T8103 offsets, boot status `0xde71ce55`, admin
  depth 2, 64 shared tags, 128-byte TCB at `0x80` pitch, per-queue 64-slot
  TCB array (`0x2000` bytes), linear SQ/NVMMU registers, coproc `RUN` bit
  and self-contained standard NVMe controller registers/bit definitions
  (CAP/VS/CC/CSTS/AQA/ASQ/ACQ, CC EN/MPS/SHN/IOSQES=6/IOCQES=4, CSTS
  RDY/CFS/SHST, SQE 64/CQE 16 bytes, identify 4096 bytes, admin
  create/delete SQ/CQ and identify opcodes, CNS 0/1/2); U-Boot's shorter
  TCB uses opposite DMA flag naming (documented and not relied upon) and
  U-Boot's `0x4000`-byte TCB allocation/count 127 differs from the
  64-slot/`0x2000`/count-63 layout used by the Linux driver and m1n1
  tracer (documented; the descriptor helpers follow the 64-slot layout).
  `apple_ans_desc.h` adds pure, unit-testable boot decision and
  TCB/queue helpers plus NVMe controller configuration (CC value/disable/
  shutdown, CAP field decode/depth check, CSTS ready/fatal/shutdown
  status, SQ/CQ byte sizes), 64-byte SQE and 16-byte CQE structs with
  static offset asserts, admin SQE builders (identify, create/delete IO
  CQ/SQ), TCB length mirroring `cdw12[15:0]`, host-write opcode
  classification, one-/two-page PRP pair builder (larger transfers
  rejected), minimal Identify Controller/Namespace structs with static
  offset asserts, ID string NUL/space trimming, namespace LBA-size and
  capacity parsing, CQE status decode/take, and `apple_ans_queue_submit()`
  with shared-tag validation (admin 0..1, IO 2..63) and a helper for the
  first active namespace id from an Identify CNS=2 list; boot helpers drive
  the opt-in boot path and queue/NVMe helpers now drive the opt-in probe.
  **Explicit opt-in admin queue/controller init and read-only identify
  probe** (2027-01-01, `dev.apple_ans.<unit>.probe`, never triggered by
  attach): requires running non-crashed RTKit and boot status `0xde71ce55`,
  refuses an already-enabled controller (`CC.EN`/`CSTS.RDY`), checks CAP
  `MPSMIN==0`/depth, allocates coherent page-aligned single-segment busdma
  buffers for admin SQ depth 2, admin CQ depth 2, the `0x2000` TCB array
  and a 4096-byte identify buffer, registering each in SART; programs
  `UNKNOWN_CTRL` clear `PRP_NULL_CHECK`, `MODESEL=0`, `LINEAR_SQ_CTRL=1`,
  `MAX_PEND_CMDS_CTRL=64|64<<16`, `NVMMU_NUM_TCBS=63`, `AQA=0x00010001`,
  ASQ/ACQ and NVMMU ASQ TCB bases, then `CC=EN|IOSQES=6|IOCQES=4|MPS=0`
  and waits for `CSTS.RDY` (fatal check, 5 s timeout); submits read-only
  Identify Controller (CNS=1), Active Namespace List (CNS=2) and Identify
  Namespace (CNS=0, first active id) via `apple_ans_queue_submit()` with
  tag 0, SQ/TCB DMA sync and `LINEAR_ASQ_DB` doorbell, polls completions
  every 100 us for 5 s through `apple_ans_cqe_take()`, invalidates the TCB
  through `NVMMU_TCB_INVAL`/`NVMMU_TCB_STAT`, rings `ACQ_DB`, validates CID
  and NVMe status, then parses strings/VID/SSVID/NN/SQES/CQES and namespace
  NSID/NSZE/LBA size/capacity into read-only sysctls (`nvme_cc`,
  `nvme_csts`, `probe_result`, `last_cqe_status`, `ctrl_*`, `nsid`,
  `ns_nsze`, `ns_lba_size`, `ns_capacity`).  On failure or detach the
  controller is disabled (`CC.EN=0`, wait `CSTS.RDY=0`) and the SART/DMA
  buffers are removed/freed; the boot/reset path also disables/cleans up
  before resetting.  Still no interrupt handler, IO queue creation,
  read/write commands, namespace/disk attachment or shutdown handler.  All
  probe code paths are **unexecuted** in VM and on hardware.
* **Status**: Compiles; Tested in VM (module load/unload only, QEMU `virt`);
  static DT audit (`make check-ans`, T32); userland fake-register
  descriptor/NVMe helper and fake-controller unit test in VM
  (`make vm-ans-unit`, T34, 1328 checks); not hardware-tested; opt-in RTKit
  boot/reset path, admin/identify probe and NVMe controller/queue paths
  unexecuted.  Next: validate opt-in RTKit boot/reset and read-only
  admin/identify probe on physical M1 with user approval, then IO queues,
  interrupt handling and disk attachment.

### 2.8 PCIe host bridge

* **Asahi**: `drivers/pci/controller/pcie-apple.c` (1012 lines, `GPL-2.0`),
  `apple,pcie` (t8103) and `apple,t6020-pcie`. Hardware is ECAM compatible
  after: power/clock enable, PHY configuration, register pokes, port setup,
  MSI mapping and IRQ handling per port.
* **FreeBSD**: `pci_host_generic_fdt.c` supports `pci-host-ecam-generic` and
  a few vendor variants. The Apple DT node may expose `pci-host-ecam-generic`
  child ranges, but the controller must be brought out of reset and its
  clocks/power/PHY enabled first, so a dedicated driver is required
  (attaching the generic ECAM driver as a child, similar to other vendor
  glue).
* **Dependencies**: clock/reset/power-domain handling for PCIe cores (PMGR),
  GPIO (PERST), phy (PCIe PHY), AIC interrupts, MSI controller (Apple PCIe
  MSI is implemented inside the PCIe block; check `pcie-apple.c` — it uses
  `msi_domain` with a custom MSI chip).
* **Status**: Not implemented.

### 2.9 USB3 / USB-C / DWC3 + ATC PHY

* **Asahi**: `drivers/usb/dwc3/dwc3-apple.c` (523 lines, `GPL-2.0`,
  `apple,t8103-dwc3`), `drivers/phy/apple/atc.c` (2552 lines,
  `GPL-2.0 OR BSD-2-Clause`, `apple,t8103-atcphy`), `dptx.c`, Type-C class
  integration.
* **FreeBSD**: `dwc3.c` core (`snps,dwc3`) exists, with glue for Rockchip and
  Allwinner; FreeBSD has `sys/dev/phy` (USB PHY class); no Apple ATC PHY
  driver and no Type-C framework (FreeBSD has `sys/dev/usb/template` and
  `usbconfig`, no TCPM equivalent).
* **Approach**: native `dwc3-apple` glue + native ATC PHY driver (dual-licensed
  file allows BSD-2-Clause reuse with attribution). USB2 likely relies on the
  same ATC PHY block (USB2 PHY inside ATC). Type-C role switching/DP alt mode
  needs an Apple-specific Type-C/PD driver (hardware is SPMI PMIC + ATC
  tunables); for Base, host-mode USB3 (and USB2) on the Type-C ports is the
  goal, not DisplayPort alt mode.
* **Status**: Not implemented.

### 2.10 Thunderbolt / USB4

* **Asahi**: `drivers/thunderbolt/apple.c` (1028 lines, `GPL-2.0`) boots the
  ACIO RTKit coprocessor (needs RTKit + tunables + SRAM shared memory) and
  registers an NHI with the Linux Thunderbolt/USB4 subsystem (`drivers/thunderbolt`,
  dozens of files: `nhi.c`, `tb.c`, `tunnel.c`, `usb4.c`, `switch.c`,
  `domain.c`, `lc.c`, ...).
* **FreeBSD**: nothing comparable. FreeBSD has no Thunderbolt/USB4 subsystem.
* **Approach**: out of scope until USB3/DWC3, RTKit, DART, and power management
  exist. Any "Thunderbolt support" claim requires hardware testing with a real
  TB/USB4 device; USB-C USB3 operation does **not** constitute Thunderbolt
  support.
* **Status**: Not implemented (blocked on missing subsystem).

### 2.11 Internal keyboard and trackpad (Priority 4)

* **Hardware**: M1 MacBook Air keyboard and trackpad are HID-over-SPI devices
  behind Apple's SPI controller (`apple,t8103-spi`, `apple,spi`), exposed via
  the `apple,spi-hid-transport` DT node; the SMC provides GPIOs/power for
  them.
* **Asahi**: `drivers/spi/spi-apple.c` (`GPL-2.0`), `drivers/hid/spi-hid/`
  (`spi-hid-apple-core.c`, `spi-hid-apple-of.c`, `spi-hid-apple.h`,
  `GPL-2.0`), plus `hid-apple` for USB keyboards.
* **FreeBSD**: `spibus` + `spibus` controller drivers exist; `hidbus` +
  `hkbd`/`hmt` exist for USB/Bluetooth HID; no SPI-HID transport, no Apple
  SPI controller driver.
* **Approach**: port `spi-apple` as a `spibus` controller (native, BSD) and
  implement a SPI-HID transport on top of `spibus` that feeds `hidbus`
  (native). Both need RTKit? No — SMC GPIO for power/reset? The SPI-HID
  devices are powered by always-on rails, but keyboard backlight and some
  resets go through the SMC/pinctrl (verify). Keyboard reports are standard
  HID usages; trackpad reports vendor-specific multitouch that `hmt` may not
  understand out of the box — basic pointer/tap support may need a small
  driver.
* **Fallback**: external USB keyboard via USB (depends on USB support).
* **Status**: Not implemented.

### 2.12 Internal display and text console (Priority 5)

* **Hardware**: Display Controller Processor (DCP) — an RTKit coprocessor with
  IOMFB (display pipe manager), system, IBOOT, DPTX, AV endpoints; display
  pipeline (DISP0/DISP1? on M1 one internal panel + external via DPTX).
  `apple,dcp` DT node with `apple,firmware-version`/`apple,firmware-compat`
  properties and `/chosen` framebuffer info from iBoot/m1n1.
* **Asahi**: `drivers/gpu/drm/apple/dcp.c` + `iomfb*.c` etc.
  (`GPL-2.0-only OR MIT`), a DRM driver using RTKit; but m1n1's
  `src/dcp.c`/`dcp_iboot.c`/`fb.c` can already set up a linear framebuffer
  through iBoot's DCP state and hand over its address/size.
* **FreeBSD**: `vt(4)` with `simplefb` backend (`vt_simplefb`, `fdt`) reading
  a `simple-framebuffer` child of `/chosen` (width/height/stride/format).
  There is no EFI GOP framebuffer support on arm64 (loader does not expose
  one) and no DCP driver.
* **Chosen approach**:
  1. Milestone 4a: have m1n1/U-Boot leave a framebuffer and insert a
     `simple-framebuffer` node in `/chosen` (or fix up the DT) so FreeBSD's
     `simplefb` + `vt(4)` renders the TTY with zero display driver work.
     Validate the FreeBSD side with a synthetic DTB in QEMU.
  2. Milestone 4b: if needed, write a native DCP "framebuffer provider"
     driver (RTKit endpoint / IOMFB modeset or iBoot endpoint handoff) that
     registers the same `simple-framebuffer` node or a vt backend directly.
  3. GPU acceleration (AGX) remains future work.
* **Serial fallback**: UART console via `apple,s5l-uart`.
* **Status**: Not implemented.

### 2.13 SMC, SPMI, PMGR, RTKit/SART

* **SMC** (`apple,smc` / `apple,t8103-smc`, `drivers/mfd/macsmc.c`,
  `include/linux/mfd/macsmc.h`, `rtc-macsmc.c`, `macsmc-hwmon.c`,
  reboot/poweroff, GPIO; core files `GPL-2.0-only OR MIT`): mailbox/RTKit-
  based; provides RTC, hwmon, reboot/poweroff and GPIO cells.  FreeBSD 15.2
  has none of it.  Needed for clean shutdown/poweroff, battery/thermal
  monitoring.
  * **SMC core (2026-12-31)**: `drivers/soc/apple_smc/apple_smc.c` +
    `apple_smc.h` — out-of-tree FreeBSD kernel module ported from Asahi
    `macsmc.c` and `include/linux/mfd/macsmc.h` under the MIT option
    (upstream MIT notice retained; SiliconBSD additions BSD-2-Clause).  It
    probes `apple,t8103-smc` / `apple,smc`, maps the `smc` and `sram`
    windows, obtains the mailbox via `apple_mbox_get()`, initializes RTKit
    (endpoint `0x20`) with a `shmem_setup` callback mapping the
    `0x1000`-byte (upstream value) SMC buffer inside `sram`, sends
    `SMC_MSG_INITIALIZE`, reads the key count, enables notifications via the
    `NTAP` flag, and implements key read/write/RW, key-by-index
    enumeration, key info and key-exists (`apple_smc.h`).
    FreeBSD adaptations: no Linux MFD/platform bus, but DT children are
    instantiated as FreeBSD `ofw_bus` child devices (per-child
    `ofw_bus_devinfo`, generic OFW getters, `bus_child_pnpinfo` and
    `bus_get_device_path`, `bus_child_deleted`, `apple_smc_get_handle()`
    for child cells, `bus_attach_children()` at attach and child deletion
    first in detach); only the hwmon child cell has a driver; no consumer
    notification API (notifications are rate-limited and logged); no atomic
    mode; RTKit callbacks run on the RX taskqueue so completions use
    mutex/condvar; replies are correlated by sequence id so late replies
    after the 500 ms timeout are discarded; crash completes pending waits;
    `boot_stage` uses `machine/atomic.h`; detach clears the RTKit pointer
    under the command lock before quiescing/freeing; errors are positive
    FreeBSD errno values and successful API calls return 0; sysctls under
    `dev.apple_smc.<unit>` (`boot_stage`, `key_count`, `sram_base`,
    `sram_size` read-only; `key` read/write, default `NTAP`; `key_info` and
    `value` read-only).
    DT/ordering caveat: the target DTB places `/soc/smc@23e400000` before
    its mailbox sibling `/soc/mbox@23e408000`; there is no deferred probe,
    so a built-in DT-order attach would fail until `apple_mailbox` attaches
    first — as modules, load `apple_mailbox` before `apple_smc`.  The SMC
    node has no `power-domains` (`apple_pmgr_power_on_consumer()` is a
    no-op); the mailbox node's own PMGR domain is handled by
    `apple_mailbox`.  Built with `-Werror` and `kldload`/`kldunload`-tested
    in QEMU `virt` (T28, `tests/logs/drivers-vm-build-smc-2026-12-31.log`;
    T31 final build with child framework,
    `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`);
    host-side static DTB audit `make check-smc` (T27,
    `tests/logs/smc-dtb-audit-2026-12-31.log`; updated T29 hwmon audit
    `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`) confirms one SMC node,
    both register windows, mailbox phandle 0x89, the four child nodes and
    the DT-order warning.  Status: **Compiles; Tested in VM (module
    load/unload only)** — no SMC/mailbox/RTKit/PMGR node exists in QEMU
    `virt`, so probe/attach, MMIO, RTKit setup, SRAM mapping, child
    device creation/attachment, protocol commands, notifications and
    sysctls have never executed; no hardware testing; GPIO/reboot/RTC cells
    and atomic mode remain unimplemented.
  * **SMC hwmon sensor cell (2026-12-31)**: `drivers/soc/apple_smc_hwmon/
    apple_smc_hwmon.c` + `Makefile` — out-of-tree FreeBSD child-cell module
    ported from Asahi `drivers/hwmon/macsmc-hwmon.c` under the MIT option
    (upstream MIT notice retained; SiliconBSD additions BSD-2-Clause).
    `DRIVER_MODULE(apple_smc_hwmon, apple_smc, ...)` with
    `MODULE_DEPEND(apple_smc_hwmon, apple_smc, 1, 1, 1)` matches the
    `apple,smc-hwmon` DT child instantiated by `apple_smc`; it obtains the
    parent handle via `apple_smc_get_handle()`.  FreeBSD has no hwmon
    midlayer, so each DT sensor child becomes a sysctl node
    `dev.apple_smc_hwmon.<unit>.<sanitized-node-name>` with optional
    `label` and read-only `value` in Linux hwmon units (temperature in
    milli-degrees C, voltage mV, current mA, power uW; fan `input`,
    optional `minimum`/`maximum`/`target` in RPM).  Sensor keys come from
    the DT `apple,key-id` property (must be a NUL-terminated 4-character
    FourCC, 5 bytes with NUL); key info is queried from the parent SMC at
    attach and sensors whose keys are absent are skipped (attach returns
    `ENODEV` if no supported sensor remains).  Reads support only `flt `
    (4-byte IEEE-754 float) and `ioft` (8-byte 48.16 unsigned fixed point)
    with upstream scaling 1000 (temp/voltage/current), 1,000,000 (power)
    and 1 (fan), saturating signed 64-bit conversions; other types return
    `EOPNOTSUPP`.  Upstream's unsafe `fan_control` write path is
    intentionally not ported; all attributes are read-only, and
    `apple,fan-mode` is validated for key existence but not exposed.
    FreeBSD adaptations: sysctl instead of hwmon class (no `sensors(1)`
    database, no event/notification delivery); attach failure cleans up
    sysctl context and sensors; detach frees sysctl context and sensors
    after parent deletes children.  Host-side static audit T29
    (`make check-smc`, `scripts/audit_smc_dtb.py`, log
    `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`) validates the 11
    hwmon sensor children in `t8103-j313.dtb` (`current=1`, `power=4`,
    `temp=4`, `voltage=2`; no fan nodes on this fanless model) and reports
    gpio/reboot/rtc as unimplemented.  Built with `-Werror` and
    `kldload`/`kldunload`-tested in QEMU `virt` (T30 initial log
    `tests/logs/drivers-vm-build-smc-hwmon-2026-12-31.log`; T31 final log
    `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`,
    `apple_smc_hwmon.ko` 14,320 bytes SHA-256 `99dfa911…7548`,
    `apple_smc.ko` 28,008 bytes SHA-256 `088124a8…901f`).  Status:
    **Compiles; Tested in VM (module load/unload only)** — QEMU `virt` has
    no SMC node, so the hwmon child device never appears; probe/attach,
    sensor registration, sysctl creation/reads, key lookups and
    FLT/IOFT conversion paths are unexecuted; no hardware testing.
* **SPMI** (`apple,t8103-spmi`, `drivers/spmi/spmi-apple-controller.c`,
  `GPL-2.0`): needed to reach PMICs (regulators, RTC? — verify which devices
  are on SPMI vs SMC on M1). FreeBSD has no SPMI bus.
* **PMGR / power domains / cpufreq** (`pmdomain/apple/pmgr-pwrstate.c`,
  `cpufreq/apple-soc-cpufreq.c`): power gating for PCIe, DCP, ANS, USB, etc.
  Without PMGR power-domain control, many blocks will not come out of reset or
  will fault on access. This is a critical dependency for PCIe/USB/DCP/ANS.
  * **PMGR power states/reset (2026-12-31)**: `drivers/soc/apple_pmgr/
    apple_pmgr.c` + `apple_pmgr.h` — out-of-tree FreeBSD kernel module ported
    from Asahi `drivers/pmdomain/apple/pmgr-pwrstate.c` under its MIT option
    (BSD-2-Clause project header + MIT notice retained). Implements the PMGR
    32-bit pwrstate register layout and policy: active/clock-gated/power-gated
    targets, `AUTO_ENABLE`, `PS_MIN` (`apple,min-state`),
    force-disable/force-reset pre-actions on power-off, active auto-PM enable,
    always-on attach handling, externally-clocked active tolerance and
    100 x 1 us polling via `DELAY(1)`. Each domain node is registered as a
    FreeBSD `hwreset(4)` OFW provider (`#reset-cells = <0>`, id 0) for
    consumers using `resets = <&ps_...>`; the module also exports per-domain,
    phandle and consumer (`power-domains`) helpers in `apple_pmgr.h`.
    FreeBSD adaptations: no Linux `genpd` (no refcounting, no automatic
    power-off, no device links); PMGR registers are accessed through the
    parent `struct syscon` obtained from the parent `simple-mfd` node with the
    child `reg` offset, avoiding the FreeBSD 15.2 `simple_mfd` child
    resource-list quirk; pwrstate nodes in the target `t8103-j313` DTB
    declare up to four parent domains (74 of 140 nodes have `power-domains`;
    31 always-on, 3 force-disable, 2 force-reset, 6 externally-clocked, 2
    min-state), and all parents (up to 8) are resolved at power-on through
    the OFW xref and powered on recursively before the child (parent lookup
    returns `ENODEV` if the parent is not attached yet; no deferred attach);
    per-domain spin mutex + positive errno; reset operations use the same
    quirk-free syscon path. `drivers/soc/apple/apple-pmgr-misc.c` was **not**
    ported: its compatibles are only `apple,t6000-pmgr-misc` /
    `apple,t6020-pmgr-misc` (not T8103) and it sets `MODULE_LICENSE("GPL")`
    despite the dual-licensed source header. `apple_sart` and `apple_mailbox`
    now call `apple_pmgr_power_on_consumer(dev)` during attach and declare
    `MODULE_DEPEND(..., apple_pmgr, 1, 1, 1)` (domains are not powered off on
    detach; no refcounting; the call is unexecuted in QEMU because those DT
    nodes are absent). `apple_rtkit` is a library and relies on its
    consumers; the SMC core (`apple_smc`) is the first consumer, while no
    PCIe/USB/DCP/ANS consumer exists yet. Built and
    `kldload`/`kldunload`-tested alongside the other `drivers/soc/` modules
    in QEMU `virt` (T23, `tests/logs/drivers-vm-build-pmgr-2026-12-31.log`;
    combined load-order wiring test T24,
    `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`). Status:
    **Compiles; Tested in VM (module load/unload only)** — QEMU `virt` has no
    Apple PMGR `simple-mfd` node, so probe/attach, syscon register access,
    power-state transitions, parent recursion and the `hwreset` provider
    have never executed; no hardware testing. cpufreq/cpuidle are still not
    implemented.
* **RTKit / SART** (`drivers/soc/apple/rtkit.c`, `sart.c`,
  `GPL-2.0-only OR MIT` — dual licensed, can be reused under MIT terms with
  attribution): RTKit is the coprocessor management protocol over ASC
  mailboxes used by ANS2, DCP, ACIO (Thunderbolt), SMC? (SMC has its own
  mailbox protocol), SEP. SART is the DMA address allow-list/filter for
  ANS2 on T8103 (not a remapping IOMMU and not DART). Native FreeBSD
  implementation is a foundational Milestone 3 item.
  * **SART (2026-12-31)**: `drivers/soc/apple_sart/apple_sart.c` +
    `apple_sart.h` — out-of-tree FreeBSD kernel module ported from Asahi
    `sart.c` under its MIT option (attribution retained; project header
    BSD-2-Clause). Supports SART v0/v2/v3 register layouts
    (`apple,t8015-sart`, `apple,t8103-sart`, `apple,t6000-sart`), preserves
    bootloader-protected entries, clears consumer entries on shutdown, and
    exports `apple_sart_add_allowed_region`,
    `apple_sart_remove_allowed_region` and `apple_sart_from_phandle`.
    Attach powers on the PMGR power domain(s) listed in the SART node's
    `power-domains` property via `apple_pmgr_power_on_consumer(dev)`; the
    module declares `MODULE_DEPEND(apple_sart, apple_pmgr, 1, 1, 1)`, has no
    runtime PM/refcounting, and does not power domains off on detach
    (domains may be shared). Built against the FreeBSD 15.2 build VM sources
    and `kldload`/`kldunload`-tested in QEMU `virt` (T19, log
    `tests/logs/driver-sart-vm-build-2026-12-31.log`; combined T20 log
    `tests/logs/drivers-vm-build-2026-12-31.log`; PMGR wiring T24,
    `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`). Status:
    **Compiles; Tested in VM (module load/unload only)** — QEMU `virt` has no
    SART node and no PMGR node, so probe/attach/register access and the
    attach-time PMGR power-on call never ran; no hardware testing.
  * **ASC / T8015 / M3 mailbox (2026-12-31)**: `drivers/soc/apple_mailbox/
    apple_mailbox.c` + `apple_mailbox.h` — out-of-tree FreeBSD kernel
    module ported from Asahi `mailbox.c` under its MIT option. Implements
    the ASC/T8015/M3 register maps, A2I/I2A FIFO protocol (96-bit messages),
    `recv-not-empty` IRQ draining, receive callback registration, and a
    500 ms polled TX FIFO wait. FreeBSD adaptations: no runtime PM/device
    links; attach powers on any PMGR power domain(s) listed on the mailbox
    node itself via `apple_pmgr_power_on_consumer(dev)` and declares
    `MODULE_DEPEND(apple_mailbox, apple_pmgr, 1, 1, 1)` (domains are not
    powered off on detach; no refcounting; consumer-owned domains on separate
    nodes remain the consumer's responsibility); only `recv-not-empty` is
    requested (TX `send-empty` level IRQ is avoided by polling because
    FreeBSD has no public per-IRQ disable/enable API); RX callback runs in
    ithread/poll context with the receive spin mutex released after a
    bounded (8-message) FIFO batch, so consumers may queue taskqueue work;
    start/stop are not yet serialized. Built and `kldload`/`kldunload`-tested
    alongside SART in QEMU `virt` (T20, T22 and PMGR wiring T24,
    `tests/logs/drivers-vm-build-2026-12-31.log`,
    `tests/logs/drivers-vm-build-rtkit-2026-12-31.log`,
    `tests/logs/drivers-vm-build-pmgr-wiring-2026-12-31.log`). Status:
    **Compiles; Tested in VM (module load/unload only)** — no mailbox DT node
    exists in QEMU `virt` and no PMGR node exists, so
    probe/attach/register/IRQ/FIFO and the attach-time PMGR power-on call have
    never executed; no hardware testing.
  * **RTKit core (2026-12-31)**: `drivers/soc/apple_rtkit/apple_rtkit.c` +
    `apple_rtkit.h` — out-of-tree FreeBSD kernel module ported from Asahi
    `drivers/soc/apple/rtkit.c`, `rtkit-internal.h` and
    `rtkit-crashlog.c` under the MIT option (BSD-2-Clause project header +
    MIT notice retained). Implements RTKit protocol v11-v12 management
    (HELLO/EPMAP/STARTEP, AP/IOP power states), endpoint bitmap, syslog /
    OSLOG / ioreport / crashlog handling and crashlog dumping, ordered RX
    via a single-thread taskqueue with embedded `rx_task` and spin-locked
    message FIFO, mutex/condvar completions with 1000 ms timeout, and the
    `apple_rtkit_ops` callbacks (`crashed`, `recv_message`,
    `recv_message_early`, `shmem_setup`, `shmem_destroy`). FreeBSD
    adaptations: `shmem_setup` is required (no `dma_alloc_coherent`
    fallback), `iomem` is a `bus_space` mapping, errors are positive errno,
    no own PMGR/reset handling (consumers must power the coprocessor domains
    before init/wake).  `rtkit-helper` is not ported; the SMC core
    (`apple_smc`, above) is the first RTKit consumer, while the ANS2
    driver (`drivers/storage/apple_ans/`) supplies
    `shmem_setup`/`shmem_destroy` callbacks and creates an RTKit instance
    only after an explicit opt-in `dev.apple_ans.<unit>.boot=1` write
    (unexecuted); DCP and ACIO consumers are not ported. Built in the
    FreeBSD 15.2 VM and
    `kldload`/`kldunload`-tested in dependency order after `apple_mailbox`
    in QEMU `virt` (T22, `tests/logs/drivers-vm-build-rtkit-2026-12-31.log`;
    T24 combined load order).
    Status: **Compiles; Tested in VM (module load/unload only)** — no RTKit
    node exists in QEMU `virt`, so management messages, completions,
    buffer requests, endpoints, syslog/crashlog and crash paths have never
    executed; no hardware testing.
* **Status**: SART, mailbox, RTKit core, PMGR pwrstate, DART bypass
  foundation, SMC core, SMC hwmon child cell and the ANS2 foundation with
  its opt-in RTKit boot/reset path compile + load in VM (no hardware test;
  PMGR/RTKit/DART/SMC/sensor/ANS2
  semantics unexercised); SMC RTC/reboot/GPIO cells, fan control, atomic
  mode and consumer notification API, SPMI, DART page tables/busdma
  integration, cpufreq/cpuidle, `rtkit-helper`, ANS2 IO queues/disk
  attachment, and other consumers not implemented.  The ANS2 opt-in RTKit
  boot/reset path is implemented but unexecuted.

### 2.14 Networking

* **Wi-Fi / Bluetooth**: Broadcom chips on PCIe (Wi-Fi) and UART (BT); Linux
  `brcmfmac` could theoretically be used via LinuxKPI (FreeBSD base includes
  `linuxkpi_wlan` for `iwlwifi` etc.), but this first requires PCIe (Wi-Fi is
  on PCIe), plus firmware files from macOS/Linux firmware packages. Not a
  Base milestone-1 requirement. Status: Not implemented.
* **Ethernet**: only Mac mini/iMac (not in scope for MacBook Air M1).

### 2.15 GPU (future)

See `docs/GPU_ROADMAP.md`. Status: Future development / not implemented.

---

## 3. LinuxKPI assessment

FreeBSD 15.2 ships LinuxKPI in base: `sys/compat/linuxkpi/common` (~hundreds
of headers under `include/linux/`), module `sys/modules/linuxkpi`, plus
`linuxkpi_wlan`, `linuxkpi_video`, `linuxkpi_hdmi`. LinuxKPI is used in
practice by out-of-tree ports (`graphics/drm-*-kmod` for amdgpu/i915/radeon on
amd64) and by some in-tree Wi-Fi/Ethernet drivers.

| Driver candidate | Linux APIs used | Available in LinuxKPI (15.2) | Portability verdict |
|---|---|---|---|
| ANS2 NVMe (`nvme/host/apple.c`) | `nvme_ctrl_ops`, blk-mq, dma-mapping, RTKit, SART, platform/OF | No (NVMe core/blk-mq not in LinuxKPI; RTKit/SART are not LinuxKPI either) | Not via LinuxKPI → native FreeBSD driver |
| PCIe host (`pcie-apple.c`) | platform/OF, clk, reset, gpio, phy, irqdomain, MSI domain, PCI host | Partially (OF, clk, gpio, reset, irqdomain exist); MSI domain/PCI host core are Linux-internal | Not via LinuxKPI → native |
| DWC3 Apple glue + ATC PHY | DWC3 core, generic PHY, Type-C class, reset, clk, pmdomain | FreeBSD has native dwc3 + phy framework; no Type-C framework | Native port |
| Thunderbolt (`apple.c` + TB core) | Full Linux Thunderbolt/USB4/PCIe tunneling subsystem, RTKit | No | Not feasible now |
| SPI + SPI-HID | spidev/spi core, HID core, HID-over-SPI | No | Native port on spibus/hidbus |
| DCP | DRM/KMS, RTKit, backlight, iomfb | DRM not in base; ports DRM amd64-only | Not via LinuxKPI for TTY; simplefb handoff |
| SMC/SPMI/PMGR/DART | mfd, regmap, nvmem, rtc, hwmon, spmi, pmdomain, clk, iommu, io-pgtable | Mostly absent; drivers are small | Native ports; PMGR pwrstate, SART/mailbox/RTKit, SMC core and SMC hwmon child cell ported via MIT option (no genpd/MFD framework; read-only sysctl sensor nodes in place of hwmon class); DART bypass/disable foundation reimplemented natively (no page tables yet); SMC RTC/reboot/GPIO cells, fan control and SPMI remain |
| AGX GPU | DRM/GEM/scheduler/fence/ioctl + **Rust** kernel + firmware | DRM not on arm64; no kernel Rust in FreeBSD | See GPU_ROADMAP (long-term) |
| Wi-Fi (brcmfmac) | cfg80211/mac80211 + firmware | `linuxkpi_wlan` exists in base (used for iwlwifi/mt76?) | Deferred; needs PCIe |

Conclusion: for SiliconBSD Base, **LinuxKPI is not the primary vehicle**.
Most Apple drivers are platform devices built around OF, clock/reset/power
domains, GPIO and AIC — concepts FreeBSD already has native drivers for, and
the existing FreeBSD Apple code (AIC, UART, GPIO, watchdog) is native. LinuxKPI
remains relevant later for Wi-Fi/GPU.

---

## 4. Hardware/software verification matrix

| Claim | Evidence required | Current evidence |
|---|---|---|
| FreeBSD builds for arm64 | build logs from VM build | see `docs/BUILDING.md` and `tests/logs/` |
| FreeBSD boots in VM | serial log | `tests/logs/vm-boot-15.2-smoke.log` |
| FreeBSD boots on M1 | serial log from physical machine (user-approved) | **none** |
| AIC works on M1 | dmesg + SMP up on hardware | **none** (source only) |
| ANS storage works | read/write test on hardware (user-approved) | **none** |
| Display TTY works | photo/serial log from hardware | **none** |
| Keyboard works | typing test on hardware | **none** |
| Thunderbolt works | TB device enumeration on hardware | **none** |
