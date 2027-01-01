# SiliconBSD — Upstream Revisions and Licensing

Last reviewed: 2027-01-01. All revisions below were fetched and inspected
directly (git checkouts in `Project/third_party/` are git-ignored;
`scripts/fetch-upstream.sh` re-creates them at the same commits).

## 1. Pinned revisions

| Component | Repository | Branch / ref | Commit / version | Date | Fetch script |
|---|---|---|---|---|---|
| FreeBSD source (build input) | `download.freebsd.org/releases/arm64/15.2-RELEASE/src.txz` | `releng/15.2` (revision `188a89823921`, build `20261211`) | `src.txz` SHA-256 `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d` | 2026-12-11 | `scripts/fetch-release.sh` |
| FreeBSD source (GitHub tag) | https://github.com/freebsd/freebsd-src | tag `release/15.2.0` | `24b945f579714d73bae1d2438323e1f003797074` | 2026-12 | — |
| FreeBSD VM image | `download.freebsd.org/releases/VM-IMAGES/15.2-RELEASE/aarch64/Latest/` | `FreeBSD-15.2-RELEASE-arm64-aarch64-ufs.qcow2.xz` | SHA-256 `e38995873c7f21aa89e1fcb92efba569ea9160baafa5d1a5ca55fa961ea14cba` | 2026-12 | `scripts/fetch-release.sh` |
| m1n1 | https://github.com/AsahiLinux/m1n1 | `main` | `90426ccbd32c8b1b734a3f51fb1acb5187c971f1` | 2026-12-28 | `scripts/fetch-upstream.sh` |
| Asahi U-Boot | https://github.com/AsahiLinux/u-boot | `asahi` | `b33034a515a068381c4aa28831fb709e91300cd1` | 2024-04-07 | `scripts/fetch-upstream.sh` |
| Asahi Linux kernel | https://github.com/AsahiLinux/linux | `asahi` | `8488d50bbc52ada419f972adb8625a20d0d096a5` | 2026-12-05 | `scripts/fetch-upstream.sh` |
| Asahi documentation | https://github.com/AsahiLinux/docs | `main` | `91f1406b16b0cd0d2ff9c08d9f3cabc041b33e47` | 2026-12 | `scripts/fetch-upstream.sh` |

Branch heads observed on GitHub on 2026-12-28 (not pinned; for status only):
`freebsd/freebsd-src` `main` `019bdd6673b6`, `stable/15` `ba5fc8496504`,
`stable/14` `f7a0717dd4d0`.

## 2. License summary

| Component | License | Notes |
|---|---|---|
| FreeBSD base system | BSD-2-Clause / BSD-3-Clause / BSD-4-Clause / MIT /ISC / others (per file) | New SiliconBSD code: BSD-2-Clause. |
| Imported Apple device trees (in FreeBSD `sys/contrib/device-tree`, source: Linux `arch/arm64/boot/dts/apple`) | BSD-2-Clause OR GPL-2.0 (dual) | Can be used under BSD-2-Clause with copyright notices retained. |
| m1n1 | **GPL-2.0-or-later** from v2.0.0 (releases up to v1.9.x were MIT) | Current `main` is GPL-2.0-or-later; used as a separate boot-stage program, not linked into FreeBSD. |
| Asahi U-Boot | GPL-2.0-or-later | Separate boot-stage program (UEFI firmware), not linked into FreeBSD. |
| Asahi Linux kernel | GPL-2.0 (with per-file SPDX exceptions) | Kernel module/derived-work obligations apply to any direct port. |
| Asahi docs | CC-BY-SA-4.0 / MIT as per repo | Reference only. |
| Mesa Asahi UAPI `include/uapi/drm/asahi_drm.h` | MIT | Could be used for a future FreeBSD port of Mesa's Asahi driver / UAPI. |
| Apple firmware blobs (DCP, ANS, ACIO, Wi-Fi, etc.) | Not redistributable | Not shipped by SiliconBSD; loaded/initialised the same way Asahi does, from the machine's own firmware where applicable. |

### 2.1 Asahi kernel files audited — SPDX identifiers

