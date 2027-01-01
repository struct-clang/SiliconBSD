# SiliconBSD — Building

Last updated: 2026-12-31.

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
| Kernel | FreeBSD 15.2-RELEASE `src.txz`, `make buildkernel KERNCONF=GENERIC` | `/usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel` in the VM |
| Userland (world) | FreeBSD 15.2-RELEASE `src.txz`, `make buildworld` | `/usr/obj/usr/src/arm64.aarch64/` in the VM |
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
│   ├── siliconbsd-build-15.2.qcow2      40 GiB build disk (mutated by builds)
│   ├── siliconbsd-15.2-clean.qcow2      clean baseline (sparse, ~2.7 GiB)
│   └── siliconbsd-15.2-clean.raw        clean baseline raw (sparse 40 GiB, ~3 GiB physical)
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
| `export` | Guest uploads `/root/buildkernel.log`, `/root/buildworld.log` (and `installworld.log`, `fetchsrc.log` if present) to the host TCP sink (`127.0.0.1:8097`, `nc -N 10.0.2.2 8097`). Host writes `tests/logs/freebsd-15.2-<name>.log` and `tests/logs/freebsd-15.2-build-facts.txt` (VM `uname`, kernel sizes and SHA-256). Complete logs are large (74 MB world log); move them to git-ignored `build/vm/raw-logs/` and keep `tests/logs/freebsd-15.2-build-logs-summary.txt` tracked. |
| `install` | Background: `make installworld installkernel KERNCONF=GENERIC ALLOW_PKGBASE_INSTALLWORLD=yes ALLOW_PKGBASE_INSTALLKERNEL=yes` when `--allow-pkgbase` is given (required for the pkgbase official image; disposable VM only); then `shutdown -r now`, waits for the `login:` prompt of the **same QEMU process** (the console log captures the new kernel's boot), logs in again, records `uname -v`, `uname -a`, `sysctl hw.model`, `hw.ncpu`, `uname -m`, `/boot/kernel/kernel` SHA-256, `kldstat`, `dmesg | head -40`, disk usage into `tests/logs/freebsd-15.2-installed-facts.txt`. |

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

### 5.4 Measured results (clean run 2026-12-30/31)

Run 1 (2026-12-28/29) proved source fetch/extract and a complete
`buildkernel` (`rc=0`, ~432 s), but the host slept during `buildworld` and
QEMU was killed; the UFS root needed `fsck` (see `docs/TESTING.md` §5 and
`tests/logs/vm-fsck-recovery-summary.log`).  The clean rebuild runs under
`caffeinate -dimsu` and always powers the guest off gracefully.

| Step | Result | Evidence |
|---|---|---|
| Host tool check | ok | `docs/RESEARCH.md` §2 |
| VM image download + SHA-256 | OK | `build/vm/CHECKSUM.SHA256` |
| `src.txz` SHA-256 in guest | OK (`721bdb69…4ad1d`) | `tests/logs/vm-build-session.log` |
| Extract `src.txz` | OK, ~16 s | `tests/logs/vm-build-session.log` |
| `buildkernel KERNCONF=GENERIC` (`-j4`, HVF) | **PASS** run 1 `rc=0` ~432 s; clean run `rc=0`, make time 386 s (~401 s wall), 50,042 lines | `tests/logs/freebsd-15.2-build-logs-summary.txt` (full log in `build/vm/raw-logs/`) |
| `buildworld` (`-j4`, HVF) | **PASS** `rc=0`, make time 5527 s (~92 min), 293,267 lines, finished 2026-12-30 20:06:40 UTC | `tests/logs/freebsd-15.2-build-logs-summary.txt`, `vm-build-session.log` |
| `installworld installkernel` + reboot | **PASS** after `--allow-pkgbase` override in the disposable build VM (`rc=0`; kernel install 9 s); rebooted into locally built kernel | `tests/logs/vm-build-session-install.log`, `tests/logs/freebsd-15.2-installed-facts.txt` |
| Built kernel SHA-256 vs installed | both `402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3` (19,073,968 bytes) | `tests/logs/vm-artifact-verify-15.2.log` |
| `make vm-test` snapshot boot | **PASS** (`rc=0`) | `tests/logs/vm-test-15.2.log` |

Note: `/usr/obj/usr/src/arm64.aarch64/toolchain-metadata.mk` (not
`arm64.arm64`) is the real object path.  The official 15.2 VM image is
pkgbase-installed, so `Makefile.inc1` blocks in-place
`installworld`/`installkernel` unless `ALLOW_PKGBASE_INSTALLWORLD=yes` and
`ALLOW_PKGBASE_INSTALLKERNEL=yes` are set; the `Makefile` `install` target
passes `--allow-pkgbase` to the driver for this disposable VM only.  The
complete 11 MB / 74 MB / 4.5 MB build logs live in git-ignored
`build/vm/raw-logs/` with sizes/SHA-256 summarized in
`tests/logs/freebsd-15.2-build-logs-summary.txt`.

### 5.5 Clean VM baseline image (`make clean-image`)

The build disk still holds `/usr/src` (1.7 GiB), `/usr/obj` (10 GiB) and
build logs, so `scripts/build_vm_image.py` creates a clean, standalone
baseline in a disposable overlay (the build disk itself is not modified):

1. Boot overlay, remove `/usr/src`, `/usr/obj`, `/root/*.log`/`.rc`,
   `/root/src.txz`, shell history, package cache and temp files, then fill
   the remaining space with zeros so deleted source/object blocks are not
   copied.
2. Power off cleanly and `qemu-img convert` the overlay to both a sparse
   `build/vm/siliconbsd-15.2-clean.qcow2` and a sparse raw
   `build/vm/siliconbsd-15.2-clean.raw` (40 GiB virtual, ~2.7 GiB / ~3 GiB
   physical on this host).
3. Record sizes and SHA-256 in `tests/logs/vm-clean-manifest.txt`; the
   cleanup session is `tests/logs/vm-clean-image-2026-12-31.log`.

`make vm-clean-test` (`scripts/vm_clean_test.py`) boots both images with
`-snapshot` and verifies kernel SHA-256
`402af02a8e2491568586bd9710363adcc93e76f154b3fea8cfe70f0b5b7d50b3`,
absence of `/usr/src` and `/usr/obj`, and clean `/root` contents
(`tests/logs/vm-clean-qcow2-15.2.log`, `vm-clean-raw-15.2.log`). The
pkgbase database is stale after `make installworld`; do not use `pkg(8)` to
manage this baseline. This is a VM test/development image, not a SiliconBSD
Base installer or an Apple Silicon boot artifact.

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
# On the official pkgbase image only (disposable test VM):
make installworld installkernel KERNCONF=GENERIC \
  ALLOW_PKGBASE_INSTALLWORLD=yes ALLOW_PKGBASE_INSTALLKERNEL=yes
shutdown -r now
# after reboot:
uname -v
sha256 /boot/kernel/kernel
```

Timing/observations from the first manual boot are in
`tests/logs/vm-boot-15.2-smoke.log` and `vm-inspect-15.2.log`.

---

## 7. Building boot assets (Milestone 2, host + FreeBSD VM)

These steps build the Apple Silicon boot chain artifacts on the host
(`build/` is git-ignored).  Nothing is installed on a physical Mac.

```sh
cd Project
make upstream          # pinned m1n1/U-Boot/Asahi Linux/docs checkouts
make m1n1              # host: scripts/build-m1n1.sh -> build/boot-assets/m1n1.bin
make dtb               # host: scripts/build-dtb.sh t8103-j313 (Asahi DTS)
make dtbs              # host: scripts/build-dtb-all.sh -> build/dt/apple/*.dtb
make simulate-dtb      # host: simulated m1n1 + U-Boot DT fixups -> build/dt/apple-sim/
make uboot-vm          # FreeBSD VM: scripts/uboot_vm_build.py (12 GiB disk, GNU ld)
make boot-bin          # host: scripts/build-boot-bin.sh -> build/boot-assets/boot.bin
make check-boot        # host: static validation of boot.bin + both ESP images
make clean-image       # host+VM: clean qcow2 + raw VM baseline from build disk
make vm-clean-test     # host+VM: snapshot boot-test clean qcow2 and raw
```

Measured results:

| Artifact | Result | Evidence |
|---|---|---|
| `m1n1.bin` | 5,046,272 bytes, SHA-256 `85bf608682fb0d1e59e87b91ababffecb27ad287bebcfe18894e3cd92dbeb68d` | `tests/logs/host-boot-assets-build-2026-12-30.log` |
| `t8103-j313.dtb` (Asahi DTS) | 70,043 bytes, SHA-256 `75c0fc721e8c987d67edf8176a05e8dceb4e8cc9221125ed9fc5a4ce4b8c525d` | `tests/logs/host-boot-assets-build-2026-12-30.log`, `tests/logs/boot-bin-manifest-2026-12-31.txt` |
| All Apple Mac DTBs | 51 DTBs (`t6*`, `t81*`) built, 0 failed | `scripts/build-dtb-all.sh`; manifest |
| U-Boot `apple_m1_defconfig` | PASS in FreeBSD 15.2 arm64 VM with GNU ld, `rc=0`; `u-boot-nodtb.bin`/`u-boot.bin` 698,072 bytes, SHA-256 `70b1abfa802e30962b607d42393e559c423e603965c7387f2299beb9fed4a2a9`; ARM64 Image header `image_size=0x11c110 >= 0xaa6d8`; `u-boot.dtb` 52,320 bytes. Earlier `ld.lld` link (695,136 bytes, `image_size=0x80000`) rejected by the m1n1 size assertion | `tests/logs/uboot-vm-build-2026-12-31.log`, `tests/logs/uboot-build-2026-12-31.log`, `tests/logs/uboot-gnu-ld-inspect-2026-12-31.log` |
| `boot.bin` | 9,604,294 bytes, SHA-256 `8696e451e07296772e10f21164b6d0d58d50929c34ac5e8a58949684e0512e09`; 51 DTBs + gzip(U-Boot) + m1n1 validated; `make check-boot` emulates m1n1 scanner/DTB selection and checks both ESP images | `tests/logs/boot-bin-assembly-2026-12-31.log`, `tests/logs/boot-bin-manifest-2026-12-31.txt`, `tests/logs/boot-chain-static-2026-12-31.log` |

**Status:** all boot assets are compiled/assembled on the host and validated
structurally only. The separately built host-side RAM-root ESP image (§7.1)
boots in QEMU `virt` with FDT only; `boot.bin` itself has **not** been
installed on a physical ESP or booted on M1 hardware. (The Apple variant
ESP image includes `boot.bin`, but is also host-side only and has not been
booted anywhere.)

Notes:

* `scripts/build-m1n1.sh` installs a minimal Rust toolchain into
  `build/toolchain/rust` if needed (`aarch64-unknown-none-softfloat`) and
  builds with Homebrew LLVM (`clang`, `lld`).
* `scripts/build-dtb.sh [board] [out.dtb]` preprocesses kernel DTS with
  `clang -E -nostdinc -undef -D__DTS__` and compiles with dtc.  Asahi DTS uses
  floating-point properties; Homebrew dtc 1.8.1 rejects them, so the script
  uses the newer U-Boot-built dtc (`build/uboot/scripts/dtc/dtc`,
  1.7.2-g52f07dcc) when present.  The MacBook Air M1 2020 board is
  **t8103-j313** (J313, MacBookAir10,1); `t8103-j274` is the Mac mini M1.
* `scripts/build-dtb-all.sh` builds the Apple Mac DTBs (`t6*`, `t81*`; old
  iPhone/T2 SoCs `t801x`/`t8020` are intentionally out of scope) from the
  pinned Asahi Linux tree into `build/dt/apple/`, which is the default DTB
  directory searched by `build-boot-bin.sh`.
* `scripts/uboot_vm_build.py` builds U-Boot in a FreeBSD arm64 VM because
  macOS Mach-O linking cannot link U-Boot host tools that rely on ELF
  `__start_*`/`__stop_*` linker section symbols.  It copies the official
  FreeBSD 15.2 image to `build/vm/uboot-build-15.2.qcow2`, resizes to 12 GiB,
  fetches the pinned U-Boot `git archive` from the host HTTP server, installs
  build tools via `pkg`, builds `apple_m1_defconfig`, and uploads
  `u-boot-nodtb.bin`, `u-boot.bin`, `u-boot.dtb`, the U-Boot-bundled Apple
  DTBs, facts and build log to `build/uboot-out/`.  Build requirements learned
  from the 2026-12-31 run (`tests/logs/uboot-vm-build-2026-12-31.log`):
  * packages: `gmake swig pkgconf bison flex gnutls bash
    aarch64-none-elf-binutils` (the build needs GNU make, bison/flex for
    kconfig/dtc, gnutls for `mkeficapsule`, bash for a U-Boot make rule, and
    GNU ld for the final U-Boot link);
  * link with `LD=/usr/local/bin/aarch64-none-elf-ld` (GNU ld 2.44). FreeBSD
    `ld.lld` mis-linked U-Boot's `.bss ADDR(.rela.dyn) (OVERLAY)` script:
    `.bss` was placed at address 0 and the ARM64 Image header got
    `image_size=0x80000` for a 695,136-byte binary. m1n1
    `payload.c:load_kernel()` asserts `size <= kernel->image_size`, so that
    image cannot be loaded. The script now rejects any U-Boot image with
    `image_size < file size` after upload; symbol evidence is in
    `tests/logs/uboot-gnu-ld-inspect-2026-12-31.log`;
  * `KCFLAGS=-idirafter\ /usr/include` so `-nostdinc` still finds FreeBSD's
    `stdbool.h`/stdarg headers;
  * override `CLANG_FLAGS=--target=aarch64-linux-gnu` to drop U-Boot's
    `-no-integrated-as` (the FreeBSD base VM has no `aarch64-linux-gnu-as`);
    clang's integrated assembler handles the target.
* `scripts/build-boot-bin.sh` concatenates
  `m1n1.bin + sorted Apple Silicon Mac DTBs + gzip -n(u-boot-nodtb.bin)` and
  validates the payload stream (DTB boundaries, gzip round-trip and the
  U-Boot ARM64 Image header `magic`/`image_size >= size` check) before
  writing `build/boot-assets/boot.bin` + manifest.  It refuses to run if the
  target `t8103-j313.dtb` is missing.  `scripts/validate-boot-artifacts.py`
  / `make check-boot` adds a fuller host-only static audit (m1n1 payload
  scanner emulation + DTB selection for target J313, GPT/CRC/FAT32 checks
  and `loader.conf` checks on both ESP images); log:
  `tests/logs/boot-chain-static-2026-12-31.log`.
* `scripts/simulate_apple_dtb.py` / `make simulate-dtb` applies host-side
  models of m1n1 `dt_set_memory`, `dt_set_fb` and CPU `cpu-release-addr`
  fixups to `build/dt/apple/t8103-j313.dtb`, recompiles the result under
  `build/dt/apple-sim/`, and validates it with `check-apple-dtb.sh --stage
  ready`; a second variant models U-Boot `ft_board_setup()` rewriting
  `/chosen/stdout-path` to `/chosen/framebuffer` and is expected to fail the
  `ready` check (`hw.fdt.console` is the mitigation). Values (8 GiB-class
  memory range, 2560x1600 framebuffer, CPU release table) are synthetic, and
  the script never executes m1n1 or U-Boot — it only exercises the
  validator against modelled fixups, not real firmware output or hardware.

### 7.1 RAM-root bring-up ESP image (host-side, QEMU-validated)

The first native boot target avoids needing an Apple storage driver by
putting the kernel and a small UFS2 root image on the ESP and loading the
root image from RAM as `md(4)`:

```sh
cd Project
make native-image   # builds root.img + esp-qemu-virt.img + esp-apple-j313.img
make vm-bringup     # QEMU virt, -dtb + acpi=off: verify loader/kernel/md root/shell
```

Inputs and outputs:

* `boot/freebsd/bringup/init.c` — static bring-up PID 1 (mounts `devfs`,
  opens `/dev/console`, prints `SILICONBSD_BRINGUP_READY`, runs
  `/rescue/sh -i` in a loop, handles shutdown signals for
  `halt`/`poweroff`/`reboot`).
* `boot/freebsd/bringup/build-rootfs.sh` — run inside the official base VM
  (`-snapshot`): compiles `init.c` with `cc -static`, copies
  `/rescue/rescue` and applet symlinks, creates a 32 MiB UFS2 `root.img`
  with `makefs -t ffs -o version=2 -B little`.
* `scripts/build_native_image.py` — orchestrates the two disposable VMs
  (base VM for `root.img` + `/boot/lua` + `/boot/defaults/loader.conf`;
  build VM for `/boot/kernel/kernel` and `/boot/loader.efi`, verified
  SHA-256 `402af02a…d50b3` equals the Milestone 1 built kernel), then
  creates a 128 MiB GPT disk with one FAT32 ESP using `mtools` and a small
  Python GPT writer. Both images use deterministic GPT UUIDs derived from
  the variant name; artifacts stay under git-ignored
  `build/native-bringup/`.
* Two ESP variants:
  * `esp-qemu-virt.img` — `hw.fdt.console="/pl011@9000000"`, `kern.cfg.order="fdt"`,
    no Apple payload. Booted by `make vm-bringup`
    (`scripts/vm_bringup_test.py`) under QEMU `virt` with
    `-M virt,acpi=off -dtb <QEMU DTB>`, matching the DTB dump to the VM
    topology.
  * `esp-apple-j313.img` — `hw.fdt.console="/soc/serial@235200000"` plus
    `/m1n1/boot.bin`. Host-side artifact only; **not booted in QEMU or on
    hardware, not installed**.
* `tests/logs/native-bringup-manifest.txt` — sizes/SHA-256 of inputs and
  both images plus the ESP tree summary; `tests/logs/vm-bringup-15.2.log` —
  serial transcript of the QEMU test (T15 in `docs/TESTING.md`).

Requirements: the base and build qcow2 images from Milestone 1 plus
Homebrew `mtools`. `make native-image` takes a few minutes (two VM boots and
a ~33 MB guest→host upload). The generated `root.img` hash changes with
in-image timestamps; the workflow is reproducible, not bit-identical.

### 7.2 Out-of-tree Apple modules (`drivers/`, `make vm-drivers`)

Native Apple Silicon kernel modules live under `Project/drivers/`
(`drivers/soc/` for shared SoC cores and `drivers/storage/` for the ANS2
storage foundation) and are built out-of-tree against the FreeBSD 15.2
source and `GENERIC` object tree already present in
`build/vm/siliconbsd-build-15.2.qcow2`:

```sh
cd Project
caffeinate -dimsu make vm-drivers
```

`scripts/build_drivers_vm.py` packs `drivers/` recursively (Makefiles,
headers, sources) into a tarball, starts a local HTTP server, boots the build
VM with QEMU `-snapshot` (the disk is never modified), logs in over serial,
fetches and checksum-verifies the tarball, runs `make SYSDIR=/usr/src/sys
KERNBUILDDIR=/usr/obj/usr/src/arm64.aarch64/sys/GENERIC` (the top-level
`drivers/Makefile` builds `soc/` and `storage/` recursively) with the
kernel's `-Werror` flags, then `kldload`/`kldstat`/`kldunload` each module.
Each built `.ko` is uploaded to `build/drivers-out/` and the transcript is
written to `tests/logs/drivers-vm-build-<UTC date>.log`.

Current modules:

* `apple_sart` (`drivers/soc/apple_sart/`): SART DMA address filter for
  `apple,t8015-sart`, `apple,t8103-sart`, `apple,t6000-sart`; ported from
  Asahi `drivers/soc/apple/sart.c` under its MIT license option.
* `apple_mailbox` (`drivers/soc/apple_mailbox/`): ASC/T8015/M3 coprocessor
  mailbox (`apple,asc-mailbox-v4`, `apple,t8015-asc-mailbox`,
  `apple,m3-mailbox-v2`); ported from Asahi `drivers/soc/apple/mailbox.c`
  under its MIT license option. Attach calls `apple_pmgr_power_on_consumer()`
  for any `power-domains` on the mailbox node itself (`MODULE_DEPEND` on
  `apple_pmgr`; no runtime PM, no power-off on detach). FreeBSD port
  differences: only the
  `recv-not-empty` IRQ is requested, RX callbacks run after the receive spin
  lock is released (bounded 8-message batches), and TX FIFO readiness is
  polled with a 500 ms timeout instead of using the level-triggered
  `send-empty` IRQ.
* `apple_rtkit` (`drivers/soc/apple_rtkit/`): RTKit coprocessor IPC core
  over `apple_mailbox` (protocol v11-v12 management, endpoints, power
  states, syslog/OSLOG/ioreport/crashlog, ordered RX taskqueue, completions);
  ported from Asahi `drivers/soc/apple/rtkit.c`, `rtkit-internal.h` and
  `rtkit-crashlog.c` under the MIT option.  `MODULE_DEPEND` makes
  `kldload apple_rtkit` pull in `apple_mailbox`; the test harness loads
  modules in dependency order and unloads them in reverse.  Consumer
  `shmem_setup` is mandatory (no DMA-coherent fallback); `rtkit-helper` is
  not ported and DCP/ACIO consumers do not exist yet.  The SMC core below
  is the first RTKit consumer; the `apple_ans` driver below supplies
  `shmem_setup`/`shmem_destroy` callbacks and creates an RTKit instance only
  after an explicit opt-in `dev.apple_ans.<unit>.boot=1` write.
* `apple_pmgr` (`drivers/soc/apple_pmgr/`): PMGR power-state and reset
  controller for `apple,t8103-pmgr-pwrstate` / `apple,pmgr-pwrstate` nodes
  inside the parent PMGR `simple-mfd`/`syscon` block; ported from Asahi
  `drivers/pmdomain/apple/pmgr-pwrstate.c` under the MIT option.  Implements
  pwrstate on/off/status, auto-PM, `apple,min-state`, force-disable/reset,
  always-on, externally-clocked, multi-parent `power-domains` recursion,
  OFW `hwreset` provider and phandle/consumer helpers; no Linux `genpd`, no
  refcounting.  `apple-pmgr-misc.c` is not applicable to M1 and not ported.
* `apple_dart` (`drivers/soc/apple_dart/`): bypass-first DART IOMMU
  foundation for `apple,t8103-dart`, `apple,t8103-usb4-dart`,
  `apple,t6000-dart` and `apple,t8110-dart`; independent BSD-2-Clause
  reimplementation written from the hardware register interface (no code
  copied from the GPL-2.0-only Asahi driver).  Implements parameter
  discovery, PMGR power-on, lock detection, unlocked reset, shared fault IRQ
  logging, bypass/disable API and sysctls; **no page tables, IOMMU framework
  or busdma integration yet**.  Loading on a live system resets unlocked
  DARTs and blocks DMA (TCR=0) on all matched streams until bypass or
  translation is programmed.  `make check-dart` is a separate host-side DTB
  audit (T26, no driver execution).
* `apple_smc` (`drivers/soc/apple_smc/`): SMC core key protocol and first
  RTKit consumer for `apple,t8103-smc` / `apple,smc`; ported from Asahi
  `drivers/mfd/macsmc.c` + `include/linux/mfd/macsmc.h` under the MIT
  option.  Maps `smc` and `sram` windows, obtains the mailbox via
  `apple_mbox_get()`, initializes RTKit endpoint `0x20` with a
  `shmem_setup` callback mapping the 0x1000-byte SMC buffer inside `sram`,
  sends `SMC_MSG_INITIALIZE`, and implements key read/write/RW, key
  enumeration, key info, key-exists, notification logging, sysctls
  (`dev.apple_smc.<unit>.*`) and an `ofw_bus` child-device framework
  (`apple_smc_get_handle()`, per-child devinfo, generic OFW getters,
  `bus_child_pnpinfo`/`bus_get_device_path`, children deleted first on
  detach).  Only the hwmon child cell is implemented; `gpio`, `reboot`,
  `rtc`, atomic mode and the consumer notification API are not implemented.
  The DTB places SMC before its mailbox sibling and FreeBSD has no deferred
  probe, so load `apple_mailbox` before `apple_smc`; the test harness does.
  `make check-smc` is a separate host-side DTB audit (T27/T29, no driver
  execution).
* `apple_smc_hwmon` (`drivers/soc/apple_smc_hwmon/`): read-only SMC hwmon
  sensor child cell for `apple,smc-hwmon`; ported from Asahi
  `drivers/hwmon/macsmc-hwmon.c` under the MIT option.  Attaches below
  `apple_smc` (`MODULE_DEPEND(apple_smc_hwmon, apple_smc, 1, 1, 1)`), reads
  the DT sensor list at attach, skips sensors whose SMC keys are absent,
  and exposes `dev.apple_smc_hwmon.<unit>.<sanitized-node-name>` sysctls:
  optional `label` plus read-only `value` in Linux hwmon units (temp m°C,
  voltage mV, current mA, power uW) or fan `input`/`minimum`/`maximum`/
  `target` (RPM).  Only `flt ` and `ioft` keys are supported (upstream
  conversions).  Upstream's unsafe `fan_control` write path is not ported;
  no hwmon midlayer (no `sensors(1)` database) and no fan-control attributes.
* `apple_ans` (`drivers/storage/apple_ans/`): ANS2 NVMe platform
  controller foundation with explicit opt-in RTKit boot/reset and
  read-only admin/identify probe paths for
  `apple,t8103-nvme-ans2` / `apple,nvme-ans2`, an independent BSD-2-Clause
  implementation written from hardware/register/NVMe facts (the GPL-2.0
  Asahi `drivers/nvme/host/apple.c` and GPL-2.0+ U-Boot
  `drivers/nvme/nvme_apple.c` were consulted for facts only; no code
  copied).  Conservative attach: `apple_pmgr_power_on_consumer()`, maps
  `nvme`/`ans` windows, allocates IRQ resource 0 without a handler, resolves
  `apple,sart` (not DART), mailbox (`apple_mbox_get(dev, 0)`) and PMGR reset
  handle; diagnostic sysctls (`nvme_base`, `nvme_size`, `ans_base`,
  `ans_size`, `irq`, `boot_status`, `coproc_ctrl`, `nvme_cap`, `nvme_cc`,
  `nvme_csts`, `boot_result`, `last_boot_status`, `probe_result`,
  `last_cqe_status`, `ctrl_cap`, `ctrl_vid`, `ctrl_ssvid`, `ctrl_nn`,
  `ctrl_sqes`, `ctrl_cqes`, `ctrl_serial`, `ctrl_model`, `ctrl_firmware`,
  `nsid`, `ns_nsze`, `ns_lba_size`, `ns_capacity`, `boot`, `probe`); RTKit
  `shmem_setup`/`shmem_destroy` callbacks using coherent single-segment
  busdma memory + SART allow-list add/remove.  **Attach does no RTKit
  init/boot and no register writes.**  Writing 1 to
  `dev.apple_ans.<unit>.boot` triggers the opt-in path: lazy
  `apple_rtkit_init()`, reject crashed RTKit, clean shutdown of a running
  RTKit + clear `RUN`, then PMGR reset assert -> `apple_rtkit_reinit()` ->
  deassert -> set `RUN` -> `apple_rtkit_boot()` (or `apple_rtkit_wake()`
  without reset if CPU `RUN` is already set), polling boot status
  `0xde71ce55` every 1 ms up to 1000 ms; values other than 1 are rejected;
  detach shuts down/clears `RUN`/frees an RTKit instance created by this
  path.  Writing 1 to `dev.apple_ans.<unit>.probe` (after `boot=1`;
  requires running non-crashed RTKit and boot status `0xde71ce55`, refuses
  an enabled controller, checks CAP MPSMIN=0/depth) allocates coherent
  page-aligned busdma admin SQ depth 2, admin CQ depth 2, `0x2000` TCB
  array and 4096-byte identify buffers registered in SART, programs
  `UNKNOWN_CTRL` clear `PRP_NULL_CHECK`, `MODESEL=0`, `LINEAR_SQ_CTRL=1`,
  `MAX_PEND_CMDS_CTRL=64|64<<16`, `NVMMU_NUM_TCBS=63`,
  `AQA=0x00010001`, ASQ/ACQ and NVMMU ASQ TCB bases, `CC=EN|IOSQES=6|
  IOCQES=4|MPS=0`, waits `CSTS.RDY` (fatal check, 5 s), submits read-only
  Identify Controller (CNS=1), Active Namespace List (CNS=2) and Identify
  Namespace (CNS=0, first active id) via the pure helpers with tag 0, DMA
  sync, `LINEAR_ASQ_DB` doorbell, polled CQ (100 us/5 s),
  `NVMMU_TCB_INVAL`/`TCB_STAT` invalidation, `ACQ_DB`, CID/status checks
  and parsing into the read-only ident sysctls; failure/boot/detach disable
  the controller and remove/free SART+DMA buffers.  **No** automatic RTKit
  boot/reset at attach, **no** register writes at attach, no interrupt
  handler, no IO queue/read-write command, no namespace/disk attachment or
  shutdown handler.  All opt-in RTKit/reset/boot and probe paths are
  unexecuted in VM and on hardware.  `make check-ans` is a separate
  host-side DTB audit (T32, `tests/logs/ans-dtb-audit-2027-01-01.log`).
* `apple_sart`, `apple_mailbox`, `apple_ans`, `apple_dart` and `apple_smc`
  call `apple_pmgr_power_on_consumer(dev)` during attach and declare
  `MODULE_DEPEND(..., apple_pmgr, 1, 1, 1)`; `apple_rtkit` is a library and
  relies on its consumers (the SMC core is the first; `apple_ans` supplies
  ops/shmem callbacks and creates an RTKit instance only after an explicit
  opt-in boot sysctl write) to power
  domains; `apple_ans` also depends on `apple_sart`, `apple_mailbox` and
  `apple_rtkit`; `apple_smc_hwmon` depends on `apple_smc`.
  All eight modules have only been compile/load-tested in QEMU `virt`, which
  has no matching FDT nodes: the attach-time PMGR power-on calls,
  probe/attach/MMIO/IRQ/FIFO behavior, RTKit protocol/shmem paths, PMGR
  syscon/power/reset transitions, DART reset/fault/bypass paths, SMC
  probe/RTKit/SRAM/key/sysctl paths, SMC child-device creation/attachment,
  hwmon sensor registration/sysctl reads/conversions, ANS2 attach/window/
  reset/IRQ/SART/busdma-shmem paths, the opt-in RTKit/reset/boot path,
  the opt-in admin queue/controller init and identify probe (admin DMA/SART
  buffers, MMIO writes, doorbells, NVMMU invalidation) and all hardware
  behavior remain untested.  Latest transcript:
  `tests/logs/drivers-vm-build-ans-2027-01-01.log` (T33; all eight modules,
  source archive SHA-256 `3e3f423a…51c0` (final tree after correcting the
  identify receive buffer to `BUS_DMASYNC_PREREAD`; prior probe archives
  `d6347dac…f5cd` and `0d56d99e…b64e`, before that `08348169…4494` after
  pure NVMe helpers and
  fake-controller test, `b1977f1b…88e7`; `apple_ans.ko` now 32,728 bytes
  SHA-256 `ebc54ee0…8543` — a separate userland fake-register/
  controller-model helper unit test (`make vm-ans-unit`, T34, log
  `tests/logs/ans-desc-unit-2027-01-01.log`, 1328 checks) exercises the
  boot-decision, TCB/queue and NVMe admin/identify helpers; previous final SoC log
  `tests/logs/drivers-vm-build-smc-hwmon-final-2026-12-31.log`, T31; initial
  T30 log `drivers-vm-build-smc-hwmon-2026-12-31.log`; T28 SMC log
  `drivers-vm-build-smc-2026-12-31.log`; DART log
  `drivers-vm-build-dart-2026-12-31.log`, T25; earlier wiring log
  `drivers-vm-build-pmgr-wiring-2026-12-31.log`, T24; original PMGR log
  `drivers-vm-build-pmgr-2026-12-31.log`, T23).

These modules are **not** part of `GENERIC` yet.  In QEMU `virt` loading
only registers the drivers because no matching FDT nodes exist; on Apple
hardware they would match real nodes and run all the unvalidated attach/MMIO
paths (and `apple_dart` would reset unlocked DARTs and block their DMA until
bypass/translation is programmed; `apple_smc` would initialize the SMC and
enable notifications, and `apple_smc_hwmon` would register sensor sysctls
that read SMC keys; `apple_ans` would power on the `ans`/`apcie0` PMGR
domains, map the ANS2 windows and resolve SART/mailbox/reset — attach itself
performs no register writes, but it still mutates PMGR power state, and the
explicit `dev.apple_ans.<unit>.boot=1` action would assert/reset the PMGR
reset, start RTKit and write ANS/NVMe registers, and
`dev.apple_ans.<unit>.probe=1` would program the admin queue/controller and
issue Identify commands; no ANS2 behavior is validated).  Do not install or
load these modules, and never write the `apple_ans` `boot` or `probe`
sysctls on Apple hardware, without an approved test plan
(`docs/RECOVERY.md`, `docs/TESTING.md` §6).

## 8. Upstream reference checkouts

`scripts/fetch-upstream.sh` / `make upstream` clones the pinned research
trees into `Project/third_party/` (git-ignored; see `docs/UPSTREAM.md` for
commits and licenses):

* `m1n1` (AsahiLinux/m1n1)
* `u-boot` (AsahiLinux/u-boot, branch `asahi`)
* `asahi-linux` (sparse clone of AsahiLinux/linux, branch `asahi`)
* `asahi-docs` (AsahiLinux/docs)

These are read-only references for Milestone 2+ driver and boot work.

---

## 9. Troubleshooting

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
