# SiliconBSD — Architecture

Status: living document, last reviewed 2026-12-28.
This describes the intended architecture and the reasons for the key design
decisions. Only the parts marked **implemented** exist today; everything else
is planned.

---

## 1. What SiliconBSD is

SiliconBSD is an independent FreeBSD-based distribution for Apple Silicon:

* The **unmodified upstream FreeBSD kernel** (arm64) with Apple Silicon
  hardware support integrated (first upstream, then via `freebsd/patches`
  where integration is still in progress).
* The **standard FreeBSD userland** (`freebsd-src` world), `pkg`/`pkgbase`
  package management, `rc.d`, `bsdinstall`, `zfs`, `ssh`, etc.
* **No Linux kernel, no Linux userspace, no custom init system, no macOS
  imitation.** Asahi Linux is used as a *hardware reference and source of
  reusable hardware logic*, not as a runtime dependency.
* Two editions sharing one kernel, one driver set, one boot chain and one
  update mechanism:

  * **SiliconBSD Base** (current scope): minimal, TTY-only, text installer,
    SSH, ZFS where available. No X11/Wayland/desktop packages.
  * **SiliconBSD Desktop** (future): adds KDE Plasma, SDDM, Wayland,
    XWayland, Mesa/AGX. Differs from Base only in its **package manifest and
    installation profile**; no separate kernel or driver tree.

---

## 2. Repository layout

```
Project/
├── README.md                 entry point, current status
├── Makefile                  top-level orchestration (host targets)
├── docs/                     research, audits, build/test/install docs
├── platform/
│   ├── apple-silicon/        SoC-family definitions, hardware notes
│   ├── m1/                   MacBook Air M1 (j274 / T8103) specifics
│   ├── device-tree/          DT fragments/overlays and DT helper scripts
│   └── firmware/             firmware provenance/manifest handling (no blobs)
├── boot/
│   ├── m1n1/                 configs + build glue for m1n1 payload
│   ├── u-boot/               Asahi U-Boot build glue + EFI boot assets
│   └── freebsd/              loader.efi config, loader.conf, boot scripts
├── kernel/
│   ├── common/               shared SiliconBSD kernel sources/headers
│   ├── compatibility/        LinuxKPI / abstraction glue (only what is needed)
│   └── configurations/       SILICONBSD kernel configs (Base, debug, ...)
├── drivers/                  SiliconBSD-native driver sources by class
│   ├── storage/  thunderbolt/  usb/  display/  input/  gpu/  power/
├── freebsd/
│   ├── patches/              per-branch patch queues against freebsd-src
│   └── version-specific/     14.x / 15.x / main adapters
├── build/                    (gitignored) source trees, VM disks, obj, logs
├── installer/                text installer profiles and scripts
├── tests/                    test runner + logs/results
├── scripts/                  build/VM automation (host Python + sh)
├── tools/                    small host utilities
└── third_party/              (gitignored) upstream checkouts; revisions in docs/UPSTREAM.md
```

Rules:

* Hardware-specific logic lives in `drivers/` or `platform/` and must not
  depend on a specific FreeBSD major version. Version-specific glue lives in
  `freebsd/`.
* Nothing under `Project/` may assume the machine is a MacBook Air M1 beyond
  `platform/m1/`; SoC-common code goes to `platform/apple-silicon/`.
* Upstream FreeBSD code is never forked wholesale; changes are carried as
  small, documented patch files in `freebsd/patches/<branch>/` targeting
  upstream first.

---

## 3. Boot architecture

```
 iBoot (Apple, untouched)
   │ loads m1n1 from the OS boot container (same mechanism Asahi uses)
   ▼
 m1n1  (GPL-2.0-or-later)  – hardware init: AIC, SMP spin-table, watchdog off,
   │                          optional DCP/framebuffer, DT construction/patching
   │ payload (concatenated or chainloaded)
   ▼
 U-Boot (AsahiLinux/u-boot, UEFI) – EFI services, ESP access,
   │                                 FDT handoff, BOOTAA64.EFI
   ▼
 FreeBSD loader.efi  (/EFI/BOOT/BOOTAA64.EFI on ESP)
   │ loads kernel + modules from the FreeBSD boot partition; passes MODINFOMD_DTBP
   ▼
 FreeBSD arm64 kernel  (FDT attach, Apple drivers)
   │
   ▼
 /sbin/init  → standard FreeBSD rc.d  → TTY (serial UART and/or simplefb vt)
```

