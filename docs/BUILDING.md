# SiliconBSD — Building

Last updated: 2026-12-28.

This document describes how to reproduce the SiliconBSD build environment and
build the **unmodified FreeBSD 15.2-RELEASE arm64 kernel and userland** from
pinned official release inputs on an Apple Silicon Mac. It also describes the
build VM, the scripts, and how the results were verified.

Nothing in this document touches the Mac's boot configuration, partitions or
macOS installation. Everything happens inside `Project/build/` (git-ignored)
and inside a QEMU virtual machine.

---

## 1. What is built

| Artifact | Source | Where |
|---|---|---|
| Kernel | FreeBSD 15.2-RELEASE `src.txz`, `make buildkernel KERNCONF=GENERIC` | `/usr/obj/usr/src/arm64.arm64/sys/GENERIC/kernel` in the VM |
| Userland (world) | FreeBSD 15.2-RELEASE `src.txz`, `make buildworld` | `/usr/obj/usr/src/arm64.arm64/` in the VM |
| Installed system | `make installworld installkernel KERNCONF=GENERIC` into the VM root | VM disk `build/vm/siliconbsd-build-15.2.qcow2` |
| Logs + facts | build logs and `uname`/SHA-256 facts uploaded to the host | `Project/tests/logs/` (tracked, small text files) |

The kernel and userland are **unmodified upstream FreeBSD 15.2-RELEASE**
(revision `188a89823921`, `releng/15.2`). SiliconBSD-specific kernel changes
start in Milestone 2/3 and will live in `Project/freebsd/patches/`.

---

## 2. Host requirements

Measured on the development machine: MacBook Air M1 (2020), 8 GB RAM, 8
cores, macOS 27.2.1, ~152 GB free disk.

| Requirement | Notes |
|---|---|
| Apple Silicon Mac with macOS + HVF | QEMU `-accel hvf -cpu host` is used. (An Intel Mac or Linux host could use TCG/KVM but is not what was validated.) |
| QEMU ≥ 11 (`qemu-system-aarch64`, `qemu-img`) + EDK2 AArch64 firmware | `brew install qemu`; firmware at `/opt/homebrew/share/qemu/edk2-aarch64-code.fd` |
| Python 3 (stdlib only) | Serial console automation (`scripts/vm_serial.py`) |
| `curl`, `xz`, `git` | Fetching/decompressing inputs |
| Disk space | ~25 GB for inputs + VM disks + build objects (the 40 GiB build disk is sparse; it reached ~5 GB during the kernel build) |
| RAM | 4 GB given to the VM (`--mem`), 8 GB host is sufficient |

`make deps` (`scripts/bootstrap.sh`) checks all of the above and creates the
git-ignored build directory layout. `--install` makes it call
`brew install qemu xz` for missing packages.

Why a FreeBSD VM? FreeBSD's `make buildworld`/`buildkernel` expects a FreeBSD
host (bmake and FreeBSD host tools). The macOS host has no bmake and cannot
cross-build the FreeBSD base system out of the box. Running an official
FreeBSD arm64 VM under QEMU/HVF gives a first-party toolchain at near-native
speed.

---

## 3. Quick start

Run from `Project/`:

```sh
make deps        # check host tools, create build/ layout
make fetch       # download + verify src.txz and VM image, make 40 GiB build disk
make build       # in VM: extract source, buildkernel, buildworld, export logs
make install     # in VM: installworld + installkernel, reboot into built kernel
make vm-test     # boot build disk (snapshot) and print uname/facts
```

Or step by step with the scripts directly:

```sh
./scripts/bootstrap.sh
./scripts/fetch-release.sh
./scripts/fetch-upstream.sh          # optional: Asahi/m1n1/U-Boot research trees
python3 scripts/freebsd_vm_build.py --phases source,kernel,world,export
python3 scripts/freebsd_vm_build.py --phases install
```

`--phases` is resumable: state (source tree, `/usr/obj`, built kernel/world,
logs) stays on the VM disk. Re-running a finished phase redoes it; running
only later phases (`--phases export`, `--phases install`) boots the existing
disk and continues.

---

## 4. Inputs, URLs and checksums

### 4.1 FreeBSD 15.2-RELEASE source

* URL: `https://download.freebsd.org/releases/arm64/15.2-RELEASE/src.txz`
* SHA-256: `721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d`
  (from the release `MANIFEST`; note `CHECKSUM.SHA256` does not list
  `src.txz` for 15.2-RELEASE).
* Size: 229,020,428 bytes; 120,808 tar entries; extracts to 1.7 GB.

