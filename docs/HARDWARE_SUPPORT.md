# SiliconBSD — Hardware Support Matrix

Last updated: 2027-01-01.
Target machine: **MacBook Air (M1, 2020)** — Apple M1 (`T8103`), board `j313`.

## Status vocabulary

Every item uses exactly one of the project status categories:

| Status | Meaning |
|---|---|
| Not researched | No source-level investigation done yet |
| Researching | Sources/requirements audited; design in progress |
| Not implemented | Driver/feature does not exist in SiliconBSD/FreeBSD |
| In development | Code being written in this repository |
| Compiles | Code exists and compiles (in FreeBSD `GENERIC` or SiliconBSD build), but is not verified to function |
| Tested in VM | Verified to work in a virtual machine (QEMU); says nothing about M1 hardware |
| Tested on physical hardware | Verified on a real Mac with logs |
| Partially functional | Works for some subset of hardware/features on real hardware |
| Fully functional | Works for all intended uses on real hardware |
| Blocked | Cannot proceed until an external dependency is resolved |

> **No item in this document has been tested on physical Apple Silicon
> hardware by SiliconBSD.** The VM column only ever says "Tested in VM".
> Physical testing requires explicit user approval (see `docs/TESTING.md`).

## 1. Platform / boot

| Component | Status | Evidence / notes |
|---|---|---|
| Unmodified FreeBSD 15.2 arm64 kernel + world build | Tested in VM | Built in build VM (PASS `rc=0`; `tests/logs/freebsd-15.2-build-facts.txt`, `tests/logs/freebsd-15.2-build-logs-summary.txt`) |
| FreeBSD 15.2 arm64 boot in UEFI VM (QEMU `virt`, EDK2) | Tested in VM | `tests/logs/vm-boot-15.2-smoke.log` |
| Boot of locally built kernel in VM | Tested in VM | `tests/logs/vm-build-session.log` + `freebsd-15.2-installed-facts.txt` |
| Boot chain iBoot → m1n1 → U-Boot → `loader.efi` → FreeBSD kernel on M1 | In development | m1n1, 51 Apple DTBs, GNU-ld Asahi U-Boot and `boot.bin` built/validated (`tests/logs/uboot-vm-build-2026-12-31.log`, `boot-bin-assembly-2026-12-31.log`); `make check-boot` statically validates m1n1 scanner DTB selection (`apple,j313`), U-Boot gzip/ARM64 header `image_size`, both ESP GPT/FAT contents and `loader.conf` (`tests/logs/boot-chain-static-2026-12-31.log`); boot flow documented in `docs/RESEARCH.md` §6, `docs/ARCHITECTURE.md` §3; **not booted in a VM or on M1** |
| Physical boot on MacBook Air M1 | Not tested on physical hardware | Requires explicit user approval and recovery plan |
| DT handoff with `cpu-release-addr` / `/chosen/stdout-path` / reserved-memory | Researching | FreeBSD code audited (`stand/efi/loader`, `mp_machdep.c`, `uart_bus_fdt.c`, `fdt_common.c`); `scripts/check-apple-dtb.sh` preflights preboot/ready DTBs (`tests/logs/apple-dtb-preflight-2026-12-31.log`). Found U-Boot may rewrite `stdout-path` to `/chosen/framebuffer`; FreeBSD fallback is `hw.fdt.console`. Needs real post-m1n1/U-Boot DT + hardware boot |
| FDT bus attach in FreeBSD kernel | Tested in VM | `make vm-fdt` (QEMU `virt` DTB, `acpi=off`): loader `Using DTB provided by EFI`, kernel `ofwbus0`/`simplebus0`, GICv3, PL011, generic timer, OFW PCI, zero ACPI devices (`tests/logs/vm-fdt-15.2.log`). Proves FreeBSD FDT plumbing with a QEMU DT; not an Apple DT |
| Self-contained RAM-root ESP bring-up image (no disk root) | Tested in VM | `make native-image` + `make vm-bringup`: EDK2 → `loader.efi` → locally built kernel → preloaded `/boot/root.img` as `/dev/md0` (read-only) → static init + `/rescue/sh` in QEMU `virt` with `acpi=off`; `tests/logs/vm-bringup-15.2.log`, `tests/logs/native-bringup-manifest.txt`. QEMU `virt` only; Apple variant with `hw.fdt.console="/soc/serial@235200000"` and `/m1n1/boot.bin` built host-side only, statically checked by `make check-boot`, not booted or installed |