Decisions:

* **D-BOOT-1: m1n1 + Asahi U-Boot, not a custom bootloader.**
  m1n1 is the only mature way to initialise M1 hardware and is what Asahi
  uses; U-Boot supplies UEFI, which `loader.efi` already supports. We do not
  write a new bootloader.
* **D-BOOT-2: no Linux intermediate at runtime.** m1n1 and U-Boot are
  boot-time firmware/bootloader components only; no Linux kernel or Linux
  userland runs.
* **D-BOOT-3: FreeBSD loader.efi is the last stage.** The DTB passed to the
  kernel is the U-Boot/EFI-provided one; `loader.conf` may use the `fdt`
  commands if DT fixups are needed before handoff.
* **D-BOOT-4: boot assets are reproducible.** `scripts/` builds m1n1, U-Boot
  and the DTBs from pinned revisions (see `docs/UPSTREAM.md`), assembles
  `boot.bin` (`m1n1.bin + dtbs + u-boot-nodtb.bin.gz`) and the ESP tree.
  Nothing is installed to the physical Mac's boot container without explicit
  user approval.

Open item: exact DT source for FreeBSD. Asahi's Linux DTBs describe the
hardware; FreeBSD's FDT bus ignores unknown nodes. Where U-Boot hands over its
own DT (with EFI/chosen fixups), verify `cpu-release-addr`, `/chosen/stdout-path`,
`/chosen/simple-framebuffer` and reserved-memory entries.

---

## 4. Kernel and driver architecture

### 4.1 Upstream first

FreeBSD 15.2 already has native Apple support for AIC v1, UART, watchdog,
GPIO and the arm64 infrastructure (FIQs, spin-table, nonposted MMIO, CPU IDs).
These are used as-is. New work is developed as small, reviewable patches
against `freebsd-src` branches and carried in `freebsd/patches/<branch>/`
until upstreamed.

### 4.2 Driver modules (native unless noted)

| Module | Type | Depends on | Notes |
|---|---|---|---|
| `apple_aic` | in 15.2 upstream | — | AIC v1 IRQs/IPIs/FIQ timers |
| `apple_uart` (`exynos_uart`) | in 15.2 upstream | — | `apple,s5l-uart` |
| `apple_wdog` | in 15.2 upstream | — | watchdog + reset |
| `apple_pinctrl` | in 15.2 upstream | — | GPIO (IRQ support to add) |
| `apple_pmgr` (power domains) | planned native | pinctrl | Required to power up PCIe/USB/DCP/ANS blocks; FDT `power-domains` |
| `apple_rtkit` + `apple_sart` | planned native (can reuse dual-licensed MIT logic with attribution) | mailbox/ASC, DART | Coprocessor firmware protocol + shared memory; used by ANS, DCP, ACIO |
| `apple_dart` | planned native | iommu/busdma | DMA remapping + bypass for DARTs that allow it |
| `apple_ans` (storage) | planned native | rtkit, sart, dart, pmgr, NVMe core | ANS2 platform controller; NVMe admin/IO queues, NVMMU/TCB |
| `apple_pcie` | planned native | pmgr, pinctrl, phy, AIC, MSI | ECAM-compatible host bridge after init; creates PCI domain |
| `apple_dwc3` + `apple_atcphy` | planned native | dwc3, pmgr, pinctrl, AIC | USB3 on Type-C ports; ATC combo PHY |
| `apple_spi` + `spi_hid` | planned native | spibus/hidbus, pmgr | Internal keyboard & trackpad |
| `apple_smc` | planned native | RTKit/ASC? (own mailbox) | RTC, poweroff/reboot, sensors; SMC cells |
| `apple_spmi` | planned native | — | PMIC access |
| `apple_dcp` (phase 2) | planned native | rtkit, iomfb endpoint protocol | Display; phase 1 uses `simple-framebuffer` from m1n1 |
| `xhci`/`generic_xhci` | in 15.2 upstream | — | External USB via PCIe/USB controllers |
| `nvme` | in 15.2 upstream | apple_pcie | External NVMe over Thunderbolt/USB4 (future) |
| Wi-Fi (brcmfmac) | future via LinuxKPI | apple_pcie, firmware | Not Base-critical |
| AGX GPU | future (see GPU_ROADMAP) | DRM / kernel Rust problem | Not Base scope |

