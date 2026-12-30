# SiliconBSD — Installation

Last updated: 2026-12-28.

## 1. Current state: there is no installable SiliconBSD release yet

SiliconBSD is at Milestone 1: the reproducible build environment and VM
baseline are being established. What exists today is:

* a build VM with **unmodified FreeBSD 15.2-RELEASE** userland and kernel
  installed from official `src.txz` plus locally built kernel/world
  (see `docs/BUILDING.md`);
* a test harness that boots FreeBSD arm64 images under QEMU/HVF.

There is **no SiliconBSD installer, no SiliconBSD installation image, and no
supported way to install SiliconBSD on a Mac's internal disk yet**. Apple
Silicon platform support (storage, USB, display, keyboard, power management)
is still in the research/design stage (`docs/HARDWARE_SUPPORT.md`).

> **Warning:** Do not attempt to replace, shrink or repartition the macOS
> container or modify the Mac's boot configuration to boot this build. The
> build is a virtual-machine baseline only. Native boot experiments will be
> documented here and will require explicit user approval plus a recovery
> plan before anything touches the physical machine.

---

## 2. Running the current build in a VM (supported today)

Prerequisites: Apple Silicon Mac, QEMU with HVF, EDK2 firmware, ~25 GB free
disk. See `docs/BUILDING.md` §2.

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

### 3.4 Status

| Item | Status |
|---|---|
| VM image build (test) | In progress (Milestone 1) |
| Installable USB/external-disk image | Not implemented |
| Text installer profile | Not implemented |
| Native Apple Silicon boot chain install | Not implemented |
| Native Apple Silicon hardware support required to install/boot | Not implemented (storage, USB, display, keyboard, power) |
