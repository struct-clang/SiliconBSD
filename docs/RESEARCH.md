# SiliconBSD — Research Findings

Status: living document, last reviewed 2026-12-28.
All statements below were verified against primary sources: upstream Git
repositories, release archives, source code, and the development host itself.
Where something was *not* verified, it is marked as an open question.

---

## 1. Method and primary sources

| Source | Location | Revision inspected |
|---|---|---|
| FreeBSD source (release) | `https://download.freebsd.org/releases/arm64/15.2-RELEASE/src.txz` (mirror of `freebsd/freebsd-src` tag `release/15.2.0`) | `releng/15.2`, revision `188a89823921`, build 20261211 |
| FreeBSD source (GitHub) | `https://github.com/freebsd/freebsd-src` | `main` = `019bdd6673b6`, `stable/15` = `ba5fc8496504`, `stable/14` = `f7a0717dd4d0` |
| FreeBSD VM images | `https://download.freebsd.org/releases/VM-IMAGES/15.2-RELEASE/aarch64/Latest/` | `FreeBSD-15.2-RELEASE-arm64-aarch64-ufs.qcow2.xz`, SHA-256 verified |
| FreeBSD ports | `https://github.com/freebsd/freebsd-ports` (`graphics/drm-kmod`, `graphics/drm-61-kmod`, `graphics/drm-612-kmod`) | `main`, `drm-kmod` port rev `20261208` |
| Asahi Linux kernel | `https://github.com/AsahiLinux/linux` branch `asahi` | `8488d50bbc52ada419f972adb8625a20d0d096a5` (2026-12-05) |
| Asahi U-Boot | `https://github.com/AsahiLinux/u-boot` branch `asahi` | `b33034a515a068381c4aa28831fb709e91300cd1` (2024-04-07) |
| m1n1 | `https://github.com/AsahiLinux/m1n1` branch `main` | `90426ccbd32c8b1b734a3f51fb1acb5187c971f1` (2026-12-28) |
| Asahi documentation | `https://github.com/AsahiLinux/docs` branch `main` | `91f1406b16b0cd0d2ff9c08d9f3cabc041b33e47` |
| OpenBSD Apple Silicon work | referenced through FreeBSD commit messages / OpenBSD `sys/arch/arm64/dev/` | not yet inspected directly (see §7) |

Host tools and versions measured directly on the development machine are
listed in §2.

---

## 2. Development host (measured 2026-12-28)

| Item | Value |
|---|---|
| Machine | MacBook Air M1 (2020), Apple M1 (`T8103`), 8 cores, 8 GB RAM |
| OS | macOS 27.2.1, Darwin 27.2.0 (`xnu-13432.41.4~25/RELEASE_ARM64_T8103`) |
| Free disk | ~152 GB |
| Compilers | Apple clang 21.0.0 (Xcode CLT), Homebrew LLVM 23.1.6 (`ld.lld`) |
| Build tools | GNU make 3.81, cmake 4.5.1, ninja 1.13.2, python3 3.9.6, **no bmake**, no gmake, no meson, no wget/svn |
| Virtualisation | QEMU 11.1.3 (`qemu-system-aarch64`, accelerators `hvf` and `tcg`), EDK2 firmware `edk2-aarch64-code.fd` |
| Image tools | `qemu-img`, `hdiutil`, `newfs_msdos`, mtools 4.0.50, `xz` 5.8.4 |
| Git | 2.54.0 (Apple Git-157); working directory was **not** a Git repository before this project initialised it |

Key findings:

* QEMU with `-accel hvf -cpu host` boots the official FreeBSD 15.2 arm64
  image and reaches a login prompt in roughly 15–25 s. This is the primary VM
  backend for Milestone 1 (validated, see `docs/TESTING.md`).
* The FreeBSD build system expects a FreeBSD host (bmake and host tools). The
  host has no bmake, so cross-building world from macOS is not supported
  out of the box. The chosen reproducible path is to run an official FreeBSD
  arm64 VM on QEMU/HVF and build *inside* the guest (native-speed build).
* The VM image reports `hw.model: Apple Unknown CPU r0p0 (midr: 610f0000)`
  because HVF exposes the host MIDR to the guest; this is a QEMU `virt`
  machine, **not** an Apple platform and proves nothing about M1 hardware.

---

## 3. FreeBSD release landscape (December 2026)

Observed at `https://download.freebsd.org/releases/arm64/`:

| Release | Date | Notes |
|---|---|---|
| 15.2-RELEASE | 2026-12-12 | current release, `releng/15.2`, revision `188a89823921` |
| 15.1-RELEASE | 2026-06-12 | previous 15.x |
| 14.5-RELEASE | 2026-09-04 | current 14.x |
| 14.4-RELEASE | 2026-03-06 | older 14.x |

Development branches on GitHub: `main` (16-CURRENT), `stable/15`, `stable/14`.
SiliconBSD targets 15.x first (15.2-RELEASE validated in this repository) and
keeps 14.5-RELEASE as the secondary supported branch. Kernel APIs differ
between majors — version-specific glue lives under `Project/freebsd/`.

---

## 4. FreeBSD/arm64 architecture: what exists today

### 4.1 Boot path

