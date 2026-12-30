# SiliconBSD — Testing

Last updated: 2026-12-28.

## 1. Policy: evidence over claims

* Every status in `README.md` / `docs/HARDWARE_SUPPORT.md` must be backed by
  a log, build output or document in this repository.
* **VM results never imply hardware results.** QEMU `virt` is not an Apple
  Silicon machine: it does not have AIC, Apple UART, ANS2, DART, DCP, SMC,
  SPI keyboard/trackpad or AGX. A "Tested in VM" item says nothing about
  those blocks.
* **No physical-hardware testing without explicit user approval.** This
  repository does not modify the Mac's boot configuration, partitions, NVRAM
  or recovery state. See §6.
* A driver is not called "working" because it compiles; it can be described
  as "Compiles" until there is a passing test, and only as "Tested on
  physical hardware" / "Partially functional" / "Fully functional" when
  hardware logs exist.

## 2. Test levels

| Level | What | Runs on | Current use |
|---|---|---|---|
| L0 | Documented provenance, pinned commits, checksums | host | `docs/UPSTREAM.md`, `scripts/fetch-*.sh` |
| L1 | Host tool check, script syntax check, `make` targets | host | `scripts/bootstrap.sh`, `Makefile` |
| L2 | VM build tests (kernel, world, install) | QEMU/HVF VM | `scripts/freebsd_vm_build.py` |
| L3 | VM boot / runtime tests | QEMU/HVF VM | `scripts/vm_serial.py`, `make vm-smoke`, `make vm-test` |
| L4 | Physical Apple Silicon tests | MacBook Air M1 | **none yet — requires user approval** |

## 3. Milestone 1 test matrix and results (run 2026-12-28)

All commands were run from `Project/`. Logs are under `tests/logs/`.

| ID | Test | Result | Evidence |
|---|---|---|---|
| T1 | Host tool inventory (M1, macOS 27.2.1, QEMU/HVF, EDK2, no bmake) | PASS | `docs/RESEARCH.md` §2 |
| T2 | Official FreeBSD 15.2-RELEASE arm64 VM image (UFS qcow2) boots under QEMU/HVF to login prompt | PASS | `tests/logs/vm-boot-15.2-smoke.log` |
| T3 | VM inspection: `uname -a`, `hw.model` (= QEMU `virt` MIDR 0x610f0000, not Apple hardware), `hw.ncpu`, available tools | PASS | `tests/logs/vm-inspect-15.2.log` |
| T4 | Enlarged 40 GiB build disk first boot: `growfs` to 38 GiB; guest→host HTTP (`10.0.2.2:8099`); guest HTTPS egress | PASS | `tests/logs/vm-build-resize-check.log` |
| T5 | Fetch official `src.txz` in guest, SHA-256 match against release `MANIFEST`, extract `/usr/src` | PASS | `tests/logs/vm-build-session.log` |
| T6 | `make -j4 buildkernel KERNCONF=GENERIC` (unmodified FreeBSD 15.2 arm64 source) | PASS (`rc=0`, ~432 s, ~50,000 log lines) | `tests/logs/freebsd-15.2-buildkernel.log`, `tests/logs/freebsd-15.2-build-facts.txt` |
| T7 | `make -j4 buildworld` (unmodified FreeBSD 15.2 arm64 source) | see `docs/BUILDING.md` §5.4 / `freebsd-15.2-buildworld.log` | `tests/logs/freebsd-15.2-buildworld.log` |
| T8 | `make installworld installkernel KERNCONF=GENERIC`, reboot into locally built kernel, verify `uname -v` and kernel SHA-256 | see `freebsd-15.2-installed-facts.txt` | `tests/logs/vm-build-session.log`, `tests/logs/freebsd-15.2-installed-facts.txt` |
| T9 | Snapshot boot of build disk via `scripts/vm_serial.py` (`make vm-test`) | PASS | `tests/logs/vm-test-15.2.log` |

### 3.1 How each test is reproduced

```sh
cd Project
make deps            # T1
make fetch           # T2-T4 inputs (download + verify)
make vm-smoke        # T2/T3-like boot of pristine base image, read-only (-snapshot)
make build           # T5 -> T6 -> T7 -> export logs
make install         # T8: installworld/installkernel, reboot, collect facts
make vm-test         # T9: boot build disk read-only and print uname/facts
```

The raw QEMU command line used by every VM test is written as the first
line (`$ qemu-system-aarch64 ...`) of each serial log.

### 3.2 Expected observations for a passing build

* `/root/src.txz` SHA-256 equals
  `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d`.
* `/root/buildkernel.rc` and `/root/buildworld.rc` contain `0`;
  `/root/installworld.rc` contains `0`.
