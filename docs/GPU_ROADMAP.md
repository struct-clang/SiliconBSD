# SiliconBSD — GPU Roadmap (AGX)

Status: future development. Not part of SiliconBSD Base. Last reviewed
2026-12-28 against `AsahiLinux/linux` branch `asahi`
(`8488d50bbc52ada419f972adb8625a20d0d096a5`).

---

## 1. Existing implementation (what we would reuse)

### 1.1 Linux kernel driver — `drivers/gpu/drm/asahi/`

* **Language**: Rust (Linux `rust` kernel crate). 44 `.rs` files, about
  **20,580 lines**. SPDX headers: `GPL-2.0-only OR MIT` (driver itself
  declares `license: "Dual MIT/GPL"`).
* **Kconfig requirements** (`drivers/gpu/drm/asahi/Kconfig`): `RUST`,
  `DRM`, `ARM64 && ARCH_APPLE`, `MMU`, `IOMMU_SUPPORT`, `PAGE_SIZE_16KB`,
  and Rust DRM bindings: `RUST_DRM_SCHED`, `RUST_DRM_GEM_SHMEM_HELPER`,
  `RUST_DRM_GPUVM`, `RUST_APPLE_RTKIT`, plus `APPLE_PMP_REPORT`.
* **What it does**: AGX GPU driver for G13x (M1 family). Firmware
  initialisation (InitData structures, microsequences, channel/ring-buffer
  setup), GPU VM (GPUVM + MMU page tables), scheduling, object/buffer
  management, power management, debugfs, DRM ioctls for userspace.
* **Firmware**: the AGX firmware is *not* loaded from a file by this driver;
  it runs on the GPU's own microcontroller/firmware already present on the
  SoC (iBoot initialised). The driver reads `apple,firmware-version` /
  `apple,firmware-compat` from the DT and builds InitData (values derived from
  observing macOS) that it hands to the firmware through shared memory and
  ASC mailboxes. It does need the `apple,asc-mailbox` (ASC) hardware and the
  AGX power domain.
* **Hardware blocks used**: `gpu@206400000` (`apple,agx-t8103`,
  `apple,agx-g13g`), `asc`/`sgx` register regions, `agx_mbox`
  (`apple,t8103-asc-mailbox`), power domain `ps_gfx`, reserved memory regions
  (`uat_ttbs`, `uat_pagetables`, `uat_handoff`, `gpu_hw_cal_a/b`,
  `gpu_globals`), AIC interrupts.

### 1.2 Userspace — Mesa

* Mesa contains the Asahi userspace drivers (Gallium `asahi` for
  OpenGL/GLES and the "Honeykrisp" Vulkan driver). They program the GPU
  through the **AGX DRM UAPI** defined in
  `include/uapi/drm/asahi_drm.h` (SPDX `MIT`, © The Asahi Linux Contributors,
  © Collabora, © Broadcom).
* The UAPI is a DRM render-node ioctl interface (`DRM_IOCTL_ASAHI_*`), not
  Linux-specific at the ABI level, but it assumes a DRM subsystem (GEM
  handles, sync objects, VM bind, submission queues, fences, dma-buf/PRIME).

### 1.3 FreeBSD today

* **No** GPU/KMS driver for Apple Silicon. `GENERIC` arm64 has no DRM.
* `sys/compat/linuxkpi` is in base (module `linuxkpi`), and the FreeBSD ports
  `graphics/drm-kmod` provides LinuxKPI-based DRM drivers — but only for
  `amd64` (`_DRM_ARCHS=amd64` in the port Makefile; as of 2026-12 the current
  drm-612 port also restricts to amd64). There is **no arm64 DRM/KMS + LinuxKPI
  stack** packaged today.
* FreeBSD has **no in-kernel Rust support** and no Rust "kernel crate" or DRM
  Rust abstractions.

---

## 2. Requirements to run AGX on FreeBSD