## 2. Core SoC blocks (present upstream in FreeBSD 15.2, compiled in GENERIC via `std.apple`)

| Component | Driver | Status | Notes |
|---|---|---|---|
| AIC v1 interrupt controller | `sys/arm64/apple/apple_aic.c` | Compiles | Upstream; includes FIQ-routed EL1 timers and IPIs; no hardware test |
| UART serial console | `sys/arm64/apple/exynos_uart.c` | Compiles | Compatible `apple,s5l-uart`; no hardware test |
| Watchdog / reset | `sys/arm64/apple/apple_wdog.c` | Compiles | Disarms watchdog at attach; no hardware test |
| GPIO / pinctrl | `sys/arm64/apple/apple_pinctrl.c` | Compiles | No GPIO interrupt support; no hardware test |
| CPU identification (M1/M2) | `sys/arm64/arm64/identcpu.c` | Compiles | CPU_IMPL_APPLE 0x61 part IDs for M1/M2 |
| FIQs, spin-table SMP, nonposted MMIO | arm64 core | Compiles | `mp_machdep.c` spin-table; `OF_decode_addr`; no hardware test |
| AIC v2 (M2 Pro/Max and later) | — | Not implemented | Not needed for MacBook Air M1 |

## 3. Apple-specific platform drivers (not yet in FreeBSD)