### 4.2 FreeBSD 15.2-RELEASE arm64 VM image

* URL: `https://download.freebsd.org/releases/VM-IMAGES/15.2-RELEASE/aarch64/Latest/FreeBSD-15.2-RELEASE-arm64-aarch64-ufs.qcow2.xz`
* SHA-256: `e38995873c7f21aa89e1fcb92efba569ea9160baafa5d1a5ca55fa961ea14cba`
  (verified against the release `CHECKSUM.SHA256`).
* Decompressed virtual size: 6 GiB (UFS root, default root password `root`,
  first boot grows the root filesystem to fill the disk).

### 4.3 Build disk

`freebsd-15.2-base.qcow2` is copied to
`siliconbsd-build-15.2.qcow2` and enlarged with
`qemu-img resize ... 40G`. On first boot FreeBSD's `growfs` expands
`/dev/gpt/rootfs` to 38 GiB (captured in
`tests/logs/vm-build-resize-check.log`).

All files live under `Project/build/`:

```
build/
├── vm/
│   ├── CHECKSUM.SHA256
│   ├── FreeBSD-15.2-RELEASE-arm64-aarch64-ufs.qcow2.xz
│   ├── freebsd-15.2-base.qcow2          pristine decompressed image
│   └── siliconbsd-build-15.2.qcow2      40 GiB build disk (mutated by builds)
└── freebsd/release-15.2/
    ├── CHECKSUM.SHA256, MANIFEST, src.txz
    └── usr/src/                          extracted source tree (host mirror)
```

---

## 5. How the VM build works

`scripts/freebsd_vm_build.py` is the whole orchestrator. It runs on the host
and talks to the VM only through the serial console.

### 5.1 QEMU command line (what `scripts/vm_serial.py` runs)

```
qemu-system-aarch64 \
  -M virt -accel hvf -cpu host -smp 4 -m 4096 \
  -bios /opt/homebrew/share/qemu/edk2-aarch64-code.fd \
  -drive if=virtio,format=qcow2,file=Project/build/vm/siliconbsd-build-15.2.qcow2 \
  -display none -monitor none -serial stdio \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0
```

The build disk is booted **without** `-snapshot` (writes persist). Test runs
use `-snapshot` by default so the base image is never modified.

### 5.2 Serial automation

`scripts/vm_serial.py` (class `QemuVM`) attaches to QEMU's stdio serial,
waits for `login:`, logs in as `root` (password `root`), sends commands,
matches the `root@...# ` prompt, and writes the complete transcript to a log
file. The transcript — including all kernel boot messages — is the evidence
for every VM test.

### 5.3 Phases

