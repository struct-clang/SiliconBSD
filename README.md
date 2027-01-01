# SiliconBSD

<div align="center">
  <img src="icon.png" width="256" height="256" alt="Project icon" />
  <p>Project logo</p>
</div>

**A native FreeBSD-based operating system for Apple Silicon Macs.**

Target hardware for the first port: **MacBook Air (M1, 2020)** — Apple M1
(`T8103`), board `j313` (MacBookAir10,1). 

SiliconBSD is an independent FreeBSD distribution: unmodified upstream
FreeBSD kernel and userland with native Apple Silicon hardware support. It
does **not** use Linux as its kernel or userspace; Asahi Linux and m1n1 are
used as hardware documentation and (for m1n1/U-Boot) as the boot-time
firmware chain.

> **Honest status:** SiliconBSD is at the very beginning. Proven in this
> repository: the pinned, unmodified FreeBSD 15.2-RELEASE arm64 kernel and
> world build in a QEMU/HVF VM on an Apple Silicon host, install into the VM
> disk, and the locally built kernel reboots and boots (virtual hardware only
> — see `docs/TESTING.md`). m1n1 and 51 Apple Silicon board DTBs are built on
> the host; Asahi U-Boot is built in a FreeBSD arm64 VM with GNU ld; `boot.bin`
> is assembled and its payload structure validated on the host, and both ESP
> images pass a host-side GPT/FAT/loader.conf/static payload check
> (`make check-boot`). The FreeBSD
> `loader.efi` → kernel FDT handoff path and the `hw.fdt.console` override
> for a rewritten `/chosen/stdout-path` were validated in a QEMU `virt` VM
> (QEMU-generated DTB, `acpi=off`), as was `vt_simplefb` attach with a
> synthetic framebuffer DT. A self-contained RAM-root ESP image
> (static bring-up init + `/rescue/sh`, preloaded `md_image` root) was built
> host-side and booted end to end in QEMU `virt` with FDT only; an Apple
> `j313` variant with `boot.bin` is assembled on the host but not booted or
> installed. **The m1n1/U-Boot boot chain has not been booted in a VM or on
> physical hardware, and nothing has been tested on physical Apple Silicon
> hardware.** The native Apple SoC kernel modules (`apple_sart` SART DMA
> filter, `apple_mailbox` ASC/M3 coprocessor mailbox, `apple_rtkit` RTKit IPC
> core, `apple_pmgr` PMGR power-state/reset controller, `apple_dart`
> bypass-first DART IOMMU foundation, `apple_smc` SMC core key protocol with
> an `ofw_bus` child-cell framework, and `apple_smc_hwmon` read-only SMC sensor
> cell) and the `apple_ans` ANS2 storage foundation (conservative
> attach, diagnostic sysctls, RTKit shared-memory callbacks, an explicit
> opt-in RTKit boot/reset path via `dev.apple_ans.<unit>.boot=1`, and an
> explicit opt-in admin queue/controller init + read-only Identify
> Controller/Namespace probe via `dev.apple_ans.<unit>.probe=1`; no
> automatic RTKit boot/reset at attach, and no interrupt handler, IO queue
> or disk/namespace path) have
> been ported and compile/`kldload` in the
> FreeBSD VM (`make vm-drivers`, QEMU `virt`, no matching FDT nodes present);
> static `make check-ans` audits the M1 DT ANS2/SART/mailbox/PMGR references,
> and `make vm-ans-unit` runs a userland fake-register unit test of the pure
> ANS2 TCB/queue and NVMe admin/identify helpers (`apple_ans_desc.h`),
> including a small fake admin-queue controller model.
> None of these modules have probed or accessed Apple hardware and they are
> not part of `GENERIC`. SMC child cells gpio/reboot/RTC, fan control, atomic
> mode and the consumer notification API are not implemented. No installable
> image exists yet.

---

## Status at a glance

Status vocabulary (one per item, see `docs/HARDWARE_SUPPORT.md` for the full
per-hardware matrix):

`Not researched` · `Researching` · `Not implemented` · `In development` ·
`Compiles` · `Tested in VM` · `Tested on physical hardware` ·
`Partially functional` · `Fully functional` · `Blocked`

