# drivers/ — SiliconBSD-native Apple Silicon drivers (planned)

Nothing is implemented here yet. Planned layout by class:

| Directory | Target drivers | Milestone |
|---|---|---|
| `power/` | PMGR power domains, SMC, SPMI/PMIC, cpufreq | 3 |
| `storage/` | Apple ANS2 NVMe platform controller | 3 |
| `usb/` | DWC3 Apple glue + ATC combo PHY | 3 |
| `thunderbolt/` | USB4/Thunderbolt NHI + ACIO (blocked: no FreeBSD USB4 subsystem) | 5 |
| `display/` | DCP framebuffer / simple-framebuffer handoff | 4 |
| `input/` | Apple SPI controller, SPI-HID keyboard/trackpad bridge | 4 |
| `gpu/` | AGX GPU (future; see `docs/GPU_ROADMAP.md`) | future |

Per-driver audit, licensing and approach: `docs/DRIVER_AUDIT.md`.