| Phase | What happens inside the guest |
|---|---|
| `source` | Host serves `build/freebsd/release-15.2/` via HTTP on `127.0.0.1:8099`. Guest runs `fetch -q -o /root/src.txz http://10.0.2.2:8099/src.txz`, verifies SHA-256 with `sha256 -q`, then `tar -xf /root/src.txz -C /` (background job; log `/root/extractsrc.log`) and removes the tarball. |
| `kernel` | Background: `cd /usr/src && make -j4 buildkernel KERNCONF=GENERIC > /root/buildkernel.log 2>&1`; exit status recorded in `/root/buildkernel.rc`. |
| `world` | Background: `cd /usr/src && make -j4 buildworld > /root/buildworld.log 2>&1`. |
| `export` | Guest uploads `/root/buildkernel.log`, `/root/buildworld.log` (and `installworld.log`, `fetchsrc.log` if present) to the host TCP sink (`127.0.0.1:8097`, `nc -N 10.0.2.2 8097`). Host writes `tests/logs/freebsd-15.2-<name>.log` and `tests/logs/freebsd-15.2-build-facts.txt` (VM `uname`, kernel sizes and SHA-256). |
| `install` | Background: `make installworld installkernel KERNCONF=GENERIC`; then `shutdown -r now`, waits for the `login:` prompt of the **same QEMU process** (the console log captures the new kernel's boot), logs in again, records `uname -v`, `uname -a`, `hw.model`/`hw.ncpu`/`hw.machine_arch`, `/boot/kernel/kernel` SHA-256, `kldstat`, `dmesg | head -40`, disk usage into `tests/logs/freebsd-15.2-installed-facts.txt`. |

Implementation notes:

* Host → guest networking is QEMU user-mode networking: guest sees the host
  loopback as `10.0.2.2`.
* Background guest jobs are launched as
  `nohup sh -c '<cmd>; echo $? > /root/<name>.rc' > /root/<name>.log 2>&1 </dev/null &`
  with strict shell single-quoting, so the serial console stays free and
  command input is never swallowed.
* `wait_bg()` polls `/root/<name>.rc` and `wc -l < /root/<name>.log` every
  30–45 s and prints progress to the host log.
* `export` reuses the already-running VM; facts are collected with normal
  foreground shell commands.

### 5.4 Measured results (run 1, 2026-12-28)

| Step | Result | Evidence |
|---|---|---|
| Host tool check | ok | `docs/RESEARCH.md` §2 |
| VM image download + SHA-256 | OK | `build/vm/CHECKSUM.SHA256` |
| `src.txz` SHA-256 in guest | OK (`721bdb69…4ad1d`) | `tests/logs/vm-build-session.log` |
| Extract `src.txz` | OK, ~16 s | `tests/logs/vm-build-session.log` |
| `buildkernel KERNCONF=GENERIC` (`-j4`, HVF) | see `tests/logs/freebsd-15.2-build-facts.txt`; log `tests/logs/freebsd-15.2-buildkernel.log` | run 1 |
| `buildworld` (`-j4`, HVF) | see `tests/logs/freebsd-15.2-buildworld.log` | run 1 |
| `installworld installkernel` + reboot | see `tests/logs/freebsd-15.2-installed-facts.txt` | run 1 |

(Exact timings and the built-kernel `uname -v`/SHA-256 are recorded in the
files under `tests/logs/`; this section is updated from them.)

---

## 6. Reproducing the build manually (without the Python orchestrator)

```sh
# 1. Host: fetch + verify
cd Project
./scripts/fetch-release.sh

# 2. Host: serve source to the guest
( cd build/freebsd/release-15.2 && python3 -m http.server 8099 --bind 127.0.0.1 ) &

# 3. Host: boot the build VM and attach the serial console
qemu-system-aarch64 -M virt -accel hvf -cpu host -smp 4 -m 4096 \
  -bios /opt/homebrew/share/qemu/edk2-aarch64-code.fd \
  -drive if=virtio,format=qcow2,file=build/vm/siliconbsd-build-15.2.qcow2 \
  -display none -monitor none -serial stdio \
  -netdev user,id=n0 -device virtio-net-pci,netdev=n0 | tee build/vm/manual-session.log

# 4. In the guest serial console: log in as root / root, then
fetch -q -o /root/src.txz http://10.0.2.2:8099/src.txz
echo '721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d  /root/src.txz' | sha256 -c -
tar -xf /root/src.txz -C /
cd /usr/src
make -j4 buildkernel KERNCONF=GENERIC
make -j4 buildworld
make installworld installkernel KERNCONF=GENERIC
shutdown -r now
# after reboot:
uname -v
sha256 /boot/kernel/kernel
```

Timing/observations from the first manual boot are in
`tests/logs/vm-boot-15.2-smoke.log` and `vm-inspect-15.2.log`.

---

## 7. Upstream reference checkouts

`scripts/fetch-upstream.sh` / `make upstream` clones the pinned research
trees into `Project/third_party/` (git-ignored; see `docs/UPSTREAM.md` for
commits and licenses):

* `m1n1` (AsahiLinux/m1n1)
* `u-boot` (AsahiLinux/u-boot, branch `asahi`)
* `asahi-linux` (sparse clone of AsahiLinux/linux, branch `asahi`)
* `asahi-docs` (AsahiLinux/docs)

These are read-only references for Milestone 2+ driver and boot work.

---

## 8. Troubleshooting

* **`no login prompt`** — QEMU may still be in EDK2; the timeout is 300 s.
  Check the session log (`tests/logs/vm-build-session.log`). Ensure no other
  QEMU instance is holding the disk.
* **Port conflicts** — host HTTP (8099) and upload sink (8097) bind
  `127.0.0.1`; use `--http-port` / `--upload-port` if something else is
  listening.
* **`guest command timed out`** — the serial driver matches the root prompt
  `root@...# `; if a command changes the prompt or hangs, inspect the tail
  printed by `fail()`.
* **Resume after interruption** — just re-run with the needed `--phases`;
  `/usr/src` and `/usr/obj` persist on the build disk. If a background job was
  left running, wait for it or reboot the VM.
* **Disk full** — 40 GiB virtual disk; `df -h /` is printed at each phase
  start and in the facts file.
* **macOS resources** — `--mem 4096 --cpus 4 --jobs 4` is sized for an 8 GB
  M1; adjust if the host has more RAM/cores.