| Component | Status | Notes |
|---|---|---|
| PMGR power states / reset | Compiles; Tested in VM (module load only) | `drivers/soc/apple_pmgr/` (MIT option of Asahi `pmgr-pwrstate.c`); pwrstate on/off/status, auto-PM, min-state, force-disable/reset, always-on, externally-clocked, multi-parent recursion, `hwreset` OFW provider and helpers; builds and `kldload`/`kldunload`s in QEMU `virt` (T23/T33). No PMGR node in VM; probe/attach, syscon access, power transitions and reset calls not executed; `apple_sart`/`apple_mailbox`/`apple_ans` attach call the power helper and `apple_ans` acquires its PMGR reset handle at attach (reset assert/deassert only via the opt-in `apple_ans` boot path; all unexecuted); domains not powered off on detach; `apple-pmgr-misc.c` not applicable to M1/not ported; not hardware-tested |
| SART DMA address filter | Compiles; Tested in VM (module load only) | `drivers/soc/apple_sart/` (MIT option of Asahi `sart.c`); v0/v2/v3 layouts; builds and `kldload`/`kldunload`s in QEMU `virt` (T19/T20/T24/T33). No SART node in VM; probe/MMIO not executed; attach calls `apple_pmgr_power_on_consumer()` (unexecuted, no power-off on detach); the `apple_ans` RTKit shmem callbacks call its allow-list API only via the opt-in boot path (unexecuted); not hardware-tested |
| ASC/T8015/M3 mailbox | Compiles; Tested in VM (module load only) | `drivers/soc/apple_mailbox/` (MIT option of Asahi `mailbox.c`); FIFOs + `recv-not-empty` IRQ handler + polled TX; builds and `kldload`/`kldunload`s in QEMU `virt` (T20/T22/T24). No mailbox node in VM; probe/MMIO/IRQ/FIFO not executed; attach calls `apple_pmgr_power_on_consumer()` (unexecuted, no power-off on detach); no runtime PM; not hardware-tested |
| RTKit core | Compiles; Tested in VM (module load only) | `drivers/soc/apple_rtkit/` (MIT option of Asahi `rtkit.c`, `rtkit-crashlog.c`); RTKit v11-v12 protocol, endpoint/power state management, syslog/OSLOG/ioreport/crashlog, taskqueue RX, cv completions; builds and `kldload`/`kldunload`s in QEMU `virt` (T22/T24/T33). No RTKit node in VM; protocol/shmem/crash paths unexecuted; requires consumer `shmem_setup`; no own PMGR/reset handling (consumer must power domains); `rtkit-helper` not ported; SMC core is the first RTKit consumer, ANS2 supplies ops/shmem callbacks and creates an RTKit instance only after an explicit opt-in boot sysctl write (unexecuted); DCP/ACIO consumers not ported; not hardware-tested |
| DART IOMMU | Compiles; Tested in VM (module load only) | `drivers/soc/apple_dart/` independent BSD-2-Clause reimplementation (register interface reference: GPL-2.0-only Asahi `apple-dart.c`, no code copied); bypass/disable foundation only, no page tables/busdma; builds and `kldload`/`kldunload`s in QEMU `virt` (T25). No DART/PMGR node in VM; probe/attach, PMGR power-on, MMIO, reset, fault IRQ and bypass programming unexecuted. Static DTB audit (T26) finds 22 `apple,t8103-dart` nodes in `t8103-j313.dtb` (16 enabled, 6 disabled), 14 enabled under `/soc` simple-bus and 2 enabled nested under ACIO `cio@...` nodes not reached by current simplebus attachment. Loading on live hardware would reset unlocked DARTs and block their DMA until bypass/translation is enabled; not hardware-tested |
| ANS2 internal NVMe storage | Compiles; Tested in VM (module load only) | `drivers/storage/apple_ans/` foundation with explicit opt-in RTKit boot/reset and read-only admin/identify probe (independent BSD-2-Clause implementation; GPL-2.0 Asahi `nvme/host/apple.c` and GPL-2.0+ U-Boot `nvme_apple.c` used only as register/protocol facts, no code copied): conservative attach powers PMGR domains, maps `nvme`/`ans` windows, allocates IRQ resource without handler, resolves SART (`apple_sart_from_phandle`, not DART), mailbox and PMGR reset handle, exposes diagnostic sysctls (`nvme_base`, `nvme_size`, `ans_base`, `ans_size`, `irq`, `boot_status`, `coproc_ctrl`, `nvme_cap`, `nvme_cc`, `nvme_csts`, `boot_result`, `last_boot_status`, `probe_result`, `last_cqe_status`, `ctrl_cap`, `ctrl_vid`, `ctrl_ssvid`, `ctrl_nn`, `ctrl_sqes`, `ctrl_cqes`, `ctrl_serial`, `ctrl_model`, `ctrl_firmware`, `nsid`, `ns_nsze`, `ns_lba_size`, `ns_capacity`, `boot`, `probe`), and implements RTKit `shmem_setup`/`shmem_destroy` callbacks via coherent busdma + SART allow-list. Writing 1 to `dev.apple_ans.<unit>.boot` (never triggered by attach) lazily initializes RTKit, rejects crashed RTKit, cleanly shuts down a running RTKit before PMGR reset assert/`apple_rtkit_reinit`/deassert, sets `RUN` and boots, or wakes without reset if CPU `RUN` is already set; polls `0xde71ce55` every 1 ms up to 1000 ms; detach shuts down/clears `RUN`/frees RTKit. Writing 1 to `dev.apple_ans.<unit>.probe` after `boot=1` (requires running non-crashed RTKit and boot status OK; refuses `CC.EN`/`CSTS.RDY` set; checks CAP MPSMIN=0/depth) allocates coherent page-aligned busdma admin SQ depth 2, admin CQ depth 2, `0x2000` TCB array and 4096-byte identify buffers registered in SART, programs U-Boot/Linux T8103 registers (`UNKNOWN_CTRL` clear `PRP_NULL_CHECK`, `MODESEL=0`, `LINEAR_SQ_CTRL=1`, `MAX_PEND_CMDS_CTRL=64|64<<16`, `NVMMU_NUM_TCBS=63`, `AQA=0x00010001`, 64-bit ASQ/ACQ and NVMMU ASQ TCB bases, `CC=EN|IOSQES=6|IOCQES=4|MPS=0`), waits `CSTS.RDY` (fatal check, 5 s timeout), submits read-only Identify Controller (CNS=1), Active Namespace List (CNS=2) and Identify Namespace (CNS=0, first active nsid) via `apple_ans_queue_submit()` with tag 0, SQ/TCB DMA sync and `LINEAR_ASQ_DB` doorbell, polls the CQ every 100 us for 5 s via `apple_ans_cqe_take()`, invalidates TCB through `NVMMU_TCB_INVAL`/`NVMMU_TCB_STAT`, rings `ACQ_DB`, validates CID/NVMe status and parses controller strings/IDs and namespace geometry into read-only sysctls; failure, detach and boot/reset disable the controller and free/remove SART+DMA buffers. Attach does **no** RTKit init, **no** register writes, **no** interrupt handler, **no** IO queue creation, **no** read/write disk command and **no** namespace/disk attachment or shutdown handler. Builds and `kldload`/`kldunload`s in QEMU `virt` (`tests/logs/drivers-vm-build-ans-2027-01-01.log`, T33; `apple_ans.ko` 32,728 bytes SHA-256 `ebc54ee0…8543`, id=6 as `simplebus/apple_ans`). Static audit (T32, `make check-ans`, `tests/logs/ans-dtb-audit-2027-01-01.log`) finds one `/soc/nvme@27bcc0000` with `nvme` 0x27bcc0000+0x40000 / `ans` 0x277400000+0x4000 windows, `apple,sart` -> `/soc/iommu@27bc50000` (SART, not DART), mailbox -> `/soc/mbox@277408000`, PMGR domains `ans2`/`apcie_st` and reset `0x79`. No ANS2/SART/mailbox/RTKit/PMGR node in VM, so probe/attach, MMIO, IRQ, PMGR power, SART allow-list, mailbox, reset, busdma shmem callbacks, opt-in RTKit boot/reset and opt-in admin/identify probe are unexecuted. Userland fake-register/controller-model unit test in VM (`make vm-ans-unit`, `tests/logs/ans-desc-unit-2027-01-01.log`, T34) exercises only pure boot-decision, TCB/queue and NVMe admin/identify helpers plus a fake admin-queue controller model (`apple_ans_desc.h`; 1328 checks), not driver MMIO/DMA/hardware; helpers now drive the opt-in boot and probe paths; not hardware-tested; **no root storage support** |
| PCIe host bridge (`apple,pcie`) | Not implemented | Generic ECAM driver cannot initialise the Apple controller alone |
| USB3 / USB-C (DWC3 + ATC PHY) | Not implemented | FreeBSD has DWC3 core; Apple glue and ATC PHY not ported |
| SMC core (System Management Controller) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_smc/` core (MIT option of Asahi `macsmc.c`/`macsmc.h`): RTKit endpoint `0x20` init over mailbox, `sram` shared-memory mapping, key read/write/RW/enumeration/info, notifications logging, sysctls, `ofw_bus` child-device framework and `apple_smc_get_handle()`; builds and `kldload`/`kldunload`s after `apple_mailbox` in QEMU `virt` (T28, final T31 log `drivers-vm-build-smc-hwmon-final-2026-12-31.log`). Static audit (T27/T29) finds `/soc/smc@23e400000` with `smc`/`sram` windows and mailbox phandle, child cells gpio/reboot/hwmon/rtc (only hwmon has a driver); SMC node precedes mailbox sibling in DT order (no deferred probe; load mailbox first). No SMC/RTKit/mailbox node in VM; probe/MMIO/protocol/SRAM/sysctls/child attach unexecuted; atomic mode, consumer notification API and gpio/reboot/rtc cells not implemented; not hardware-tested |
| SMC hwmon sensors (`apple,smc-hwmon`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_smc_hwmon/` child cell (MIT option of Asahi `macsmc-hwmon.c`): DT `current-*`/`power-*`/`temperature-*`/`voltage-*`/`fan-*` sensors become read-only `dev.apple_smc_hwmon.<unit>.<name>` sysctl nodes with optional `label` and Linux hwmon units (`flt `/`ioft` conversions; fan `input`/`minimum`/`maximum`/`target`, no fan-control writes — upstream `fan_control` not ported); absent keys are skipped. Static audit (T29) finds 11 sensors on `t8103-j313` (current=1, power=4, temp=4, voltage=2; no fans); builds and `kldload`/`kldunload`s after `apple_smc` in QEMU `virt` (T31 final log `drivers-vm-build-smc-hwmon-final-2026-12-31.log`, initial T30 log `drivers-vm-build-smc-hwmon-2026-12-31.log`). No SMC node in VM, so hwmon child attach, sensor registration, sysctl reads, key lookups and FLT/IOFT conversions are unexecuted; not hardware-tested |
| SPMI controller + PMIC/regulators/battery | Not implemented | No SPMI bus in FreeBSD |
| CPU frequency scaling (cpufreq) | Not implemented | PMGR based |

