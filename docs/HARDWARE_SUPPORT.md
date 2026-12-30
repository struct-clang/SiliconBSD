# SiliconBSD — Hardware Support Matrix

Last updated: 2026-12-28.
Target machine: **MacBook Air (M1, 2020)** — Apple M1 (`T8103`), board `j274`.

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
| Unmodified FreeBSD 15.2 arm64 kernel + world build | Compiles | Built in build VM (`tests/logs/freebsd-15.2-buildkernel.log`, `freebsd-15.2-buildworld.log`) |
| FreeBSD 15.2 arm64 boot in UEFI VM (QEMU `virt`, EDK2) | Tested in VM | `tests/logs/vm-boot-15.2-smoke.log` |
| Boot of locally built kernel in VM | Tested in VM | `tests/logs/vm-build-session.log` + `freebsd-15.2-installed-facts.txt` |
| Boot chain iBoot → m1n1 → U-Boot → `loader.efi` → FreeBSD kernel on M1 | Researching | Boot flow documented in `docs/RESEARCH.md` §6, `docs/ARCHITECTURE.md` §3; **not constructed or tested yet** |
| Physical boot on MacBook Air M1 | Not tested on physical hardware | Requires explicit user approval and recovery plan |
| DT handoff with `cpu-release-addr` / `/chosen/stdout-path` / reserved-memory | Researching | FreeBSD code audited (`stand/efi/loader`, `mp_machdep.c`); needs verification on real DT + U-Boot |
| FDT bus attach in FreeBSD kernel | Compiles | Upstream arm64 FDT support in 15.2 |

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
| PMGR power domains / clock gates | Not implemented | Needed to power up PCIe, USB, DCP, ANS; critical dependency |
| ASC mailbox / RTKit / SART core | Not implemented | Needed by ANS2, DCP, ACIO; MIT-licensed upstream logic exists (RTKit/SART) |
| DART IOMMU | Not implemented | No FreeBSD DART driver; bypass vs page tables under investigation |
| ANS2 internal NVMe storage | Not implemented | Native driver needed; Asahi `nvme/host/apple.c` is the register reference; FreeBSD `nvme(4)` core reusable |
| PCIe host bridge (`apple,pcie`) | Not implemented | Generic ECAM driver cannot initialise the Apple controller alone |
| USB3 / USB-C (DWC3 + ATC PHY) | Not implemented | FreeBSD has DWC3 core; Apple glue and ATC PHY not ported |
| SMC (System Management Controller) | Not implemented | Needed for poweroff/reboot, RTC, sensors |
| SPMI controller + PMIC/regulators/battery | Not implemented | No SPMI bus in FreeBSD |
| CPU frequency scaling (cpufreq) | Not implemented | PMGR based |

## 4. User-facing hardware (MacBook Air M1)

| Component | Status | Notes |
|---|---|---|
| Internal display (text TTY) | Not implemented | Plan: `simple-framebuffer` handed over by m1n1/U-Boot → FreeBSD `vt(4)`/`simplefb` (exists in 15.2, not yet wired or tested with synthetic DT) |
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

**Not proven by VM logs**

* Anything about Apple M1 hardware: AIC, UART clock, watchdog, GPIO, DART,
  ANS2, PCIe, USB, DCP/display, keyboard/trackpad, SMC, Wi-Fi, GPU.
* That the m1n1/U-Boot/macOS-boot-container boot chain works with FreeBSD.
* That FreeBSD's `simplefb` works on Apple display framebuffers.
* That any driver binds on real Apple hardware.