| File | SPDX |
|---|---|
| `drivers/nvme/host/apple.c` | `GPL-2.0` |
| `drivers/pci/controller/pcie-apple.c` | `GPL-2.0` |
| `drivers/thunderbolt/apple.c` | `GPL-2.0` |
| `drivers/usb/dwc3/dwc3-apple.c` | `GPL-2.0` |
| `drivers/phy/apple/atc.c` | `GPL-2.0 OR BSD-2-Clause` |
| `drivers/phy/apple/dptx.c` | (see file; no SPDX match on line 1-3) |
| `drivers/iommu/apple-dart.c` | `GPL-2.0-only` |
| `drivers/irqchip/irq-apple-aic.c` | `GPL-2.0-or-later` |
| `drivers/mfd/macsmc.c` | `GPL-2.0-only OR MIT` |
| `drivers/hwmon/macsmc-hwmon.c` | `GPL-2.0-only OR MIT` |
| `drivers/spmi/spmi-apple-controller.c` | `GPL-2.0` |
| `drivers/pinctrl/pinctrl-apple-gpio.c` | `GPL-2.0-only` |
| `drivers/watchdog/apple_wdt.c` | `GPL-2.0-only OR MIT` |
| `drivers/gpu/drm/apple/*` (dcp, iomfb, ...) | `GPL-2.0-only OR MIT` (per file) |
| `drivers/gpu/drm/asahi/` (Rust) | `GPL-2.0-only OR MIT` |
| `drivers/hid/spi-hid/spi-hid-apple-core.c`, `spi-hid-apple-of.c` | `GPL-2.0` |
| `drivers/spi/spi-apple.c` | `GPL-2.0` |
| `drivers/soc/apple/rtkit.c`, `rtkit-helper.c`, `sart.c`, `mailbox.c` | `GPL-2.0-only OR MIT` |
| `drivers/clk/clk-apple-nco.c`, `drivers/reset/reset-apple-cio.c`, `drivers/pmdomain/apple/pmgr-pwrstate.c`, `drivers/soc/apple/apple-pmgr-misc.c` | dual MIT/GPL (GPL-2.0-only OR MIT) |

Rule: only files explicitly dual-licensed `GPL-2.0-only OR MIT` may be
reused under MIT terms (keep the original copyright/attribution). Files that
are GPL-2.0-only are either ported as a clearly separated GPL-2.0 kernel
module (source published) or reimplemented natively from documented hardware
behaviour. Final decision per driver is recorded in `docs/DRIVER_AUDIT.md`.
Note: `apple-pmgr-misc.c` is dual-licensed in its SPDX header but declares
`MODULE_LICENSE("GPL")` and only matches `apple,t6000-pmgr-misc` /
`apple,t6020-pmgr-misc`; it is not applicable to the T8103 target and was not
ported. `drivers/iommu/apple-dart.c` is `GPL-2.0-only`; SiliconBSD's
`drivers/soc/apple_dart/` is an independent BSD-2-Clause reimplementation
written from the register interface (no code copied; the Asahi file is only
a hardware/behaviour reference), and is currently bypass/disable-only.
`drivers/nvme/host/apple.c` is `GPL-2.0` and U-Boot
`drivers/nvme/nvme_apple.c` is `GPL-2.0-or-later`; SiliconBSD's
`drivers/storage/apple_ans/` (including `apple_ans_desc.h` and the userland
fake-register descriptor unit test `tests/unit/ans_desc_test.c`) is an
independent BSD-2-Clause implementation written from documented
register/protocol facts and the NVMe specification (no code copied; the GPL
and m1n1 sources were only factual references for offsets, bits,
boot-status values, TCB layout, descriptor/ring rules, NVMe admin/identify
command encodings, RTKit boot/reset sequencing and admin queue/identify
controller probe sequencing).
`drivers/mfd/macsmc.c`, `include/linux/mfd/macsmc.h` and
`drivers/hwmon/macsmc-hwmon.c` are dual `GPL-2.0-only OR MIT`; SiliconBSD
reuses them under MIT with the upstream notices retained in
`drivers/soc/apple_smc/apple_smc.c` and
`drivers/soc/apple_smc_hwmon/apple_smc_hwmon.c`.

## 3. Host tooling versions (measured 2026-12-28, boot-asset tools added 2026-12-30)

| Tool | Version |
|---|---|
| macOS / Darwin | 27.2.1 / Darwin 27.2.0 (XNU `xnu-13432.41.4~25/RELEASE_ARM64_T8103`) |
| QEMU | 11.1.3 (`qemu-system-aarch64`, HVF + TCG) |
| EDK2 AArch64 firmware | `/opt/homebrew/share/qemu/edk2-aarch64-code.fd` |
| Xcode / Apple clang | 21.0.0 (CLT) |
| Homebrew LLVM | 23.1.6 (`ld.lld`) |
| GNU make | 3.81 |
| cmake / ninja | 4.5.1 / 1.13.2 |
| Python | 3.9.6 |
| mtools | 4.0.50 |
| Git | 2.54.0 (Apple Git-157) |
| xz | 5.8.4 |
| GNU make (Homebrew) | 4.4.1 as `gmake` |
| SWIG | 4.5.1 |
| pkgconf | 3.0.11 |
| Rust (local `build/toolchain/rust`) | rustc/cargo 1.101.0; target `aarch64-unknown-none-softfloat` |
| dtc | Homebrew 1.8.1 (no FP literals) and U-Boot bundled `dtc` 1.7.2-g52f07dcc (accepts Asahi FP literals) |
