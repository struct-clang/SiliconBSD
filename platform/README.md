# platform/ — platform definitions

Planned contents (Milestone 2+):

* `apple-silicon/` — SoC-family definitions shared across M1/M2/M3/M4
  (AIC, PMGR power domains, RTKit/SART, memory map notes).
* `m1/` — MacBook Air M1 (2020), board `j274`, `T8103` specifics.
* `device-tree/` — device-tree fragments/overlays and scripts to process
  Asahi/FreeBSD Apple DTS sources into the DTB handed to FreeBSD.
* `firmware/` — provenance manifests for firmware that is loaded from the
  machine itself (no redistributable firmware blobs are stored in Git).

Status: empty placeholder; see `docs/RESEARCH.md`, `docs/ARCHITECTURE.md`.
