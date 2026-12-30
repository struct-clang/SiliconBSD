# SiliconBSD — Changelog

All notable changes to SiliconBSD are documented here.
Format: Keep a Changelog style, newest first. Dates are ISO-8601 (local).

## [Unreleased] — 2026-12-28 (Milestone 0–1)

### Added

* Project repository under `Project/` with `.gitignore`, BSD-2-Clause
  `LICENSE`, and untouched official logo `Branding/icon.png`.
* Documentation set:
  * `docs/RESEARCH.md` — primary-source research: host inventory, FreeBSD
    15.2/arm64 state, Asahi kernel/m1n1/U-Boot audit, boot chain, licensing,
    open questions.
  * `docs/DRIVER_AUDIT.md` — 23-row hardware/driver audit with FreeBSD
    baseline, Asahi reference, LinuxKPI feasibility and chosen approach.
  * `docs/ARCHITECTURE.md` — boot/driver/build architecture, editions,
    design decisions, risks.
  * `docs/ROADMAP.md` — Milestones 0–6 + future Desktop with checkboxes.
  * `docs/GPU_ROADMAP.md` — AGX GPU findings (Rust driver, ~20.5k lines),
    prerequisites, strategies and recommendation.
  * `docs/BUILDING.md` — reproducible build environment, checksums, QEMU
    command line, phase details, manual reproduction, troubleshooting.
  * `docs/TESTING.md` — test levels, Milestone 1 test matrix, log inventory,
    physical-hardware testing policy.
  * `docs/HARDWARE_SUPPORT.md` — per-hardware support matrix using the
    project status vocabulary.
  * `docs/INSTALLATION.md` — current VM usage and future MacBook Air M1
    installation design (not yet available).
  * `docs/UPSTREAM.md` — pinned upstream revisions, commits and licenses.
  * `docs/CHANGELOG.md` — this file.
* Host automation (macOS + QEMU/HVF, Python 3 stdlib only):
  * `scripts/vm_serial.py` — QEMU `virt`/EDK2/HVF serial console driver
    library + CLI (`--cmd`, snapshot mode, log capture).
  * `scripts/freebsd_vm_build.py` — resumable in-VM FreeBSD 15.2 build
    orchestrator with phases `source`, `kernel`, `world`, `install`,
    `export`; host HTTP server (127.0.0.1:8099) for `src.txz`, guest→host
    upload sink (10.0.2.2:8097) for logs/facts, SHA-256 verification.
  * `scripts/bootstrap.sh` — host prerequisite check and build layout.
  * `scripts/fetch-release.sh` — verified download of FreeBSD 15.2-RELEASE
    arm64 VM image and `src.txz`, base image decompression, 40 GiB build
    disk creation.
  * `scripts/fetch-upstream.sh` — pinned checkouts of m1n1, Asahi U-Boot,
    Asahi Linux (sparse), Asahi docs.
  * `Makefile` — `deps`, `fetch`, `upstream`, `build`, `install`, `export`,
    `vm-smoke`, `vm-test`, `status`, `clean-vm`, `clean`.
* Directory skeleton with README placeholders under `platform/`, `boot/`,
  `kernel/`, `drivers/`, `freebsd/`, `installer/`, `tests/`, `tools/`.

### Verified (VM only — no physical hardware testing)

* Official FreeBSD 15.2-RELEASE arm64 UFS VM image boots under QEMU 11.1.3
  `virt` + HVF + EDK2 to a login prompt; serial console captured
  (`tests/logs/vm-boot-15.2-smoke.log`, `vm-inspect-15.2.log`).
* First boot of the 40 GiB build disk grows the UFS root to 38 GiB; guest
  reaches host HTTP server and the internet (`vm-build-resize-check.log`).
* Guest fetches official `src.txz`, verifies SHA-256
  `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d`,
  extracts 120,808 entries (`vm-build-session.log`).
* Unmodified FreeBSD 15.2-RELEASE arm64 `GENERIC` kernel builds in the VM
  (`make -j4 buildkernel`, rc=0, ~432 s).
* Remaining world build / install / reboot verification results are recorded
  in `tests/logs/` and summarized in `docs/TESTING.md` §3.

### Fixed

* Background-job quoting bug in `scripts/freebsd_vm_build.py` that left the
  first source extraction waiting on stdin (evidence in
  `tests/logs/vm-debug-src.log`); now uses strict POSIX single-quoting,
  separate fetch/verify/extract steps, and `< /dev/null` redirection.
* `scripts/fetch-release.sh` verifies only the VM image variant actually
  downloaded, not every entry in the official `CHECKSUM.SHA256`.

### Notes

* The FreeBSD VM is a generic QEMU `virt` machine. `hw.model` inside the VM
  reflects QEMU's virtual CPU MIDR, not Apple hardware. None of the
  Apple-specific FreeBSD drivers have been exercised on a Mac.
* `src.txz` is verified against the release `MANIFEST` because
  `CHECKSUM.SHA256` for 15.2-RELEASE does not list it.
* `simplefb`/`vt_simplefb` is not in arm64 `GENERIC` (needs
  `options vt_simplefb`); FreeBSD `loader.efi` obtains the DTB from the UEFI
  `FDT_TABLE_GUID` config table. Both verified from source.