| # | Requirement | Current status | Notes |
|---|---|---|---|
| R1 | DRM core (GEM, GPUVM/GPUVM-like VM, DRM scheduler, syncobj/fences, dma-buf/PRIME, file/ioctl) on FreeBSD/arm64 via LinuxKPI | Not available on arm64 (ports drm-kmod is amd64-only) | Huge prerequisite; GPUVM and Rust DRM helpers are very recent Linux DRM features, likely absent from FreeBSD's drm-kmod vintage |
| R2 | Rust in the FreeBSD kernel or a rewrite of ~20k lines of Rust driver logic | Does not exist | Forking the driver to C is a multi-year effort and must track firmware changes |
| R3 | LinuxKPI coverage for OS primitives used by Rust abstractions (workqueues, kthreads, completions, sg tables, dma-mapping, ioctl plumbing) | Partial | Rust abstractions sit on top of `kernel` crate which sits on Linux primitives not all in LinuxKPI |
| R4 | IOMMU: DART + GPU page table management (GPUVM), 16 KB page assumptions | DART bypass/disable foundation compiles/loads in VM (T25), but no DART page tables, IOMMU/busdma integration or GPUVM; FreeBSD arm64 supports 4 KB and 16 KB page kernels | AGX Kconfig requires `PAGE_SIZE_16KB`; FreeBSD `arm64` can be built with 16K pages (`options PAGE_SIZE_16000`?) — verify feasibility |
| R5 | ASC mailbox + RTKit (GPU mailbox) | Compiles; Tested in VM (module load only) | `apple_mailbox` and `apple_rtkit` core modules compile and `kldload`/`kldunload` in QEMU `virt` (T22/T23/T24/T25) but no protocol/MMIO path has run, no GPU mailbox consumer is wired (mailbox attach only powers domains on its own node; RTKit has no own PMGR handling); shared with ANS2/DCP work |
| R6 | Power domain `ps_gfx`, clocks | Compiles; Tested in VM (module load only) | `apple_pmgr` pwrstate/reset module compiles and `kldload`/`kldunload`s in QEMU `virt` (T23); `ps_gfx` node (offset `0x3f8` in `t8103-j313`) is covered by the port, but no PMGR node exists in QEMU so power transitions are unexecuted, no GPU/clock consumer is wired, and clock drivers are not implemented; not hardware-tested |
| R7 | Firmware compatibility (`apple,firmware-version`/`compat` from DT; InitData tables) | Provided by the DT from m1n1/U-Boot | No firmware blob redistribution issue for AGX itself; InitData is generated by the driver |
| R8 | Mesa userspace built for FreeBSD/arm64 (LLVMpipe fallback exists; Asahi Gallium/Honeykrisp need DRM UAPI + FreeBSD port) | Not started | Mesa Asahi code is portable C/C++/Rust? (Honeykrisp uses Rust components) — needs a FreeBSD port |
| R9 | Hardware testing on M1 | Requires a working Base system, display pipeline, user approval | DCP/display also needed for a graphical desktop |

---

## 3. Possible strategies (trade-offs)

### A. LinuxKPI + DRM + Rust-for-Linux port (closest to upstream Asahi)

* Port/complete DRM 6.x + Rust DRM abstractions and Rust kernel support to
  FreeBSD/arm64, then compile `drivers/gpu/drm/asahi` nearly unmodified.
* Pros: reuses the exact upstream driver; Mesa UAPI unchanged; keeps up with
  firmware changes.
* Cons: requires (a) a working arm64 DRM/KMS via LinuxKPI (does not exist),
  (b) an in-kernel Rust toolchain + `kernel` crate port (does not exist and is
  a massive project), (c) GPUVM/Rust DRM abstractions (brand new upstream).
  Realistically a multi-year, multi-person effort.

### B. Rewrite the AGX kernel driver in C natively on FreeBSD

* Use the Asahi driver as specification; implement AGX in C on a native
  FreeBSD DRM-like framework (or port DRM core to C/FreeBSD).
* Pros: no kernel Rust; fits FreeBSD.
* Cons: ~20k lines of intricate reverse-engineered firmware interface to
  port and maintain; firmware version churn; must reimplement scheduling and
  GPUVM. Very high effort, permanent maintenance burden.

### C. Userspace-submitted GPU (thin kernel driver)

* Explore running more of the firmware/queue management in userspace (e.g. a
  libdrm/vfio-like model: user-allocated GPU memory, a thin kernel driver for
  memory mapping, interrupts, power, and firmware boot) so the complex logic
  is portable userspace code.
* Pros: sidesteps kernel Rust and most DRM/LinuxKPI coupling; userspace could
  be derived from Mesa/Asahi work.
* Cons: upstream Asahi splits logic deliberately between kernel and
  userspace (security, scheduling, VM); a new split is research, not
  engineering reuse; firmware may assume kernel-side InitData/queue layout.
  Needs a feasibility study.

### D. Rejected options

* Running a Linux kernel/VM for GPU (violates the native FreeBSD
  requirement for Base/Desktop).
* Using AGX through macOS/macOS drivers (not native, not FreeBSD).

---

## 4. Recommendation

1. **Do not start AGX kernel work during Base development.** Prioritise
   AIC/SMP validation, storage, USB, keyboard, display TTY, SMC/power.
2. Build prerequisites that AGX shares with other drivers anyway:
   RTKit/ASC mailbox, PMGR power domains, DART, IOMMU/busdma integration,
   m1n1 DT handoff.
3. Track upstream FreeBSD DRM/LinuxKPI work on arm64 and the Rust kernel
   policy; re-evaluate strategy A vs C when (a) an arm64 DRM/KMS port exists
   or (b) a userspace-submitted GPU feasibility study is done.
4. For a future SiliconBSD Desktop, the realistic first step is Mesa's
   software rasteriser (llvmpipe) on a CPU-rendered or simplefb display, with
   AGX acceleration only after the above.
5. Document the UAPI and Mesa integration point (render node
   `/dev/dri/card0`/`renderD128` + `include/uapi/drm/asahi_drm.h`) so the
   userspace side can be planned independently.

---

## 5. Hardware testing requirements (later)

* Physical MacBook Air M1 with SiliconBSD Base installed and a working
  display/SSH.
* AGX firmware version reported by DT (`apple,firmware-version`) and kernel
  log of GPU init; GPU hang recovery tests; power/thermal measurements.
* Cross-check against Mesa's Asahi CI results (upstream) for the same
  UAPI/firmware generation.