1. UEFI firmware (on Apple Silicon this is U-Boot's EFI implementation, see
   §6) loads `\EFI\BOOT\BOOTAA64.EFI`, which is FreeBSD's `loader.efi`
   (`stand/efi/loader`).
2. `loader.efi` loads the kernel and passes metadata via `MODINFOMD_DTBP`
   (`stand/efi/loader/bootinfo.c`, `stand/common/metadata.c`). The DTB comes
   either from the UEFI configuration table (`FDT_TABLE_GUID`) or from a DTB
   file loaded with the loader `fdt` commands (`command_fdt` is built when
   `LOADER_FDT_SUPPORT` is defined).
3. `sys/arm64/arm64/machdep.c:try_load_dtb()` installs the FDT with
   `OF_install(OFW_FDT, 0)` / `OF_init()`, parses `/chosen/bootargs`, and
   `bus_probe()` picks ACPI or FDT according to `kern.cfg.order`
   (default order: ACPI first, then FDT).
4. `fdt_foreach_mem_region()` reads `/memory` only when no EFI memory map
   was passed by loader; on UEFI boots `efihdr`/`efi_map_add_entries()` wins
   (`machdep.c`). `fdt_foreach_reserved_mem()` excludes only
   `/reserved-memory` children that have **both** `no-map` and `reg`
   (`sys/dev/fdt/fdt_common.c`); non-`no-map` reservations rely on the EFI
   memory map, and a zero-length `no-map` reg (e.g. an unfilled preboot
   placeholder) is not a useful reservation. Note: upstream PR #2491 (Oct
   2026) "arm64: Exclude FDT /memreserve/ entries from physical memory map"
   was still under review — check status when integrating m1n1 memory
   reservations.
5. Console: `uart(4)` via FDT (`exynos_uart.c` handles `apple,s5l-uart`).
   FreeBSD's `uart_cpu_fdt_probe()` (`sys/dev/uart/uart_bus_fdt.c`) resolves
   `/chosen/stdout-path` (then `linux,stdout-path`, `stdout`, `stdin-path`,
   `stdin`, then fallback `serial0`) and looks up the compatible class. A
   non-serial `stdout-path` (e.g. `/chosen/framebuffer`) therefore yields no
   UART console unless `hw.fdt.console` overrides the node path
   (`kern_getenv("hw.fdt.console")`).
   For display, `sys/dev/vt/hw/simplefb/simplefb.c` attaches to a
   `simple-framebuffer` child of `/chosen` and supports
   width/height/stride/format — the natural target for a CPU-rendered TTY on
   Apple DCP handoff. It reads `height`, `width`, `stride`, `format`
   (`r5g6b5`, `r8g8b8`, `a8r8g8b8`, `x8r8g8b8`, `x2r10g10b10`) and `reg`
   from a node whose compatible contains `simple-framebuffer` and which is a
   **direct child of `/chosen`**. Verified in 15.2 source:
   `sys/arm64/conf/std.dev` includes `device vt_simplefb`, and arm64
   `GENERIC` includes `std.dev`, so `vt_simplefb` **is compiled into the
   stock arm64 GENERIC kernel** (`sys/conf/files` marks it `optional
   vt_simplefb fdt`). No custom kernel option is needed for simplefb itself.

### 4.2 Apple-specific code already in FreeBSD 15.2

All of the following is in the 15.2 release source and compiled into
`GENERIC` through `include "std.apple"` (`sys/arm64/conf/std.apple`:
`options SOC_APPLE_T8103`, `options FDT`, `device bge`):

| File (`sys/arm64/apple/`) | Compatible | Notes |
|---|---|---|
| `apple_aic.c` | `apple,aic` | AIC v1: IRQs, IPIs, FIQ-routed EL1 timers; multi-die scaffolding (`AIC_MAXDIES 4`) described upstream as untested |
| `apple_pinctrl.c` | `apple,pinctrl` | GPIOLIB-style pinctrl, ported from OpenBSD, no interrupt support |
| `apple_wdog.c` | `apple,wdt` | watchdog + reset; disarmed at attach |
| `exynos_uart.c` | `apple,s5l-uart`, `samsung,exynos4210-uart` | 8250-like Samsung UART with Apple "s5l" variant |

Other Apple-enabling changes present in 15.2 (from `git log` of
`freebsd/freebsd-src` and the tree itself):

* `arm64: Add support for FIQs` (needed because Apple wires the architected
  timers to FIQ).
* `arm64: add a spin-table implementation for Apple Silicon` (M1 has no EL3 /
  no PSCI; secondary cores are released through DT `cpu-release-addr`).
* `arm64: ofw: respect the nonposted-mmio prop in OF_decode_addr()` and
  `bus_space` `BUS_SPACE_MAP_NONPOSTED` in `nexus.c`.
* `arm64: set FPEN if we're stuck with HCR_EL2.E2H`.
* CPU identification: `sys/arm64/arm64/identcpu.c` knows `CPU_IMPL_APPLE`
  0x61 and part numbers for M1 (Icestorm/Firestorm, Pro/Max) and M2
  (Blizzard/Avalanche, Pro/Max). M3/M4 part IDs were not found in the 15.2
  source inspected; they are not needed for the MacBook Air M1 target and
  were not researched further.
