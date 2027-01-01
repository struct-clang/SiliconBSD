# SiliconBSD — Installation

Last updated: 2026-12-31.

## 1. Current state: there is no installable SiliconBSD release yet

SiliconBSD is at Milestone 1 complete and Milestone 2 in progress. What
exists today is:

* a build VM with **unmodified FreeBSD 15.2-RELEASE** userland and kernel
  from official `src.txz` plus locally built kernel/world (see
  `docs/BUILDING.md`);
* a test harness that boots FreeBSD arm64 images under QEMU/HVF;
* **host-side native bring-up artifacts** under `build/native-bringup/`
  (git-ignored): a tiny UFS2 RAM-root image (`root.img`), a static bring-up
  PID 1 + `/rescue/sh` environment, and two 128 MiB GPT/ESP disk images. The
  QEMU `virt` variant boots through EDK2 → FreeBSD `loader.efi` → locally
  built kernel → preloaded `md0` root → static userland with FDT only
  (`make vm-bringup`, `tests/logs/vm-bringup-15.2.log`). The MacBook Air M1
  (`j313`) variant is assembled on the host with `/m1n1/boot.bin` and the
  Apple serial path in `loader.conf`, but it has **not been installed or
  booted anywhere**.

There is **no SiliconBSD installer, no SiliconBSD installation image, and no
supported way to install SiliconBSD on a Mac's internal disk yet**. Apple
Silicon platform support (storage, USB, display, keyboard, power management)
is still in the research/design stage (`docs/HARDWARE_SUPPORT.md`).

> **Warning:** Do not attempt to replace, shrink or repartition the macOS
> container or modify the Mac's boot configuration to boot this build. The
> build and ESP images are test artifacts. Native boot experiments will be
> documented here and will require explicit user approval plus a recovery
> plan before anything touches the physical machine.

---

## 2. Running the current build in a VM (supported today)

Prerequisites: Apple Silicon Mac, QEMU with HVF, EDK2 firmware, ~25 GB free
disk, and `mtools` (`mformat`, `mmd`, `mcopy`, `mdir`) for the ESP images.
See `docs/BUILDING.md` §2.

```sh
cd Project
make deps
make fetch
make build         # source + buildkernel + buildworld + export logs
make install       # installworld + installkernel + reboot into built kernel
make vm-test       # boot the build disk (read-only snapshot) and print facts
```

* VM credentials: user `root`, password `root` (official FreeBSD VM image
  default; this is a local test VM, not a production configuration).
* Logs are written to `tests/logs/`.
* `make vm-smoke` boots the pristine official image read-only (`-snapshot`)
  and runs `uname -a`.

### 2.1 What the VM is

The VM is a generic QEMU `virt` machine with EDK2 UEFI firmware — it is
**not** an Apple Silicon platform model. It proves that the FreeBSD arm64
kernel/world build works and boots under UEFI + ACPI on arm64; it does not
exercise Apple hardware or the Apple device tree.

### 2.2 Disk layout of the build VM (throwaway test system)

| Partition | Content |
|---|---|
| EFI System Partition (FAT) | EDK2 boots `/EFI/BOOT/BOOTAA64.EFI` (FreeBSD `loader.efi`) |
| UFS root (`/dev/gpt/rootfs`) | FreeBSD 15.2-RELEASE expanded to 38 GiB; `/usr/src` (official source), `/usr/obj` (build output), `/boot/kernel/kernel` (locally built kernel after `make install`) |

This is a developer/test VM image only; it is not an installer layout.

### 2.3 RAM-root native bring-up image (host-side artifact, QEMU-validated)

Because a normal FreeBSD root partition cannot be read on Apple Silicon
without a functional ANS2 storage driver (the out-of-tree `apple_ans`
foundation has no IO queue or disk path; its opt-in RTKit boot/reset and
read-only admin/identify probe paths are unvalidated), the
first native bring-up target is a
self-contained ESP: firmware/U-Boot reads the loader, kernel and a small UFS
root image from the ESP, and the kernel mounts that image from RAM as
`md(4)`:

| Path on ESP (FAT32) | Content |
|---|---|
| `/EFI/BOOT/BOOTAA64.EFI` | FreeBSD 15.2 `loader.efi` |
| `/boot/kernel/kernel` | FreeBSD 15.2 arm64 `GENERIC` kernel (locally built kernel, SHA-256 `402af02a…d50b3`, verified by the build script) |
| `/boot/root.img` | 32 MiB UFS2 RAM root (`makefs -t ffs -o version=2`) |
| `/boot/loader.conf` | `mdroot_load="YES"`, `mdroot_type="md_image"`, `mdroot_name="/boot/root.img"`, `vfs.root.mountfrom="ufs:/dev/md0"`, FDT console override |
| `/boot/lua/*.lua`, `/boot/defaults/loader.conf` | FreeBSD Lua loader scripts/defaults (needed because there is no root partition for the loader to read them from) |
| `/m1n1/boot.bin` | Apple variant only: m1n1 + Apple DTBs + Asahi U-Boot |