## 4. User-facing hardware (MacBook Air M1)

| Component | Status | Notes |
|---|---|---|
| Internal display (text TTY on M1 hardware) | Not implemented | Upstream `vt_simplefb` (in 15.2 arm64 GENERIC via `std.dev`) attaches in QEMU `virt` with a synthetic `/chosen/framebuffer` + reserved-memory `no-map` DT (`make vm-simplefb`, T16, `tests/logs/vm-simplefb-15.2.log`); not validated with m1n1's real fixup or Apple DCP/display |
| Internal display (GPU accelerated) | Not implemented | AGX GPU — future, see `docs/GPU_ROADMAP.md` |
| Internal keyboard | Not implemented | SPI + SPI-HID → `hidbus`/`hkbd`; external USB keyboard is the fallback once USB works |
| Internal trackpad | Not implemented | SPI-HID multitouch; `hmt` exists for HID multitouch |
| Speakers / microphone / headphone jack | Not implemented | Out of scope for Base MVP |
| Camera | Not implemented | Out of scope for Base MVP |
| Wi-Fi (Broadcom) | Not implemented | Needs PCIe; possible LinuxKPI `brcmfmac` later; not Base-MVP |
| Bluetooth | Not implemented | Future |
| Thunderbolt / USB4 | Blocked | FreeBSD has no Thunderbolt/USB4 subsystem; huge dependency |
| USB-A / USB-C external ports | Not implemented | Depends on DWC3 + ATC PHY (+ PCIe for some ports) |
| External storage over USB | Not implemented | Same dependency as USB |
| Ethernet | Not researched | MacBook Air M1 has no Ethernet port (Mac mini/iMac only) |
| GPU (AGX, Metal-class acceleration) | Not implemented | Multi-year effort; see `docs/GPU_ROADMAP.md` |

