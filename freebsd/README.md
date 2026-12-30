# freebsd/ — patches and version-specific glue

* `patches/<branch>/` — small, reviewable patches against upstream
  `freebsd-src` branches (`stable/15`, `releng/15.2`, later `stable/14`,
  `main`). Empty in Milestone 1: the baseline uses unmodified FreeBSD
  15.2-RELEASE source.
* `version-specific/` — adapters isolating kernel API drift between FreeBSD
  majors so drivers in `../drivers/` stay version-independent.