The RAM root contains `/sbin/init` (a tiny static PID 1 built from
`boot/freebsd/bringup/init.c`), the static multi-call `/rescue/rescue`
binary with a set of applet symlinks, and empty `/dev`, `/etc`, `/tmp`
directories. The init mounts `devfs` on `/dev`, attaches `/dev/console`,
prints a short identity banner (`SILICONBSD_BRINGUP_READY`) and runs
`/rescue/sh` on the console, restarting it if it exits. It handles the
FreeBSD shutdown signals used by `poweroff`/`halt`/`reboot` so test VMs
power off cleanly. It does **not** run `/etc/rc`, configure networking,
mount other filesystems, or provide SSH. The root filesystem is mounted
read-only.

Build and validate on the host and in QEMU:

```sh
cd Project
make native-image   # builds root.img + both ESP images; boots two disposable VMs
make check-boot     # host-only static check of boot.bin + both ESP images
make vm-bringup     # boots esp-qemu-virt.img under QEMU virt with acpi=off
```

`make native-image` uses the official base VM (read-only snapshot) to
compile the static init and create `root.img` with `makefs(8)`, downloads
the `/boot/lua` and `/boot/defaults` support files, then reads and
SHA-256-verifies the kernel and `loader.efi` from the build VM. It writes
`build/native-bringup/` (git-ignored) and a small tracked manifest at
`tests/logs/native-bringup-manifest.txt`. Nothing is installed to any
physical ESP or disk.

`make vm-bringup` (`scripts/vm_bringup_test.py`, T15 in
`docs/TESTING.md`) boots `esp-qemu-virt.img` under QEMU `virt` with
`-M virt,acpi=off -dtb <QEMU DTB>` and the QEMU variant of
`loader.conf` (`hw.fdt.console="/pl011@9000000"`, `kern.cfg.order="fdt"`).
`make check-boot` (`scripts/validate-boot-artifacts.py`, T17) is a host-only
static check: it emulates m1n1's payload scanner over `boot.bin` (DTB
selection for `apple,j313`, gzip U-Boot and the ARM64 Image `image_size`
assertion) and verifies each ESP's GPT CRCs, FAT32 contents and
`/boot/loader.conf` values, including that `/m1n1/boot.bin` exists only in
the Apple variant and matches the current `boot.bin`. It does not boot or
modify anything. Evidence: `tests/logs/boot-chain-static-2026-12-31.log`.

`make vm-bringup` (`scripts/vm_bringup_test.py`, T15) boots
`esp-qemu-virt.img` under QEMU `virt` with `-M virt,acpi=off -dtb <QEMU DTB>`
and the QEMU variant of `loader.conf` (`hw.fdt.console="/pl011@9000000"`,
`kern.cfg.order="fdt"`). It verifies loader `Using DTB provided by EFI`,
kernel `ofwbus0`, `md0: Preloaded image </boot/root.img>`, mounting
`/dev/md0` read-only, the static init banner and rescue shell commands; no
`acpi0` device is present. Evidence: `tests/logs/vm-bringup-15.2.log`.

What this proves and what it does not:

* **Proven in QEMU `virt`:** the ESP layout, FreeBSD loader configuration
  for a preloaded `md_image` RAM root, UFS2 root creation, static userland
  init and console shell, and the FDT-only kernel path work end to end.
* **Not proven:** anything on Apple hardware. The Apple variant
  (`esp-apple-j313.img`) only adds `/m1n1/boot.bin` and changes
  `hw.fdt.console` to `/soc/serial@235200000`; it has not been booted in a
  VM or on a Mac. The m1n1/U-Boot chain, Apple DT handoff, UART node path,
  display/`simplefb` output and firmware ESP access remain unvalidated. The
  Mac's internal SSD is not supported by FreeBSD 15.2 (no functional ANS2
  storage driver; the `apple_ans` foundation has no IO queue or disk path),
  so
  this image is a diagnostic/recovery shell, not a usable installed system
  and not an installer.

---

## 3. Planned installation for MacBook Air M1 (future, Milestone 6)

**Not implemented. Not available. Do not attempt at home yet.**

The intended design (see `docs/ARCHITECTURE.md` §7 and `docs/ROADMAP.md`
Milestone 6):

