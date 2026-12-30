# kernel/ — SiliconBSD kernel configuration and glue

* `common/` — shared SiliconBSD kernel headers/sources (none yet).
* `compatibility/` — LinuxKPI / abstraction glue, only where actually needed
  (policy in `docs/ARCHITECTURE.md` §4.3).
* `configurations/` — kernel configs. FreeBSD 15.2 `GENERIC` already includes
  `std.apple` (`SOC_APPLE_T8103`) and is the Milestone 1 baseline. A dedicated
  `SILICONBSD` config will be added only when a real option differs.

SiliconBSD changes are carried as patches under `freebsd/patches/<branch>/`,
not by forking the whole kernel here.