### 4.3 LinuxKPI policy

* LinuxKPI is used only where a concrete driver needs it and the
  native-FreeBSD alternative is worse (primarily Wi-Fi and, later, GPU).
* LinuxKPI code is compiled as loadable kernel modules (`linuxkpi`,
  `linuxkpi_wlan`, ...), never as core kernel dependencies for Base boot.
* Platform drivers (AIC, PCIe, ANS, DWC3 glue, SMC, etc.) are native
  FreeBSD/newbus drivers; LinuxKPI cannot model Apple's platform devices well.

### 4.4 Licensing and provenance

* New SiliconBSD code: BSD-2-Clause.
* Imported code keeps its original license and notices; each file records
  upstream repository, commit and original license in `docs/UPSTREAM.md`.
* Files dual-licensed `GPL-2.0-only OR MIT` (e.g. `macsmc`, `apple_wdt`,
  `rtkit`, `sart`, DCP/IOMFB, AGX) may be reused under MIT with attribution.
* Files licensed `GPL-2.0` only are either ported as clearly separated
  GPL-2.0 kernel modules with full source + attribution, or reimplemented
  natively from documented hardware behaviour. No license text is changed.

---

## 5. FreeBSD version compatibility

* Primary build target: **15.2-RELEASE** (validated in this repository).
* Secondary: **stable/15** (tracks 15.x fixes) and **14.5-RELEASE**.
* Future: `main` once it stabilizes.
* Strategy:
  1. Hardware code in `drivers/`/`platform/` uses only stable kernel
     interfaces (newbus, OFW, busdma, bus_space, intr, kobj, sysctl).
  2. Any API drift is isolated in `freebsd/version-specific/<major>/`.
  3. `freebsd/patches/<branch>/` holds patches generated from the same source
     files (quilt-style queue) so a single codebase builds on 14.x and 15.x.
  4. CI-style script `scripts/build-all-branches.sh` (planned) builds every
     supported branch in the VM; success is recorded per branch. Unbuilt
     branches are never claimed as supported.
* FreeBSD release source is pinned by release tag + `src.txz` SHA-256;
  the build VM records `uname -v` of built artifacts.

---

## 6. Editions and package profiles

| Profile | Manifests | Contents |
|---|---|---|
| Base | `installer/profiles/base.pkglist` | FreeBSD base system, `pkg`, `ca_root_nss`, `sudo`? (no; use `doas`/`su`), SSH enabled, standard tools, no X11/Wayland, no desktop |
| Desktop (future) | `installer/profiles/desktop.pkglist` | Base + KDE Plasma, SDDM, Wayland, XWayland, Mesa/AGX userspace, KDE apps |

Both profiles install the same kernel, drivers, boot chain and update
infrastructure. Hardware support is never gated on the edition.

---

## 7. Installation and disk layout (target for Milestone 6)

Text installer (TTY), built on FreeBSD's `bsdinstall` framework with a
SiliconBSD profile (not a graphical installer for Base):

* Target: an APFS-free GPT slice in free space (created by the user from
  macOS, never automatically), or an external USB/Thunderbolt disk.
* Proposed layout: small FAT32 ESP (FreeBSD `loader.efi`, m1n1/U-Boot
  `boot.bin` for native boot, DTBs), optional swap partition, ZFS root pool
  (mirrored or single-disk) with `zroot/ROOT/default`, or UFS for small media.