### 3.1 Prerequisites on the Mac

* macOS remains installed and bootable; SiliconBSD is an additional OS, not
  a replacement.
* Free disk space prepared by the user from macOS (for example an APFS
  container left empty or a separate external USB/Thunderbolt disk). The
  installer never resizes or erases existing partitions.
* A full backup and a verified macOS recovery path (Apple Configurator /
  DFU restore capability) before any boot-configuration change.
* Explicit user confirmation at every step that modifies the boot chain.

### 3.2 Target disk layout

| Partition | Purpose |
|---|---|
| ESP (FAT32) | `loader.efi` as `/EFI/BOOT/BOOTAA64.EFI`, loader config, boot assets (`boot.bin` = m1n1 + DTBs + U-Boot for native boot) |
| FreeBSD boot partition | Kernel and modules (`/boot/kernel`, `/boot/loader.conf`), separate from root where required |
| Swap | Optional |
| Root | ZFS (`zroot/ROOT/default`) preferred; UFS for small media |

### 3.3 Install flow (text/TTY, based on FreeBSD `bsdinstall`)

1. Boot a SiliconBSD installation image (USB/Thunderbolt disk or a
   VM-tested image) on supported Apple Silicon hardware.
2. Text installer selects **only** a pre-existing free GPT partition/disk
   chosen by the user; no automatic partitioning of the whole disk.
3. Base system installed from the SiliconBSD package set (`base.pkglist`):
   standard FreeBSD userland, `pkg`, SSH, text tools; no X11/Wayland/desktop.
4. Boot assets installed to the chosen ESP; for native Apple Silicon boot,
   the `boot.bin` payload is placed through m1n1's OS-container mechanism
   only after explicit confirmation and with a backup of the existing
   payload. Changing the Mac's boot picker/startup settings is a manual,
   documented step.
5. First boot configures hostname, root password/SSH keys and enables
   standard `rc.d` services.

### 3.4 Staged native bring-up test plan (requires approval; not scheduled)

The RAM-root artifact narrows the first physical test to a **read-only,
RAM-only** boot: no root partition or internal SSD driver is required, and
nothing is written to the internal disk by the image itself. It still
requires changing how the Mac boots (m1n1/U-Boot/ESP boot container) and
must not be attempted without all of the following:

1. **Explicit user approval** for the specific test, after reviewing the
   exact image hashes and the recovery plan (`docs/RECOVERY.md`).
2. **Recovery readiness:** full macOS backup, known-good macOS bootable
   state, and documented DFU/Apple Configurator restore steps; know how to
   restore the existing boot payload/startup setting. The protected
   partitions and approval checklist are in `docs/RECOVERY.md` §2–§4.
3. **Serial-first observation:** a way to capture output independent of the
   internal display/keyboard; options and current readiness are in
   `docs/SERIAL_CAPTURE.md` (m1n1 proxy USB virtual UART, physical debug
   UART via `macvdmtool`/Central Scrutinizer, or QEMU PL011 only as the
   VM baseline). No capture path has been exercised on hardware yet. The
   Apple image's `hw.fdt.console="/soc/serial@235200000"` follows the Asahi
   DTS serial node but has not been observed on hardware.
4. **Stages:** first capture the m1n1/U-Boot console and post-fixup DT on
   hardware; then attempt `loader.efi` → kernel → RAM-root shell with the
   verified `esp-apple-j313.img`; record the serial transcript and DT dump
   under `tests/logs/` with an `hw-` prefix. Do not write to the internal
   SSD during bring-up.

Expected limits if the boot reaches FreeBSD on M1: no ANS2/NVMe root (the
`apple_ans` foundation has no IO queue/disk path; its opt-in boot/reset and
admin/identify probe paths are unexecuted), no
Apple PCIe/DWC3/USB, no internal keyboard/trackpad, no SMC poweroff, and
`simplefb` display output is unproven. A failure to reach the serial
console is therefore an expected possible outcome, not a regression in the
QEMU-tested RAM-root path.

### 3.5 Status

| Item | Status |
|---|---|
| VM image build (test) | Tested in VM (Milestone 1 complete) |
| RAM-root ESP bring-up image + static init | Tested in VM (`make native-image`, `make vm-bringup`, T15; QEMU `virt` only) |
| Apple `j313` ESP variant with `boot.bin` | In development (host-side artifact only; not booted or installed) |
| Installable USB/external-disk image | Not implemented |
| Text installer profile | Not implemented |
| Native Apple Silicon boot chain install | Not implemented |
| Native Apple Silicon hardware support required to install/boot | Not implemented (storage, USB, display, keyboard, power) |
