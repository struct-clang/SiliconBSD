# drivers/ — SiliconBSD-native Apple Silicon drivers

Native FreeBSD kernel modules for Apple Silicon, built out-of-tree against
the FreeBSD 15.2 source tree by `scripts/build_drivers_vm.py`
(`make vm-drivers`). The top-level `drivers/Makefile` builds `soc/` and
`storage/`. None of these modules are linked into `GENERIC` yet, and all
testing so far is compile + `kldload`/`kldunload` in QEMU `virt` (no Apple
hardware path has executed).

| Directory | Contents | Status |
|---|---|---|
| `soc/` | Shared SoC cores: `apple_pmgr`, `apple_sart`, `apple_mailbox`, `apple_rtkit`, `apple_dart`, `apple_smc`, `apple_smc_hwmon` | Compiles; Tested in VM (module load/unload only) |
| `storage/` | Apple ANS2 NVMe platform controller: `apple_ans` foundation (conservative attach, diagnostics, RTKit `shmem_setup`/`shmem_destroy` callbacks, pure `apple_ans_desc.h` boot/TCB/queue/NVMe command+identify helpers with a fake admin-controller model test, explicit opt-in RTKit boot/reset via `dev.apple_ans.<unit>.boot=1`, and explicit opt-in admin queue/controller init + read-only Identify Controller/Namespace probe via `dev.apple_ans.<unit>.probe=1`; neither opt-in path is triggered at attach, and no interrupt handler, IO queue or disk attachment exists) | Compiles; Tested in VM (module load/unload only; helper fake-register/controller-model unit test only; opt-in RTKit boot/reset and admin/identify probe unexecuted) |

Planned classes not implemented yet: `power/`, `usb/`, `thunderbolt/`,
`display/`, `input/`, `gpu/`.

See `docs/DRIVER_AUDIT.md` for per-subsystem auditing and licensing, and
`drivers/soc/README.md` / `drivers/storage/README.md` for module details.
