# SiliconBSD

**A native FreeBSD-based operating system for Apple Silicon Macs.**

Target hardware for the first port: **MacBook Air (M1, 2020)** — Apple M1
(`T8103`), board `j274`. Official project logo: `../Branding/icon.png`
(not modified).

SiliconBSD is an independent FreeBSD distribution: unmodified upstream
FreeBSD kernel and userland with native Apple Silicon hardware support. It
does **not** use Linux as its kernel or userspace; Asahi Linux and m1n1 are
used as hardware documentation and (for m1n1/U-Boot) as the boot-time
firmware chain.

> **Honest status:** SiliconBSD is at the very beginning. The only thing
> proven in this repository so far is that the pinned, unmodified FreeBSD
> 15.2-RELEASE arm64 kernel and world build reproducibly in a QEMU/HVF VM on
> an Apple Silicon host, and that the resulting kernel boots in that VM
> (virtual hardware only — see `docs/TESTING.md`). **Nothing has been tested
> on physical Apple Silicon hardware.** No Apple-specific driver has been
> written yet; no installable image exists yet.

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
| Unmodified FreeBSD 15.2 arm64 kernel build | Compiles | `make buildkernel KERNCONF=GENERIC` in build VM |
| Unmodified FreeBSD 15.2 arm64 world build | In development | running in build VM (run 1) |
| Bootable VM image of locally built kernel/world | In development | installed into build VM and rebooted; see `docs/BUILDING.md` |
| Apple boot chain (m1n1 + Asahi U-Boot + `loader.efi`) | Researching | Design documented; not built or tested |
| AIC, UART, watchdog, GPIO (upstream FreeBSD 15.2) | Compiles | In `GENERIC` via `std.apple`; never tested on M1 hardware |
| RTKit / SART / PMGR / DART | Not implemented | Foundational SiliconBSD drivers |
| Internal storage (Apple ANS2 NVMe) | Not implemented | Native driver required |
| PCIe host bridge | Not implemented | Native driver required |
| USB3 (DWC3 + ATC PHY) | Not implemented | Native glue + PHY driver required |
| Thunderbolt / USB4 | Blocked | No FreeBSD USB4 subsystem exists |
| Internal display TTY (`simplefb`) | Not implemented | m1n1 framebuffer handoff planned |
| Internal keyboard / trackpad (SPI-HID) | Not implemented | Native SPI + SPI-HID transport |
| SMC / SPMI / power management | Not implemented | Native drivers |
| GPU (AGX) | Not implemented | Future; see `docs/GPU_ROADMAP.md` |
| Physical hardware boot on M1 | Not tested on physical hardware | Requires explicit user approval; not attempted |
| SiliconBSD Base installer / image | Not implemented | Milestone 6 |

Milestone progress: **Milestone 0 (Research)** substantially complete;
**Milestone 1 (Build env & VM baseline)** in progress; Milestones 2–6 not
started. Details in `docs/ROADMAP.md`.

---

## Repository layout

```
SiliconBSD/
├── Branding/icon.png          official logo (untouched)
├── Project/                   all project content
│   ├── README.md              this file
│   ├── Makefile               host-side orchestration
│   ├── docs/                  research, audit, architecture, roadmap, build/test/install docs
│   ├── platform/              SoC/board definitions, device-tree, firmware manifests
│   ├── boot/                  m1n1 / U-Boot / FreeBSD loader glue (Milestone 2)
│   ├── kernel/                SiliconBSD kernel configs + compatibility glue
│   ├── drivers/               native drivers: storage, thunderbolt, usb, display, input, gpu, power
│   ├── freebsd/               patches + version-specific adapters
│   ├── installer/             install profiles (Milestone 6)
│   ├── scripts/               host automation (VM serial driver, build orchestrator, fetch scripts)
│   ├── tests/                 logs/ (tracked, small text) and results/
│   ├── build/                 git-ignored build inputs/outputs (VM disks, source, obj)
│   └── third_party/           git-ignored upstream research checkouts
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