* `sys/contrib/device-tree/src/arm64/apple/` contains imported Linux Apple
  device trees (generated by `AsahiLinux/linux` scripts) including
  `t8103.dtsi`, `t8103-j274.dts` (Mac mini M1, board `j274`), `t8103-j293.dts`
  (MacBook Pro 13" M1), `t8103-j313.dts` (MacBook Air M1, board `j313`,
  `MacBookAir10,1`), `j456`, `j457`, etc.

### 4.3 Generic ARM64 drivers relevant to Apple Silicon

| Subsystem | FreeBSD 15.2 | Gap for Apple Silicon |
|---|---|---|
| PCIe host | `sys/dev/pci/pci_host_generic_fdt.c`: `pci-host-ecam-generic`, `arm,gem5_pcie`, and ECAM variants for Marvell/Synopsys | Apple PCIe ("apple,pcie") needs power/clocks/PHYs/MSI init before it is ECAM-compliant; needs a dedicated host driver |
| NVMe | `sys/dev/nvme` PCI driver; quirks for Apple T2 ANS2 (`0x2005106b`) only | M1 "ANS2" is a platform device with its own registers + RTKit + SART/NVMMU; not a PCI NVMe controller |
| USB xHCI | `generic_xhci_fdt.c` (`generic-xhci`, Marvell compatibles) | Apple USB uses DWC3 + ATC PHY; no Apple glue |
| USB DWC3 | `sys/dev/usb/controller/dwc3/dwc3.c` (`snps,dwc3`) with Rockchip/Allwinner glue only | Needs an `apple,t8103-dwc3` glue driver, reset/PHY/power handling, and ATC PHY support |
| IOMMU | `sys/arm64/iommu` (SMMUv3), `sys/dev/iommu` | No Apple DART driver. Upstream commit message (D39823) says an initial DART bypass driver was planned but is **not present** in 15.2 (`grep` finds no DART code) |
| Interrupts | `gic_v3_fdt.c` (GICv3) | Apple M1 uses AIC, not GIC; covered by `apple_aic.c` for AIC v1 |
| SMC / power | none | No SMC or SPMI drivers in stock FreeBSD 15.2 (PMGR/RTKit/SART/mailbox/DART/SMC core/SMC hwmon cell now exist only as out-of-tree, compile/load-tested project modules); no cpufreq/cpuidle |
| Display | `vt(4)`, `simplefb` (FDT `simple-framebuffer` under `/chosen`) | Needs a producer of the simple-framebuffer (m1n1/DCP handoff or native DCP driver) |
| Input | `hidbus`, `hkbd`, `hmt`, `spibus` | No Apple SPI controller driver, no SPI-HID transport (keyboard/trackpad) |
| GPIO | `sys/dev/gpio` + `apple_pinctrl.c` (no IRQs) | GPIO interrupt support missing (needed for e.g. PCIe PERST? — verify) |
| LinuxKPI / DRM | `sys/compat/linuxkpi` in base; `linuxkpi` kernel module builds from base source | In-kernel DRM/KMS drivers are **not** in base; ports `graphics/drm-kmod` only supports `amd64` (`_DRM_ARCHS=amd64`, drm-612 for `OSVERSION >= 1500509`, drm-515 otherwise). There is no arm64 DRM/LinuxKPI GPU stack available as a port today |

### 4.4 Firmware and licensing

* FreeBSD source is BSD-2-Clause / BSD-3-Clause / MIT / others; new
  SiliconBSD code is BSD-2-Clause unless noted.
* Asahi Linux kernel code is `GPL-2.0` (many drivers `GPL-2.0-only OR MIT`,
  `GPL-2.0-or-later`). Porting GPL-2.0-only Linux code into the FreeBSD kernel
  creates a GPL-2.0 kernel module (allowed: GPLv2 is compatible with the
  BSD-licensed kernel for a module, but the resulting module is GPL-2.0 and
  its source must be provided). **Only files explicitly dual-licensed
  (e.g. `GPL-2.0-only OR MIT`) can be imported under a permissive license,
  and the original notices must be kept.**
* m1n1: MIT up to v1.9.9; **GPL-2.0-or-later from v2.0.0**.
* Asahi U-Boot: GPL-2.0-or-later (U-Boot project license).
* Apple device trees in FreeBSD `sys/contrib/device-tree` are dual
  BSD-2-Clause/GPL-2.0 (Linux DT import).
* Apple firmware (DCP, ANS, ACIO, etc.) is not redistributable; Asahi relies
  on firmware already loaded by iBoot or extracted from macOS. Any SiliconBSD
  driver loading Apple firmware must respect the same constraints.

---

## 5. Asahi Linux: subsystem implementations

All paths relative to `AsahiLinux/linux` (`asahi` branch, commit `8488d50`).
Line counts are from that revision.