| Area | Status | Notes |
|---|---|---|
| Research (FreeBSD + Asahi + m1n1 + U-Boot audit) | Researching | `docs/RESEARCH.md`, `docs/DRIVER_AUDIT.md`; OpenBSD audit still open |
| Git repository, docs, branding | Fully functional | This repo; `Branding/icon.png` untouched |
| QEMU/HVF arm64 VM test harness | Tested in VM | `scripts/vm_serial.py`; logs in `tests/logs/` |
| Reproducible FreeBSD 15.2 arm64 build environment | Tested in VM | `scripts/fetch-release.sh`, `scripts/freebsd_vm_build.py` |
| Unmodified FreeBSD 15.2 arm64 kernel build | Tested in VM | `make buildkernel KERNCONF=GENERIC` PASS, 386 s make time; `tests/logs/` |
| Unmodified FreeBSD 15.2 arm64 world build | Tested in VM | clean `make buildworld` PASS, 5527 s; `tests/logs/freebsd-15.2-build-logs-summary.txt` |
| Bootable VM image of locally built kernel/world | Tested in VM | build VM reboot verifies kernel hash; `make clean-image` exports clean sparse qcow2 + raw baselines (`CLEAN_OK`, no `/usr/src`/`/usr/obj`); both snapshot-boot tested (`tests/logs/vm-clean-*`) |
| FreeBSD `loader.efi` → kernel FDT attach path | Tested in VM | `make vm-fdt`: QEMU virt `-dtb` + `acpi=off`; `ofwbus`/`simplebus`/GICv3/PL011/OFW-PCI attach; `tests/logs/vm-fdt-15.2.log` |
| FDT console override for rewritten `stdout-path` | Tested in VM | `make vm-fdt-console`: QEMU virt rewritten DTB + `hw.fdt.console`; `tests/logs/vm-fdt-console-15.2.log`, negative control logged |
| RAM-root bring-up ESP image + static init + rescue shell | Tested in VM | `make native-image` builds `root.img` + ESP; `make vm-bringup` boots under QEMU virt FDT (`acpi=off`): loader → locally built kernel → `/dev/md0` read-only root → `SILICONBSD_BRINGUP_READY` → `/rescue/sh`; `tests/logs/vm-bringup-15.2.log` |
| `vt(4)`/simplefb text console attach (synthetic framebuffer DT) | Tested in VM | `make vm-simplefb`: QEMU virt DTB with synthetic `/chosen/framebuffer@70000000` + reserved-memory `no-map`; `VT(simplefb): resolution 1280x800`, `/dev/ttyv0`, PL011 console, no ACPI; `tests/logs/vm-simplefb-15.2.log`. Synthetic DT only, not an Apple display |
| Apple `j313` ESP variant with `/m1n1/boot.bin` | In development | Host-side artifact only (`build/native-bringup/esp-apple-j313.img`, hash in `tests/logs/native-bringup-manifest.txt`); not booted in a VM or on hardware, not installed |
| Apple boot chain (m1n1 + Asahi U-Boot + `loader.efi`) | In development | m1n1, 51 Apple DTBs and GNU-ld Asahi U-Boot built; `boot.bin` assembled + statically validated (`make check-boot`, m1n1 scanner emulation + ESP/GPT/FAT checks); post-m1n1/U-Boot DT fixups simulated on host (`make simulate-dtb`, synthetic values); QEMU-virt FDT handoff tested; Apple boot chain not booted |
| AIC, UART, watchdog, GPIO (upstream FreeBSD 15.2) | Compiles | In `GENERIC` via `std.apple`; never tested on M1 hardware |
| SART DMA address filter (`apple_sart`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_sart/` (MIT option of Asahi `sart.c`); `make vm-drivers` builds + `kldload`/`kldunload`s in QEMU `virt` (`tests/logs/driver-sart-vm-build-2026-12-31.log`, T19; combined T20/T24 logs; T33 log); no probe/MMIO; attach calls `apple_pmgr_power_on_consumer()` (unexecuted, no power-off on detach); `apple_ans` foundation calls its allow-list API from RTKit shmem callbacks (unexecuted); not hardware-tested |
| ASC/M3 mailbox (`apple_mailbox`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_mailbox/` (MIT option of Asahi `mailbox.c`); attach calls `apple_pmgr_power_on_consumer()` (unexecuted, no power-off on detach); `make vm-drivers` builds + `kldload`/`kldunload`s in QEMU `virt` (`tests/logs/drivers-vm-build-2026-12-31.log` T20; reworked log `drivers-vm-build-rtkit-2026-12-31.log` T22; wiring log `drivers-vm-build-pmgr-wiring-2026-12-31.log` T24; T33 log); no probe/MMIO/IRQ/FIFO, no runtime PM, not hardware-tested |
| RTKit IPC core (`apple_rtkit`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_rtkit/` (MIT option of Asahi `rtkit.c`, `rtkit-crashlog.c`); protocol v11-v12, endpoints, power states, syslog/OSLOG/crashlog, taskqueue RX, cv completions; builds + `kldload`/`kldunload`s after mailbox in QEMU `virt` (`tests/logs/drivers-vm-build-rtkit-2026-12-31.log`, T22; combined T23/T24; T33 log); no protocol/shmem/crash test, no own PMGR handling (consumer must power domains), `rtkit-helper` not ported, ANS2 provides ops/shmem callbacks and creates an RTKit instance only after an explicit opt-in `dev.apple_ans.<unit>.boot=1` write (unexecuted), DCP/ACIO consumers missing, not hardware-tested |
| PMGR power states / reset (`apple_pmgr`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_pmgr/` (MIT option of Asahi `pmgr-pwrstate.c`); pwrstate on/off/status, auto-PM, min-state, force-disable/reset, always-on, externally-clocked, multi-parent recursion, `hwreset` OFW provider, phandle/consumer helpers; builds + `kldload`/`kldunload`s in QEMU `virt` (`tests/logs/drivers-vm-build-pmgr-2026-12-31.log`, T23; T33 log); no PMGR node in VM so probe/register/power/reset unexecuted, `apple_sart`/`apple_mailbox`/`apple_ans` attach call the power helper (unexecuted; no power-off on detach), `apple-pmgr-misc.c` not applicable/not ported, not hardware-tested |
| DART IOMMU (`apple_dart`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_dart/` independent BSD-2-Clause reimplementation (register reference: GPL-2.0-only Asahi `apple-dart.c`, no code copied); bypass/disable foundation only (no page tables/busdma), PARAMS/lock detection, unlocked reset, shared fault IRQ, exported bypass API and sysctls; builds + `kldload`/`kldunload`s in QEMU `virt` (`tests/logs/drivers-vm-build-dart-2026-12-31.log`, T25); static `make check-dart` audit of `t8103-j313.dtb` (`tests/logs/dart-dtb-audit-2026-12-31.log`, T26) finds 22 DART nodes (16 enabled; 14 under `/soc` simple-bus, 2 nested under ACIO `cio@...` not reached by simplebus); loading on live hardware would reset unlocked DARTs and block their DMA until bypass/translation; no DART/PMGR node in VM so probe/MMIO/reset/IRQ/bypass unexecuted, not hardware-tested |
| SMC core (`apple_smc`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_smc/` (MIT option of Asahi `macsmc.c`/`macsmc.h`) and first RTKit consumer: RTKit endpoint `0x20` init over mailbox, `sram` shared-memory mapping, key read/write/RW/enumeration/info, notifications logging, sequence-id reply correlation, sysctls, and `ofw_bus` child-device framework (`apple_smc_get_handle`); builds + `kldload`/`kldunload`s after `apple_mailbox` in QEMU `virt` (`tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`, T31; earlier T28 log `drivers-vm-build-smc-2026-12-31.log`); static `make check-smc` audit of `t8103-j313.dtb` (`tests/logs/smc-dtb-audit-2026-12-31.log`, T27; updated T29 hwmon audit `smc-hwmon-dtb-audit-2026-12-31.log`) finds `/soc/smc@23e400000` (`smc`/`sram` windows, mailbox phandle 0x89) and warns SMC precedes mailbox in DT order (no deferred probe; load mailbox first); hwmon child cell exists, but cells gpio/reboot/rtc, atomic mode and consumer notification API are not implemented; no SMC/RTKit/mailbox node in VM so probe/MMIO/RTKit/SRAM/protocol/sysctls/child attach unexecuted; not hardware-tested |
| SMC hwmon sensors (`apple_smc_hwmon`) | Compiles; Tested in VM (module load only) | `drivers/soc/apple_smc_hwmon/` (MIT option of Asahi `macsmc-hwmon.c`); child cell of `apple_smc` (`MODULE_DEPEND(apple_smc_hwmon, apple_smc, 1, 1, 1)`); DT sensors become sysctl nodes `dev.apple_smc_hwmon.<unit>.<name>` with optional `label` and read-only `value` (current/power/temperature/voltage; Linux hwmon units) or fan `input`/`minimum`/`maximum`/`target` (RPM), FLT/IOFT conversions, sensors with absent keys skipped; upstream `fan_control` writes intentionally not ported; builds + `kldload`/`kldunload`s after `apple_smc` in QEMU `virt` (`tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`, T31; initial T30 log `drivers-vm-build-smc-hwmon-2026-12-31.log`); static `make check-smc` (T29, `tests/logs/smc-hwmon-dtb-audit-2026-12-31.log`) finds 11 sensors on `t8103-j313` (current=1, power=4, temp=4, voltage=2; no fan nodes); no SMC node in VM so child attach, sensor registration, sysctl reads and conversion paths unexecuted; not hardware-tested |
| Internal storage (Apple ANS2 NVMe, `apple_ans`) | Compiles; Tested in VM (module load only) | `drivers/storage/apple_ans/` independent BSD-2-Clause foundation (Asahi/U-Boot GPL sources used only as register/protocol facts, no code copied): conservative attach (PMGR power-on, `nvme`/`ans` windows, IRQ resource without handler, SART/mailbox/PMGR-reset lookup), diagnostic sysctls, RTKit `shmem_setup`/`shmem_destroy` busdma+SART callbacks, an **opt-in** RTKit boot/reset path (`dev.apple_ans.<unit>.boot=1`: lazy `apple_rtkit_init`, clean shutdown before PMGR reset assert/reinit/deassert, `RUN`, `apple_rtkit_boot`, 1000 ms boot-status poll, or wake without reset if CPU already running; detach cleans up), and an **opt-in** admin queue/controller init + read-only identify probe (`dev.apple_ans.<unit>.probe=1` after boot: requires running non-crashed RTKit/boot status OK, refuses enabled controller, checks CAP; allocates coherent page-aligned busdma admin SQ/CQ depth 2, `0x2000` TCB array and 4096-byte identify buffers registered in SART; programs `UNKNOWN_CTRL`/`MODESEL`/`LINEAR_SQ_CTRL`/`MAX_PEND_CMDS`/`NVMMU_NUM_TCBS`/`AQA`/ASQ/ACQ/NVMMU ASQ TCB base/`CC`, waits `CSTS.RDY` with fatal check, submits read-only Identify Controller/Active Namespace List/Identify Namespace via the pure helpers with SQ doorbell, polled CQ, `NVMMU_TCB_INVAL`/`TCB_STAT` and `ACQ_DB`, parses VID/SSVID/NN/SQES/CQES/strings and NSID/NSZE/LBA/capacity into read-only sysctls; failure/detach/boot disable controller and free SART/DMA buffers). **Attach never triggers either opt-in path; both are unexecuted in VM/hardware. No interrupt handler, IO queue, read/write disk command, disk/namespace attachment, shutdown handler or automatic boot**; builds + `kldload`/`kldunload`s as id=6 in QEMU `virt` (`tests/logs/drivers-vm-build-ans-2027-01-01.log`, T33); static `make check-ans` audit (T32, `tests/logs/ans-dtb-audit-2027-01-01.log`) validates `/soc/nvme@27bcc0000`, SART phandle `0xa4` (not DART), mailbox `0xa3`, PMGR `ans2`/`apcie_st`, reset `0x79` and DT/load order; pure helpers (`apple_ans_desc.h`: boot status/action decisions, TCB/queue, NVMe CC/CAP/CSTS, SQE/CQE builders, PRP pair, identify string/namespace parsing and active namespace selection) unit-tested with fake registers and a fake admin-queue controller model in VM (`make vm-ans-unit`, T34, `tests/logs/ans-desc-unit-2027-01-01.log`, 1328 checks; helpers drive opt-in paths, not attach); no ANS2 node in VM so probe/attach/MMIO/IRQ/SART/mailbox/DMA/RTKit/reset/probe paths unexecuted, not hardware-tested |
| DART page tables / `rtkit-helper` / remaining PMGR consumers | Not implemented | Foundational SiliconBSD drivers and integration (DART bypass-only module exists, T25/T26; SMC core is first RTKit consumer with hwmon child cell, T27–T31; ANS2 foundation provides PMGR/SART/mailbox/RTKit plumbing with opt-in RTKit boot/reset and admin/identify probe paths unexecuted, T32–T34; ANS2 uses SART, not DART; DCP/ACIO consumers missing) |
| PCIe host bridge | Not implemented | Native driver required |
| USB3 (DWC3 + ATC PHY) | Not implemented | Native glue + PHY driver required |
| Thunderbolt / USB4 | Blocked | No FreeBSD USB4 subsystem exists |
| Internal display TTY (M1 DCP/framebuffer handoff) | Not implemented | Upstream `vt_simplefb` attaches in VM with a synthetic DT (T16); Apple display handoff not validated |
| Internal keyboard / trackpad (SPI-HID) | Not implemented | Native SPI + SPI-HID transport |
| SMC cells (GPIO, poweroff/reboot, RTC) / SPMI / power management | Not implemented | SMC core + read-only hwmon sensor cell exist (`apple_smc`, `apple_smc_hwmon`, T27–T31, compile/load only); GPIO/reboot/RTC, fan control, atomic mode and notification consumer API not implemented |
| GPU (AGX) | Not implemented | Future; see `docs/GPU_ROADMAP.md` |
| Physical hardware boot on M1 | Not tested on physical hardware | Requires explicit user approval; not attempted |
| SiliconBSD Base installer / image | Not implemented | Milestone 6 |

Milestone progress: **Milestone 0 (Research)** substantially complete;
**Milestone 1 (Build env & VM baseline)** complete; **Milestone 2 (Apple boot
architecture)** and **Milestone 3 (platform drivers)** in progress;
Milestones 4–6 not started. Details in `docs/ROADMAP.md`.

---

## Repository layout

```
SiliconBSD/
├── README.md              this file
├── Makefile               host-side orchestration
├── docs/                  research, audit, architecture, roadmap, build/test/install docs
├── platform/              SoC/board definitions, device-tree, firmware manifests
├── boot/                  m1n1 / U-Boot / FreeBSD loader glue (Milestone 2)
├── kernel/                SiliconBSD kernel configs + compatibility glue
├── drivers/               native out-of-tree drivers: soc/, storage/ (planned: power, usb, thunderbolt, display, input, gpu)
├── freebsd/               patches + version-specific adapters
├── installer/             install profiles (Milestone 6)
├── scripts/               host automation (VM serial driver, build orchestrator, fetch scripts)
├── tests/                 logs/ (tracked, small text) and results/
├── build/                 git-ignored build inputs/outputs (VM disks, source, obj)
└── third_party/           git-ignored upstream research checkouts
```

## Quick start (Milestone 1 baseline)

Requirements: Apple Silicon Mac with macOS, Homebrew QEMU, Python 3, `curl`,
`xz`, `git`, ~25 GB free disk. See `docs/BUILDING.md` for details.

```sh
cd Project
make deps        # check host prerequisites
make fetch       # download + verify FreeBSD 15.2-RELEASE src.txz and arm64 VM image
make build       # in VM: extract source, buildkernel, buildworld, export logs
make install     # in VM: installworld + installkernel, reboot into locally built kernel
make vm-test     # boot build disk read-only and print uname/facts

# Milestone 2 bring-up prototype (QEMU virt only; not installed on a Mac):
make native-image  # build RAM-root + QEMU/Apple ESP images host-side
make vm-bringup    # boot QEMU ESP with FDT only; verify md root + rescue shell
```

Then read `docs/BUILDING.md`, `docs/TESTING.md`, and the captured evidence
in `tests/logs/`.

## Documentation

| Document | Contents |
|---|---|
| [`docs/RESEARCH.md`](docs/RESEARCH.md) | Research findings: sources, host, FreeBSD arm64 state, Asahi/m1n1/U-Boot, boot architecture, open questions |
| [`docs/DRIVER_AUDIT.md`](docs/DRIVER_AUDIT.md) | Per-hardware-block audit: Asahi reference, FreeBSD 15.2 baseline, LinuxKPI feasibility, approach, license, status |
| [`docs/ARCHITECTURE.md`](docs/ARCHITECTURE.md) | System architecture, boot flow, driver model, LinuxKPI policy, licensing, editions, design decisions |
| [`docs/ROADMAP.md`](docs/ROADMAP.md) | Milestones 0–6 and future Desktop, with checkboxes |
| [`docs/GPU_ROADMAP.md`](docs/GPU_ROADMAP.md) | AGX GPU: what exists, requirements, strategies, recommendation |
| [`docs/BUILDING.md`](docs/BUILDING.md) | Reproducible build environment and in-VM FreeBSD build |
| [`docs/TESTING.md`](docs/TESTING.md) | Test strategy, VM tests, logs, physical hardware policy |
| [`docs/HARDWARE_SUPPORT.md`](docs/HARDWARE_SUPPORT.md) | Hardware support matrix with the project status vocabulary |
| [`docs/INSTALLATION.md`](docs/INSTALLATION.md) | Current VM usage and future MacBook Air M1 installation design |
| [`docs/RECOVERY.md`](docs/RECOVERY.md) | Approval-gated recovery plan: protected partitions, macOS/recoveryOS/1TR/DFU paths, failure decision tree (draft, not executed) |
| [`docs/SERIAL_CAPTURE.md`](docs/SERIAL_CAPTURE.md) | Serial capture plan: m1n1 proxy virtual UART, physical Apple debug UART, QEMU PL011 baseline, approved-test procedure |
| [`docs/UPSTREAM.md`](docs/UPSTREAM.md) | Pinned upstream revisions, licenses, host tooling |
| [`docs/CHANGELOG.md`](docs/CHANGELOG.md) | Change history |

## Principles

1. **Native FreeBSD only.** FreeBSD arm64 kernel and userland; no Linux
   kernel, no Linux userland, no custom init. LinuxKPI only where practical
   and useful (possibly Wi-Fi/GPU later), never for core platform drivers.
2. **Research first, reuse before rewriting.** Every driver decision starts
   from audit of FreeBSD upstream, Asahi Linux, OpenBSD and existing projects.
3. **Evidence over claims.** A component is only "Compiles", "Tested in VM"
   or "Tested on physical hardware" when a log in `tests/logs/` shows it.
   VM results never imply hardware results.
4. **Upstream first.** SiliconBSD changes are small patches against FreeBSD
   branches (`freebsd/patches/<branch>/`), designed to be upstreamable.
5. **No unapproved boot/disk changes.** Nothing in this repository modifies
   the Mac's boot configuration, partitions, or macOS installation. Physical
   boot testing requires explicit user approval and a recovery plan.
6. **License hygiene.** Original code BSD-2-Clause. Imported code keeps its
   license; dual-licensed MIT/GPL code may be reused under MIT with
   attribution; GPL-only code is not silently relicensed. See
   `docs/UPSTREAM.md`.
7. **Clean repository.** Build artifacts, VM images, toolchains, firmware
   blobs, credentials and third-party checkouts are git-ignored.

## Editions

* **SiliconBSD Base** (current scope): minimal, TTY-only FreeBSD system with
  text installer, SSH, standard tools, no X11/Wayland/desktop.
* **SiliconBSD Desktop** (future): same kernel, drivers, boot chain and
  update mechanism, plus a desktop package profile (KDE Plasma, Wayland,
  Mesa/AGX). No desktop work is planned before Base is usable.

See `docs/ARCHITECTURE.md` §6.

## License

New SiliconBSD code is BSD-2-Clause. Upstream components (FreeBSD, Asahi
Linux, m1n1, U-Boot) retain their own licenses; see `docs/UPSTREAM.md`.