## 5. What "Tested in VM" proves and does not prove

**Proven by VM logs in this repository**

* FreeBSD 15.2 arm64 kernel and userland compile from unmodified source on
  Apple Silicon host CPU under HVF.
* The official arm64 VM image boots under QEMU `virt` with EDK2 UEFI and
  reaches a login prompt; serial console captures the boot.
* The locally built kernel boots when installed into the VM root
  (`uname -v` shows the locally built date; `/boot/kernel/kernel` SHA-256
  matches the built artifact).
* A self-contained ESP with loader, kernel and a preloaded UFS2 `md_image`
  RAM root boots under QEMU `virt` with FDT only (`acpi=off`), mounts
  `/dev/md0` read-only, and reaches a static bring-up init and `/rescue/sh`
  without any disk root partition.
* FreeBSD's `vt_simplefb` driver probes and initialises a synthetic
  `/chosen/framebuffer` node in a QEMU DTB (1280x800, x8r8g8b8) and creates
  `/dev/ttyv0`, while the PL011 console and OFW bus stay active and ACPI is
  absent (synthetic DT, not Apple display).

**Not proven by VM logs**

* Anything about Apple M1 hardware: AIC, UART clock, watchdog, GPIO, DART,
  ANS2, PCIe, USB, DCP/display, keyboard/trackpad, SMC, Wi-Fi, GPU.
* That the m1n1/U-Boot/macOS-boot-container boot chain works with FreeBSD
  (U-Boot compiled in a FreeBSD VM and `boot.bin` was assembled/validated,
  but neither was executed).
* That FreeBSD's `simplefb` works on Apple display framebuffers or with
  m1n1's actual post-DCP framebuffer node (the VM test uses a synthetic
  node in a QEMU DT).
* That the RAM-root ESP image boots through the Apple firmware/m1n1/U-Boot
  chain, that `hw.fdt.console="/soc/serial@235200000"` reaches a UART on
  Apple hardware, or that the Apple variant's `/m1n1/boot.bin` is loadable
  from the ESP.
* That any driver binds on real Apple hardware.