| Subsystem | Files | Lines | License (SPDX) | Hardware facts |
|---|---|---|---|---|
| Storage (ANS2) | `drivers/nvme/host/apple.c` | 1831 | GPL-2.0 | Platform device `apple,t8103-nvme-ans2` (also `t8015`, `t8132`, `apple,nvme-ans2`); register block includes coprocessor CPU control, boot status `0xde71ce55`, admin/IO queue doorbells, NVMMU and per-TCB DMA state; talks to ANS firmware over RTKit (`apple_rtkit_init`), maps buffers via SART; hooks into Linux `nvme_ctrl_ops`/blk-mq; no firmware file request — firmware is started by iBoot |
| PCIe | `drivers/pci/controller/pcie-apple.c` | 1012 | GPL-2.0 | `apple,pcie` (`t8103`), `apple,t6020-pcie`; HW is ECAM compliant after init; enables power/clocks/PHYs, "a number of register pokes", MSI mapping, per-port INTx/mgmt/error interrupts |
| DART IOMMU | `drivers/iommu/apple-dart.c` | 1787 | GPL-2.0-only | DART variants (DART, DART-DCP, DART-DISP0, etc.), page tables, L2 tables, IO page faults |
| Interrupt controller | `drivers/irqchip/irq-apple-aic.c` | 1136 | GPL-2.0-or-later | AIC v1 and AIC v2 (multi-die, t602x); FIQ timers; Apple-specific IPIs |
| GPIO / pinctrl | `drivers/pinctrl/pinctrl-apple-gpio.c` | 555 | GPL-2.0-only | OpenBSD-derived in FreeBSD already |
| Watchdog | `drivers/watchdog/apple_wdt.c` | 239 | GPL-2.0-only OR MIT | FreeBSD already has `apple_wdog.c` |
| SMC | `drivers/mfd/macsmc.c`, `rtc-macsmc.c`, `drivers/hwmon/macsmc-hwmon.c`, reboot/poweroff, gpio | 507+ | GPL-2.0-only OR MIT (mfd, rtc, hwmon) | SMC mailbox protocol; RTC, hwmon, reboot, poweroff, GPIO cells; hwmon exposes DT-described `flt `/`ioft` sensors |
| SPMI | `drivers/spmi/spmi-apple-controller.c` (+ SPMI core) | 495 | GPL-2.0 | Apple SPMI controller for PMICs (PMU/regulators) |
| PMGR / power domains | `drivers/pmdomain/apple/pmgr-pwrstate.c`, `drivers/soc/apple/apple-pmgr-misc.c`, `drivers/cpufreq/apple-soc-cpufreq.c` | — | GPL-2.0-only OR MIT / GPL-2.0-only | power state machines, cpufreq (DVFS) |
| RTKit / SART / mailbox | `drivers/soc/apple/rtkit.c`, `rtkit-helper.c`, `sart.c`, `mailbox.c`, `dockchannel.c` | — | GPL-2.0-only OR MIT | Coprocessor boot protocol (ASC mailboxes), shared memory, SART DMA remapper |
| Clocks / resets | `drivers/clk/clk-apple-nco.c`, `drivers/reset/reset-apple-cio.c` | — | GPL-2.0-only OR MIT | NCO clocks, CIO resets |
| SPI | `drivers/spi/spi-apple.c` | — | GPL-2.0 | `apple,t8103-spi` / `apple,spi` controller |
| HID over SPI (keyboard/trackpad) | `drivers/hid/spi-hid/spi-hid-apple-core.c`, `spi-hid-apple-of.c`, `drivers/hid/spi-hid/` | — | GPL-2.0 | `apple,spi-hid-transport`; internal keyboard and trackpad are SPI-HID devices |
| Display (DCP) | `drivers/gpu/drm/apple/dcp.c` (1428), `iomfb.c`, `iomfb_v12_3/v13_3/v14_7.c`, `dcp_backlight.c`, `dptxep.c`, `systemep.c`, `ibootep.c`, `epic/`, `afk.c`, `parser.c` | — | GPL-2.0-only OR MIT | `apple,dcp` / `apple,dcpext` / `t8112` / `t6020`; DCP is an RTKit coprocessor with endpoints (system, IOMFB, IBOOT, DPTX, AV); Linux drives IOMFB swap/planes directly |
| GPU (AGX) | `drivers/gpu/drm/asahi/` — **Rust** driver (`driver.rs`, `gpu.rs`, `mmu.rs`, `queue/`, `fw/`, `hw/`, ...) | large | GPL-2.0-only OR MIT | Linux DRM + Rust-for-Linux kernel abstractions, firmware commands, UAPI for Mesa; requires kernel Rust |
| USB3 / USB-C PHY | `drivers/usb/dwc3/dwc3-apple.c` (523), `drivers/phy/apple/atc.c` (2552), `dptx.c` | — | GPL-2.0 / GPL-2.0 OR BSD-2-Clause | `apple,t8103-dwc3` glue; `apple,t8103-atcphy` (USB4/DP/USB3 combo PHY), Type-C/DP alt mode; depends on Linux DWC3, generic PHY, Type-C class, reset/clk/pmdomain |
| Thunderbolt / USB4 | `drivers/thunderbolt/apple.c` (1028) + Linux Thunderbolt/USB4 core (`nhi.c`, `tb.c`, `tunnel.c`, `usb4.c`, `switch.c`, ...) | — | GPL-2.0 | Apple NHI (Native Host Interface); boots the ACIO RTKit coprocessor, applies tunables, rings; then depends on the complete Linux Thunderbolt/USB4 subsystem (no FreeBSD counterpart) |
| Audio / Wi-Fi / BT / camera | not in selected paths | — | — | Out of scope for Base; Wi-Fi is Broadcom PCIe (brcmfmac) |