* No partition is resized, erased or repartitioned automatically. Existing
  partitions are preserved.
* `macOS` stays untouched on its own container; the installer only writes to
  the partition explicitly selected by the user.
* Native boot setup (installing `boot.bin` through m1n1's OS-container
  mechanism) is a separate, explicitly confirmed step (Milestone 6+), after
  recovery procedures exist.

---

## 8. Build and test architecture

* **Build host**: FreeBSD arm64 VM in QEMU/HVF (see `docs/BUILDING.md`).
  Reproducible from a pinned release image, with `src.txz` served from the
  host and verified.
* **Artifacts** (gitignored): VM disks, build logs in `tests/logs/`,
  provenance in `docs/UPSTREAM.md`.
* **Testing**: `scripts/vm-test.sh` boots images, captures serial output,
  checks `uname`, kernel config (`kern.conftxt`? `sysctl -n kern.version`,
  `kldstat`), services, and runs regression commands. Physical-hardware
  results are recorded separately and only with user approval.
* **What VMs prove**: kernel/world compilation, arm64 boot, userland, TTY
  serial, installer logic, package management, FDT plumbing (virtual DT),
  `simplefb` with synthetic DT nodes. **Not** proven: any physical M1 hardware
  (ANS, AIC, DCP, keyboard, USB4, SMC, power).

---

## 9. Key decisions and trade-offs

| ID | Decision | Alternatives | Why |
|---|---|---|---|
| D1 | Build world/kernel inside a FreeBSD arm64 VM on QEMU/HVF | Cross-build on macOS with bmake (unsupported); TCG-only VM (slow); FreeBSD on Apple Virtualization.framework (`vz`) | First-party toolchain, no host hacks, near-native speed, already validated. Virtualization.framework might work too (Darwin has `Virtualization.framework`; FreeBSD 15 supports it? untested) and can be evaluated later for faster/cleaner VM lifecycle |
| D2 | m1n1 + Asahi U-Boot → `loader.efi` | custom loader; direct Linux-style kernel boot; kexec from Linux | Reuses the only working M1 bring-up stack and FreeBSD's existing EFI+FDT path; no Linux at runtime |
| D3 | Native FreeBSD drivers for platform blocks | LinuxKPI ports of Linux platform drivers | LinuxKPI cannot model Apple platform/OF/power-domain/RTKit stack; native drivers fit newbus and avoid a large compatibility layer |
| D4 | `simplefb` TTY before any DCP driver | DCP DRM-style driver first; AGX | Fastest path to TTY; m1n1/U-Boot can hand over a framebuffer; no GPU dependency |
| D5 | Upstream-first patch queues per FreeBSD branch | Forking `freebsd-src` | Keeps SiliconBSD maintainable across releases and makes hardware support reusable |
| D6 | Release tarball source pinned by SHA + upstream repos by commit | floating branches | Reproducibility and provenance |
| D7 | UFS VM root for build VM; ZFS for installed system (where supported) | ZFS for build VM | Official VM image uses UFS and is simplest; ZFS validation is a separate test item |
| D8 | Python host automation over the serial console | SSH/password tooling, expect | No extra host packages needed; serial log is the canonical evidence; SSH can be added later via keys |

---

## 10. Known architectural risks

* FreeBSD's Apple platform support upstream is partial; some pieces (DART,
  PCIe, ANS, PMGR) may be large enough that upstreaming lags and SiliconBSD
  must carry them in `freebsd/patches/` for a long time.
* Thunderbolt/USB4 has no FreeBSD subsystem at all.
* The DCP/AGX display path is complex; TTY support depends on m1n1's
  framebuffer handoff working with FreeBSD's `simplefb`.
* Hardware testing requires changing the Mac's boot configuration, which is
  explicitly gated on user approval and recovery planning.
* Rust-in-kernel (AGX) has no FreeBSD equivalent; the GPU path may need years
  or a different approach (userspace command submission over a thin kernel
  driver).
