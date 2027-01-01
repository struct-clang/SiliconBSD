# SiliconBSD — Recovery Plan (Apple Silicon, MacBook Air M1 / j313)

Status: **draft / not executed.** No physical disk, ESP, NVRAM, boot
configuration or recovery state has been read or modified. This plan is a
precondition for the first approved physical boot test (see
`docs/TESTING.md` §6 and `docs/ROADMAP.md` Milestone 2). It is based on the
pinned Asahi documentation in `third_party/asahi-docs/` and m1n1 at the
pinned revision in `docs/UPSTREAM.md`.

> Nothing in this document is a command to run now. Every step that touches
> the Mac's disk, ESP, 1TR, NVRAM or boot picker requires explicit user
> approval for the specific step, after a read-only inventory and a fresh
> backup of the existing ESP boot payload.

---

## 1. Scope and current state

* Target: MacBook Air (M1, 2020), board `j313`, SoC `T8103`
  (`MacBookAir10,1`).
* Current SiliconBSD artifacts are **host-side / QEMU-validated only**:
  * `build/boot-assets/boot.bin` (m1n1 + 51 Apple DTBs + gzip GNU-ld U-Boot;
    9,604,294 bytes, SHA-256
    `8696e451e07296772e10f21164b6d0d58d50929c34ac5e8a58949684e0512e09`),
    statically validated by `make check-boot`.
  * `build/native-bringup/esp-apple-j313.img` (RAM-root ESP with
    `/m1n1/boot.bin`, `loader.efi`, locally built FreeBSD 15.2 kernel and
    `root.img`), hash in `tests/logs/native-bringup-manifest.txt`. It has
    **not been booted in any environment** (the QEMU variant was booted).
* There is **no functional Apple ANS2 storage driver** in FreeBSD 15.2 (the
  out-of-tree `apple_ans` foundation has unvalidated opt-in RTKit boot/reset
  and read-only admin/identify probe paths but no IO queue or namespace/disk
  attachment)
  and no Apple display, keyboard, trackpad, PCIe or USB3 driver yet. A physical test can
  only target the RAM-root diagnostic image over the existing boot chain,
  and serial console capture is mandatory because the internal display is
  not expected to work (`docs/SERIAL_CAPTURE.md`).
* We do **not** yet know whether this Mac has an existing m1n1/Asahi Linux
  stage-1 installation or ESP. That read-only inventory is the first
  approval-gated action.

---

## 2. What must never be modified

From `third_party/asahi-docs/docs/sw/partitioning-cheatsheet.md` and
`docs/platform/open-os-interop.md`:

| Region | Rule |
|---|---|
| `Apple_APFS_Recovery` (last GPT partition, System Recovery container, `disk0s3` on typical layouts) | **Never delete, resize, format or write.** Deleting it breaks macOS upgrades and can require DFU restore. |
| iBoot System Container (first APFS container on the disk, containing iBoot/Preboot/macOS firmware) | Do not write or delete. |
| Existing macOS APFS containers/volumes | Do not write. Only use macOS/recoveryOS UI or `diskutil` for legitimate mount/unmount, never `Disk Utility` GUI for partitioning. |
| NVRAM variables (`boot-args`, `boot-volume`, etc.) and boot policy | Not modified by SiliconBSD. Changes (e.g. `csrutil disable`, `nvram boot-args=-v`) are separate security changes requiring explicit approval. |
| 1TR (`One True Recovery`) / `kmutil configure-boot` | Not used by this test. Stage-1 installation or security policy changes require separate explicit approval and manual user authentication. |
| Existing `m1n1/boot.bin` on any ESP | Back up before any replacement; never overwrite without a verified copy readable from macOS. |

SiliconBSD's first hardware test must not run the Asahi installer, must not
repartition internal storage, and must not touch 1TR or NVRAM.

---

## 3. Access paths for recovery on Apple Silicon

Use only after approval; all are described from the pinned sources.

1. **Normal macOS boot** — if the target still boots macOS, mount the FAT32
   ESP read-only/read-write with `diskutil list` then `diskutil mount <disk>`
   (per `docs/alt/boot-process-guide.md`), and back up or restore
   `/m1n1/boot.bin` on that ESP. This is the first recovery path for a
   broken stage-2 `boot.bin` (Asahi U-Boot doc: delete the new `boot.bin` and
   rename the backup to restore a known good state).
2. **Startup Options / Boot Picker** — power off, hold power until
   "Loading startup options..." appears; select macOS or Options. Use this
   to choose a known-good macOS volume without changing any disk data.