#### SMC source review (verified 2026-12-31)

The SMC is a coprocessor reached through RTKit endpoint `0x20` over its
own ASC mailbox, with a shared-memory window inside the SMC `sram` region.
The upstream Asahi files inspected (`third_party/asahi-linux/drivers/mfd/
macsmc.c`, `include/linux/mfd/macsmc.h` and
`drivers/hwmon/macsmc-hwmon.c`, revision `8488d50`) are
`GPL-2.0-only OR MIT`, so the core protocol and the hwmon cell are ported
under MIT with the upstream notices retained.  Verified protocol facts used
by `apple_smc` / `apple_smc_hwmon`:

* DT node `/soc/smc@23e400000` has two register windows: `smc`
  0x23e400000+0x4000 and `sram` 0x23fe00000+0x100000, plus `mboxes`
  pointing at `/soc/mbox@23e408000`; it has no `power-domains`, clocks or
  resets.  Child nodes in the target DTB are `gpio`, `reboot`, `hwmon`,
  `rtc` (`apple,smc-gpio`, `apple,smc-reboot`, `apple,smc-hwmon`,
  `apple,smc-rtc`).  `apple_smc` instantiates them as `ofw_bus` child
  devices; only `apple,smc-hwmon` currently has a driver
  (`apple_smc_hwmon`), while `gpio`/`reboot`/`rtc` remain unattached.  The
  SMC node appears immediately before its mailbox sibling in DT order
  (static audit T27/T29, `make check-smc`).
* SMC commands are 64-bit messages carried as RTKit endpoint messages:
  message `0x10` read key, `0x11` write key, `0x12` get key by index,
  `0x13` get key info, `0x17` initialize, `0x18` notification, `0x20`
  combined read/write key; fields encode size, write size, sequence id
  (4 bits) and command; a reply status is returned as the payload size
  field.  Upstream uses a 500 ms command timeout and a `0x1000`-byte
  shared-memory size (the true size is unknown).
* Key info is 6 bytes `{size, be32 type, flags}` stored in shared memory;
  key enumeration reads a 4-byte key count then queries indices, and
  key data is byte-swapped for 32-bit integer keys (`swab32`) in the
  enumeration helper.  The upstream driver initializes the endpoint, reads
  the key count, writes the `#KEY` flag, and enables notifications via the
  `NTAP` flag.
* Upstream registers RTC, hwmon, reboot/poweroff and GPIO cells, plus an
  atomic mode (`enter_atomic`/`write_atomic`) used by the reboot/poweroff
  path.  The hwmon cell is now ported (`apple_smc_hwmon`) as an SMC child
  device; RTC, reboot/poweroff, GPIO and atomic mode are not ported.  The
  hwmon cell reads `apple,smc-hwmon` child nodes whose names start with
  `current-`, `fan-`, `power-`, `temperature-` or `voltage-`; each sensor
  has a 4-character `apple,key-id` and optional `label`, and upstream reads
  only `flt ` (32-bit IEEE-754 float) and `ioft` (48.16 fixed point) keys,
  scaled by 1000 for temperature/voltage/current, 1,000,000 for power and 1
  for fans (Linux hwmon units).  Upstream's `fan_control` write path is
  unsafe and intentionally not ported; the FreeBSD cell is read-only.  On
  `t8103-j313.dtb` the static audit finds 11 sensor children
  (`current=1`, `power=4`, `temp=4`, `voltage=2`; no fan nodes on this
  fanless MacBook Air).  Sensor reads and conversions have not executed on
  hardware (see `drivers/soc/README.md`, T29–T31).

### 5.1 m1n1 (bootloader / experimentation runtime)

* Built as `build/m1n1.macho` or `build/m1n1.bin`; on macOS the Makefile
  explicitly supports Homebrew LLVM/lld (README) — relevant for local builds.
* Can run *payloads* by concatenation: kernel images, DTBs, initramfs. Asahi
  chains `m1n1.bin` + DTBs + compressed U-Boot.
* `src/smp.c` initializes the spin table, fills `cpu-release-addr` in the DT
  (`src/kboot.c`), supports WFE spin mode (`smp_set_wfe_mode(true)`), brings
  up secondary cores directly; `main.c` calls `aic_init()`, `smp_init()`,
  disables the watchdog, then runs the payload.
* `src/dcp.c`, `src/dcp_iboot.c`, `src/display.c`, `src/fb.c`: m1n1 can
  initialize DCP through the iBoot endpoint and provide a framebuffer — the
  likely source of a `simple-framebuffer` for a FreeBSD TTY without writing a
  DCP driver.
* `src/chainload.c`: chainload support (loads another payload from memory or
  disk, reserves SEPFW memory, passes bootargs); `src/kboot.c` builds patches
  for a Linux kernel (not used for FreeBSD).
* `src/main.c` runs `next_stage.entry(...)` directly at m1n1's current EL
  (m1n1 enters at EL2 or drops EL3→EL1); it does not drop to EL1 for the
  payload. `kboot.c:dt_set_fb()` fills `/chosen/framebuffer` with `reg`,
  `width`, `height`, `stride` and a format string (`x8r8g8b8` /
  `x2r10g10b10` / `r5g6b5`), deletes `status`, and adds
  `/reserved-memory/framebuffer@<base>` (`compatible = "framebuffer"`,
  `no-map`) via `dt_get_or_add_reserved_mem()`; the ISP heap is only filled
  when ISP is initialized (otherwise the placeholder may keep `reg = 0`).