* Built kernel: `/usr/obj/usr/src/arm64.arm64/sys/GENERIC/kernel` exists.
* After install + reboot: `uname -v` shows a build date of **today**
  (2026-12-28) rather than the official release build date 2026-12-11, and
  `/boot/kernel/kernel` SHA-256 equals the SHA-256 of the built kernel
  recorded in `freebsd-15.2-build-facts.txt`. The serial transcript
  (`tests/logs/vm-build-session.log`) contains the full boot sequence after
  the reboot command.

## 4. Captured logs (`tests/logs/`)

| File | What it is |
|---|---|
| `vm-boot-15.2-smoke.log` | First boot of the official FreeBSD 15.2-RELEASE arm64 image under QEMU/HVF to login |
| `vm-inspect-15.2.log` | Commands run in the smoke VM: `uname -a`, `hw.model`, `hw.ncpu`, tool availability |
| `vm-build-resize-check.log` | First boot of the 40 GiB build disk: growfs, network checks |
| `vm-debug-src.log` | Debug session that found the shell-quoting bug in the first background-job launcher; shows `src.txz` checksum and `tar -tf` count (120,808) |
| `vm-build-session.log` | Full serial transcript of the resumable build: source fetch/verify/extract, buildkernel, buildworld, installworld/installkernel, reboot into the built kernel |
| `freebsd-15.2-buildkernel.log` | Complete `make buildkernel KERNCONF=GENERIC` output |
| `freebsd-15.2-buildworld.log` | Complete `make buildworld` output |
| `freebsd-15.2-installworld.log` | Complete `make installworld installkernel` output |
| `freebsd-15.2-build-facts.txt` | VM `uname`, built kernel/obj paths, SHA-256 of kernel and kernel.bin, disk usage |
| `freebsd-15.2-installed-facts.txt` | Pre-reboot and post-reboot `uname -v`, kernel SHA-256, `hw.*`, `kldstat`, first `dmesg` lines |
| `vm-test-15.2.log` | Snapshot boot of the final build disk (`make vm-test`) |

Logs are plain text and tracked in Git (small). VM disks, `src.txz`, source
trees and `/root/*.log` copies inside the VM are git-ignored.

## 5. Debugging notes from the first build attempt

* The first background-job launcher wrapped commands in
  `nohup sh -c '...'` without escaping nested single quotes. The guest shell
  therefore swallowed the remainder of the pipeline and waited on stdin;
  the console was idle with a partially downloaded `src.txz`.
  Fix: strict POSIX single-quoting helper (`_shquote`) and explicit
  `< /dev/null` on background jobs; the download, checksum verification and
  extraction were split into separate resumable background jobs with log and
  rc files (`scripts/freebsd_vm_build.py`). Evidence of the faulty state is
  in `tests/logs/vm-debug-src.log`; the fix is in the same commit series.
* `cat /root/<name>.rc` can transiently return an empty line while the file
  is being created by `echo $? > rc`; the poller treats "no status token" as
  still-running (status `None` in the host log) and polls again.

## 6. Physical hardware testing policy (not yet applicable)

Physical testing on the MacBook Air M1 will only happen when **all** of the
following hold:

1. The user has given explicit approval for the specific test.
2. A written recovery plan exists (macOS recovery/DFU, how to restore the
   existing boot payload, which partitions are touched and which are not).
3. A bootable medium / payload has been built and verified as far as
   possible without touching the machine (e.g. m1n1/U-Boot artifacts
   inspected, hashes recorded).
4. The test is read-only by default: no writes to the internal SSD until a
   read-only boot and hardware detection have been captured over serial.
5. The test is designed to capture serial console output without relying on
   the internal display or keyboard.

Every physical test will get its own log under `tests/logs/` (prefix
`hw-`), and `docs/HARDWARE_SUPPORT.md` will be updated from those logs only.

## 7. Planned additional tests (future milestones)

| Milestone | Test | Level |
|---|---|---|
| 2 | Build m1n1 / U-Boot `apple_m1_defconfig` at pinned revisions; record artifacts + hashes | L0/L1 |
| 2 | Build/validate Apple DTBs (`t8103-j274.dtb` for MacBook Air M1) and DT fixup script | L1 |
| 2 | Boot FreeBSD `loader.efi` + kernel under QEMU with an explicit `-dtb` (FDT attach path instead of ACPI) | L3 |
| 3 | Unit-test ANS2 queue/TCB descriptor building with fake register window in VM | L3 |
| 4 | Boot FreeBSD + `vt_simplefb` with a synthetic `/chosen` `simple-framebuffer` node in QEMU | L3 |
| 4-6 | Physical M1: serial-first bring-up, read-only storage probe, then installer tests | L4 (approval required) |