3. **RecoveryOS** — from Startup Options choose Options. On M1 this runs the
   paired recoveryOS for the selected OS; System Recovery fallback can be
   entered with the double-tap-and-hold power gesture described in
   `docs/sw/partitioning-cheatsheet.md` if the normal recovery fails.
4. **DFU mode (last resort)** — connect the target MacBook Air to another
   Mac with a USB-C cable. Apple Silicon machines are not brickable, but a
   broken System Recovery needs DFU via another machine:
   * Another Mac (Intel works) with Apple Configurator: see Apple's
     [revive/restore guide](https://support.apple.com/guide/apple-configurator-mac/revive-or-restore-a-mac-with-apple-silicon-apdd5f3c75ad/mac).
     Choose **Advanced → Revive** first (preserves data); **Restore** wipes
     the machine and is a last resort requiring explicit separate approval.
   * Without another Mac: `idevicerestore` (libimobiledevice) as noted in
     the Asahi partitioning cheatsheet.
   * DFU on M1: use the left/rear USB-C port (the port used for serial debug
     per `docs/hw/soc/serial-debug.md`); target display stays off in DFU.

---

## 4. Preconditions and approval checklist

Before any physical action, complete and record all of these:

- [ ] User explicitly approves the specific physical step, in writing in the
      session, with the exact artifact path and SHA-256 to test.
- [ ] Read-only inventory of the target: macOS version, `diskutil list` and
      `diskutil apfs list` output (no writes), whether an existing m1n1
      stage-1/ESP installation exists, and the existing ESP mounts. Store
      the output under git-ignored `build/hw/` (never commit serial numbers
      or user-specific disk identifiers).
- [ ] Backup of the existing ESP `/m1n1/boot.bin` (if any) and confirmation
      that the backup is readable and hash-recorded; identify how to restore
      it from macOS without SiliconBSD.
- [ ] Verified recovery host: a second Mac with Apple Configurator (or a
      tested `idevicerestore` setup) and a known-good USB-C cable, plus a
      current macOS backup/Time Machine snapshot if available. Note that
      Revive preserves data but a Restore wipes it.
- [ ] Verified serial capture path chosen and tested on non-destructive
      input (`docs/SERIAL_CAPTURE.md`); display is not assumed.
- [ ] Artifact hashes re-checked on the host (`make check-boot`) and the
      image to write identified as a **disposable** test medium or a
      backed-up ESP. Never write directly to the internal disk from this
      repository.
- [ ] Stop condition documented: if the boot screen/serial output shows the
      boot picker, macOS, or no SiliconBSD output within a bounded time,
      stop and recover via macOS/ESP backup; do not loop experiments.
- [ ] Post-test cleanup plan: restore backed-up `boot.bin`, remove test
      files from the ESP, confirm macOS boots normally; keep logs hashed.

## 5. Failure decision tree (when physical testing is later approved)

| Symptom | Likely layer | Safe response |
|---|---|---|
| Mac still boots macOS / shows boot picker, SiliconBSD not selected | Not selected / stage-2 not loaded | Do not modify disk; record whether existing m1n1/ESP is present; report. |
| Boot picker shows existing OS but selecting SiliconBSD returns to picker | m1n1 stage-2 / ESP path | Boot macOS, inspect ESP read-only, restore backed-up `m1n1/boot.bin` if changed. |
| m1n1/U-Boot output visible on serial, then stops before `loader.efi` | U-Boot / EFI / DT flow | Capture serial log, stop; no disk changes needed unless stage-2 was replaced. |
| FreeBSD loader starts, no kernel console | `hw.fdt.console` path / UART / kernel | Capture serial log; recover by restoring ESP or booting macOS; note that a wrong console path may still be alive on simplefb. |
| Kernel boots but no ANS2 root | Expected: no functional ANS2 storage driver (`apple_ans` foundation has no IO queue/disk path; opt-in RTKit boot/reset and admin/identify probe unexecuted) | Diagnostic RAM-root image only; power off after capture, no install attempted. |
| Boot loop or no boot picker | System Recovery / boot config | Try power-button Startup Options, double-tap System Recovery, then DFU Revive only after explicit approval; never DFU Restore without separate approval. |

---

## 6. What this plan does *not* claim

This document is research and planning only. It has not been exercised on
the target Mac. Recovery behavior, partition layout and macOS details must be
confirmed from a read-only inventory at approval time. Recovery plan alone
does not authorize any physical change.