* `src/nvme.c`, `src/pcie.c`, `src/dart.c`, `src/pmgr.c` document register
  sequences that are useful references for native drivers.
* Existing FreeBSD-specific host tool: `proxyclient/tools/freebsd.py`
  (present at pinned `90426cc`). It loads U-Boot, a DTB and optional
  loader/kernel into memory via the m1n1 proxy, rewrites U-Boot's `bootcmd`
  (`bootefi` from memory or `nvme_boot` from ESP), sets `/chosen/bootarg`
  and calls `kboot_prepare_dt()`/`kboot_boot()`. Its comments say it
  historically expected a modified FreeBSD loader to treat the kernel like
  an initramfs; it has not been validated with our 15.2 loader/kernel. This
  is a research lead for tethered development, not a tested path. m1n1
  proxy also provides a USB virtual UART (`proxyclient/tools/picocom-sec.sh`,
  `docs/sw/tethered-boot*.md`); see `docs/SERIAL_CAPTURE.md`.

### 5.2 Asahi U-Boot (`AsahiLinux/u-boot` branch `asahi`)

* `configs/apple_m1_defconfig` (despite the name supports all Apple Silicon
  machines), `arch/arm/mach-apple/` (`board.c`, `lowlevel_init.S`,
  `rtkit.c`, `rtkit_helper.c`, `sart.c`), `board/apple/mac/`.
* Exposes UEFI services; the default boot flow loads
  `\EFI\BOOT\BOOTAA64.EFI` from the EFI System Partition and passes the FDT
  pointer to the next stage. This is what makes booting `loader.efi`
  feasible without a FreeBSD-specific bootloader.
* Branch head inspected: `b33034a5` (2024-04-07); the Asahi boot stack is
  installed as `m1n1.bin + dtbs + u-boot-nodtb.bin.gz` concatenated into
  `boot.bin` on the ESP.
* Build note: U-Boot must be linked with GNU ld, not FreeBSD `ld.lld`.
  `ld.lld` mis-linked the `.bss ADDR(.rela.dyn) (OVERLAY)` script and emitted
  an ARM64 Image header `image_size=0x80000` smaller than the binary, which
  m1n1 `payload.c:load_kernel()` rejects (`assert(size <= image_size)`).
  GNU ld 2.44 produces a valid header (`image_size=0x11c110` for a
  0xaa6d8-byte image) and places `.bss` at the overlay address.
* Known limitations from Asahi docs: some USB-A ports need non-redistributable
  firmware; certain USB topologies fail; poweroff is not available in U-Boot.
* `arch/arm/mach-apple/board.c:board_fdt_blob_setup()` takes U-Boot's control
  DT from m1n1's `fw_dtb_pointer`. `ft_board_setup()` rewrites
  `/chosen/stdout-path` to `/chosen/framebuffer` when not at EL1 (EL1 means
  it is running under the m1n1 hypervisor), a keyboard device exists, the
  `stdout` env contains `vidconsole` (Apple `mac.env` default:
  `stdout=vidconsole,serial`), and `/chosen/framebuffer` is enabled. Because
  m1n1 jumps to U-Boot at its own EL, a standalone M1 boot likely hits this
  rewrite. FreeBSD mitigation: `hw.fdt.console="/soc/serial@235200000"` in
  `/boot/loader.conf`, validated on QEMU `virt` with a rewritten
  `stdout-path` (`make vm-fdt-console`).
* `lib/efi_loader/efi_helper.c:efi_install_fdt()`: if
  `CONFIG_GENERATE_ACPI_TABLE` is enabled, U-Boot ignores the DT (carving out
  its reservations only); otherwise it copies the FDT, calls
  `image_setup_libfdt()`, carves out reservations and installs
  `efi_guid_fdt` in the EFI configuration table. The built
  `apple_m1_defconfig` (`build/uboot/u-boot.cfg`) has `CONFIG_SUPPORT_ACPI 1`
  but no `CONFIG_ACPI` / `CONFIG_GENERATE_ACPI_TABLE`, so the EFI FDT path
  should be active. Compile-time finding, not yet observed on hardware.

---

## 6. Boot architecture: a FreeBSD path on Apple Silicon

Target flow (to be validated in Milestone 2 — **not yet tested on hardware**):

```
iBoot -> m1n1 (stage 1/2, ADT parsing, AIC/SMP init, DCP/framebuffer optional)
      -> U-Boot (Asahi, UEFI + EFI services, FDT handoff)
      -> \EFI\BOOT\BOOTAA64.EFI  (FreeBSD loader.efi)
      -> /boot/kernel/kernel     (FreeBSD arm64, FDT attach via MODINFOMD_DTBP)
```

Open technical questions:

1. **Which DTB does FreeBSD get?** Asahi's Linux DTBs are Linux-oriented
   (descriptions of Apple hardware, linux-only properties). FreeBSD's FDT
   bus only binds drivers whose compatibles it knows (`apple,aic`,
   `apple,pinctrl`, `apple,wdt`, `apple,s5l-uart`, `simple-framebuffer`,
   `pci-host-ecam-generic`, `snps,dwc3`, `apple,nvme-ans2` once written...).
   Unknown nodes are ignored, so the Linux DTB should be usable as a
   hardware description. Verified in source: FreeBSD's
   `stand/efi/fdt/efi_fdt.c:fdt_platform_load_dtb()` reads the DTB from the
   **UEFI configuration table `FDT_TABLE_GUID`** (`efi_get_table()`) and
   prints `Using DTB provided by EFI at %p`; the loader does *not* call the
   `EFI_DT_FIXUP_PROTOCOL`, only its own overlay fixups
   (`fdt_platform_fixups()` → `fdt_apply_overlays()`, adding a
   `fixup-applied` property to `/chosen`). On the U-Boot side, the EFI boot
   manager path (`boot/bootmeth_efi_mgr.c` → `lib/efi_loader/efi_bootmgr.c`
   → `efi_install_fdt(fdt)`) installs U-Boot's control FDT into the EFI
   config table when `CONFIG_GENERATE_ACPI_TABLE` is off; the built
   `apple_m1_defconfig` has that option disabled (`build/uboot/u-boot.cfg`).
   U-Boot's control FDT comes from m1n1 via `fw_dtb_pointer`. So `loader.efi`
   should pick up the m1n1/U-Boot-modified FDT; the exact contents after
   U-Boot relocation/fixup are still to be verified on hardware (or in a
   QEMU U-Boot run) in Milestone 2.
2. **Memory reservations**: m1n1/U-Boot reserve regions for firmware, SEP,
   framebuffer, etc. in the DT (reserved-memory / memreserve). FreeBSD
   15.2's handling of `/memreserve/` was being fixed upstream (PR #2491) —
   verify behavior with a real DT.
3. **SMP**: FreeBSD reads `enable-method = "spin-table"` and
   `cpu-release-addr` from `/cpus/cpu@N`. m1n1 patches `cpu-release-addr`.
   Does U-Boot preserve that property when handing the DT to FreeBSD? Verify.
   U-Boot on Apple Silicon may use PSCI? (No EL3; U-Boot implements PSCI in
   EL2? — verify; if PSCI is exposed, FreeBSD prefers PSCI automatically.)
4. **EL2**: iBoot starts m1n1 at EL2; m1n1 → U-Boot → OS. FreeBSD runs at EL1
   with HCR_EL2.E2H stuck (handled in 15.2 code).
5. **Watchdog**: iBoot watchdog must be disabled/handled by m1n1/U-Boot;
   FreeBSD `apple_wdog` disarms on attach.
6. **Console**: U-Boot's DT `/chosen/stdout-path` should reference the
   `apple,s5l-uart` node (serial) so `uart(4)` becomes console, but its
   `ft_board_setup()` may rewrite it to `/chosen/framebuffer` on a normal
   standalone boot (see §5.2). FreeBSD's `uart_bus_fdt.c` checks
   `hw.fdt.console` first; setting `hw.fdt.console="/soc/serial@235200000"` in
   `/boot/loader.conf` was validated on QEMU `virt` with a rewritten
   `stdout-path` (`make vm-fdt-console`). For display, a
   `simple-framebuffer` child of `/chosen` is needed; m1n1 `dt_set_fb()`
   fills the Asahi DTB node when its display/framebuffer init produced video
   args, or a native DCP driver could register one later. Whether m1n1's
   framebuffer is handed to U-Boot/FreeBSD as expected, and which console
   can be captured on a standalone MacBook Air M1, remain unverified.
7. **Native hardware testing** requires explicit user approval and a recovery
   plan; nothing in this repository touches the host boot configuration.

---

## 7. Related work (non-Asahi)

* **OpenBSD/arm64 Apple Silicon**: FreeBSD's `apple_pinctrl.c` is explicitly a
  port of OpenBSD work (commit message, D49630), and the watchdog register
  definitions came from OpenBSD (D39824). OpenBSD's `sys/arch/arm64/dev/`
  (`aplaic`, `aplintc`, `aplpmu`, `aplpinctrl`, `aplsmc`, `aplspi`, `apldcp`,
  `apldma`, `aplnco`, `apldart`, etc.) is a valuable secondary reference for
  small native drivers, especially AIC v2, SMC, DCP and DART. Not yet audited
  file-by-file (see §8).
* **FreeBSD upstream Apple Silicon work** is driven mainly by Kyle Evans
  (`kevans`) and Andrew Turner; commits landed between 2022 and 2025 cover
  AIC, watchdog, pinctrl, UART, FIQ, spin-table, nonposted MMIO and CPU IDs.
  The initial `std.apple` commit states the intent to support M1 with `bge`
  (Ethernet on Mac mini/iMac), and an initial DART bypass driver was planned
  but not upstreamed in 15.2.
* **Linux-user ProBSD (`LinuxUser207/ProBSD`)**: a GitHub repository titled
  "FreeBSD for Apple Silicon, Only in VM" — it only contains build scripts
  and documentation, no kernel code (verified 2026-12-28).
* **FreeBSD forums / mailing lists**: not yet mined systematically; the
  project's `freebsd-arm@` archive search is an open research task.

---

## 8. Technical limitations and open questions

1. Actual M1 hardware has **not** been tested by this project. All VM results
   are virtual-machine results only.
2. DART: no complete FreeBSD driver yet (bypass-first foundation exists);
   whether bypass mode is sufficient for PCIe and USB (DWC3 uses 32-bit or
   64-bit DMA limits) is unverified on hardware.  ANS2 on T8103 is **not** a
   DART consumer: its DT node references SART (`apple,sart`), not DART.
3. ANS2 storage: needs a native FreeBSD driver (platform device, RTKit, SART,
   NVMMU, TCB/DMA descriptors).  An `apple_ans` foundation now
   exists (`drivers/storage/apple_ans/`, conservative attach + RTKit shmem
   callbacks + read-only sysctls + pure boot/TCB/queue/NVMe admin+identify
   helpers unit-tested with fake registers and a fake admin-controller model
   in VM, compile/VM load only; opt-in RTKit boot/reset path implemented
   behind `dev.apple_ans.<unit>.boot=1` and opt-in admin queue/controller
   init + read-only Identify Controller/Namespace probe behind
   `dev.apple_ans.<unit>.probe=1`, both never run; no interrupt handler, IO
   queue or disk path).  Register-level facts are in
   `drivers/nvme/host/apple.c`;
   the FreeBSD NVMe core's admin/IO queue model is reusable but the Apple
   driver is not a PCI NVMe controller.
4. PCIe: Apple host bridge init sequence (PHY, clocks, power, MSI) needs a
   FreeBSD native driver; generic ECAM alone is insufficient. Check whether
   MSI support requires FDT `msi-parent`/ITS equivalent or Apple-specific
   MSI controller (`apple,pcie` has its own MSI mechanism in AIC: "AIC
   MSI"? An ITS-like "APCIE" MSI? — verify in `pcie-apple.c`).
5. USB4/Thunderbolt: depends on a huge Linux subsystem with no FreeBSD
   equivalent; no realistic short-term native port. USB3/xHCI via DWC3+ATC is
   more tractable.
6. Keyboard/trackpad: SPI-HID transport; FreeBSD has `spibus`/`hidbus` but the
   HID-over-SPI protocol layer and Apple-specific quirks would have to be
   written. External USB keyboard is the documented fallback.
7. Display: a CPU-rendered TTY needs either (a) m1n1/U-Boot to leave a
   framebuffer described as `simple-framebuffer` in `/chosen` (lowest effort),
   or (b) a native DCP driver (large: RTKit + IOMFB + endpoint protocol).
   FreeBSD's `simplefb` vt backend exists and should be tested with a
   synthetic DT in QEMU (planned verification).
8. LinuxKPI/DRM on arm64: ports DRM is amd64-only; the AGX driver is Rust and
   depends on DRM/GEM/scheduler + Rust-for-Linux. No near-term GPU plan beyond
   the roadmap document.
9. FreeBSD 15.2 `GENERIC` has `SOC_APPLE_T8103` enabled. For a SiliconBSD
   kernel config we may want a dedicated `SILICONBSD` config (GENERIC +
   Apple options) — verify first whether extra options are needed at all.
10. Licensing: files that are `GPL-2.0-only OR MIT` (e.g. mfd/macsmc,
    hwmon/macsmc-hwmon, apple_wdt, dcp, iomfb, asahi GPU; `macsmc` and
    `macsmc-hwmon` are now reused under MIT by `apple_smc` /
    `apple_smc_hwmon`) can be reused under MIT; files that are
    `GPL-2.0` only (apple.c ANS, pcie-apple, thunderbolt, spi-hid, dwc3-apple,
    spi-apple, DART, SPMI) must either be ported as GPL-2.0 modules (with
    source obligations) or reimplemented natively from the documented
    register behaviour (clean-room / BSD). Decide per driver and document.
11. FreeBSD `src.txz` 15.2 (build date 20261211) matches `releng/15.2`
    revision `188a89823921`; `stable/15` has since moved to `ba5fc8496504`.
    Track both: release tag for reproducibility, stable branch for fixes.
12. U-Boot Asahi branch is from 2024-04; check whether a newer branch
    (`asahi-next`, `asahi-releng`) is the current recommendation for M1.
13. Physical console/root constraints for a first M1 boot: FreeBSD 15.2 has
    no functional Apple ANS2 storage driver (the out-of-tree `apple_ans`
    foundation has unvalidated opt-in RTKit boot/reset and read-only
    admin/identify probe paths but no IO queue or disk attachment) and no
    Apple PCIe/DWC3/USB driver, so even if the
    kernel loads from an ESP it cannot mount a root filesystem (expected
    `mountroot` panic). A standalone m1n1/U-Boot boot has no host-side serial
    port; m1n1 proxy provides a USB virtual UART, while the display path is
    `simplefb`. A concrete console capture and recovery plan is required
    before any physical test.

---

## 9. Reproducibility notes

* Release source `src.txz` SHA-256:
  `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d`
  (verified against the release `MANIFEST`).
* VM image SHA-256: recorded in `tests/logs/` and `docs/BUILDING.md`.
* Upstream revisions and licenses are tracked in `docs/UPSTREAM.md`.
