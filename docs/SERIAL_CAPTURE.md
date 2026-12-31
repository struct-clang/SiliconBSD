# SiliconBSD — Serial Capture Plan (Apple Silicon, MacBook Air M1 / j313)

Status: **draft / not executed on hardware.** Serial capture is mandatory for
any first physical boot test because FreeBSD has no Apple display driver in
this tree yet; the internal display is not a reliable console. This document
is based on the pinned Asahi docs and m1n1 sources in `docs/UPSTREAM.md`.

---

## 1. Constraints learned from source

* Apple M1 exposes a debug UART over its USB-C DFU port (on MacBook Air, the
  rear-left port), using **1.2 V logic** and requiring vendor-specific
  USB-PD VDM commands to enable. It is not a plain USB serial port
  (`third_party/asahi-docs/docs/hw/soc/serial-debug.md`).
* m1n1 and U-Boot on Apple Silicon do **not** create a normal USB serial
  device by default. m1n1's release-mode **proxy backdoor** exposes a
  virtual UART over USB when enabled and when the host opens the device
  during boot (`docs/sw/tethered-boot.md`, `docs/sw/tethered-boot-macos-host.md`).
* Asahi U-Boot's `ft_board_setup()` rewrites `/chosen/stdout-path` to
  `/chosen/framebuffer` when not running at EL1 under the m1n1 hypervisor and
  a keyboard/framebuffer is present. That is why the Apple `loader.conf`
  sets `hw.fdt.console="/soc/serial@235200000"` (validated only in QEMU
  against a rewritten QEMU DTB; see `docs/TESTING.md` T14).
* `t8103-j313` DTS has `serial0 = &serial0` / `stdout-path = "serial0"` and
  `serial0: serial@235200000` compatible `apple,s5l-uart`, consuming
  `ps_uart0`; a second UART `serial@235208000` also exists. FreeBSD 15.2
  has an upstream `uart` FDT attachment for `apple,s5l-uart` in `GENERIC`
  (`std.apple`), but it has never run on M1 hardware.

---

## 2. Capture options (in increasing invasiveness)

### Option A — m1n1 USB proxy / virtual UART (preferred if a m1n1 stage 1 is present)

Requires an existing m1n1 stage-1 installation, and enabling the backdoor
mode (release builds): `csrutil disable` and `nvram boot-args=-v` applied to
the m1n1/Asahi volume from Startup Options/1TR, then authenticate. **These
are security/boot changes and require explicit user approval; they alter
NVRAM/SIP state for that volume.** Asahi docs describe the exact flow in
`docs/sw/tethered-boot.md`.

Host prerequisites (not yet installed or tested here):
* Python ≥ 3.9 with `pyserial`, `construct`, `serial.tool` (`pip3 install
  --user ...`), `picocom` for the terminal.
* m1n1 tools from the pinned checkout at `third_party/m1n1`:
  * `proxyclient/tools/picocom-sec.sh` opens the secondary USB device and
    breaks into proxy mode.
  * `proxyclient/tools/shell.py` tests proxy connectivity.
  * `proxyclient/tools/freebsd.py` exists upstream: it loads U-Boot, a DTB
    and optional loader/kernel into memory, rewrites U-Boot's `bootcmd` to
    `bootefi` or `nvme_boot`, calls `kboot_prepare_dt()` and boots U-Boot.
    Its comments note that FreeBSD support historically expected a modified
    loader for initrd-style kernel loading; this has **not** been validated
    against our built `loader.efi`/kernel and is a research lead, not an
    approved test path yet.
* macOS device names are typically `/dev/cu.usbmodemP_01` (primary m1n1
  proxy UART) and `/dev/cu.usbmodemP_03` (secondary/m1n1 hypervisor console)
  per `docs/sw/tethered-boot-macos-host.md`; confirm with `pyserial-ports`
  or `ls /dev/cu.*` when a device is attached.
* Linux names are `/dev/m1n1` and `/dev/m1n1-sec` (udev rules in
  `third_party/m1n1/udev/80-m1n1.rules`).

Limitations:
* Frames from m1n1/U-Boot are on the m1n1 virtual UART only while m1n1
  proxy/hypervisor controls the console; once U-Boot starts FreeBSD's
  `loader.efi`/kernel may drive the physical Apple UART instead, depending
  on console handoff. Whether U-Boot's console output and FreeBSD output can
  be captured on the same path is **unverified**.
* A USB-C cable capable of the data role is needed; Asahi docs warn that
  charge-only cables will not work.

### Option B — Physical Apple debug UART on the DFU port

The only way to capture low-level early output independently of m1n1
software is the 1.2 V debug UART over the USB-C DFU port:

* **Second Mac + `macvdmtool`** (`https://github.com/AsahiLinux/macvdmtool`,
  referenced by Asahi docs): connect both M1 Macs with a USB-C **SuperSpeed
  (USB 3)** cable on their DFU ports. Run `sudo ./macvdmtool reboot serial`.
  Host serial device is `/dev/cu.debug-console`; suggested terminal
  `sudo picocom -q --omap crlf --imap lfcrlf -b 115200 /dev/tty.debug-console`.
  Requires Xcode CLT and build of the tool. The charging cable bundled with
  the MacBook Air is **not** a SuperSpeed cable.
* **DIY Arduino/FUSB302 or Central Scrutinizer**: hardware adapters from
  `https://github.com/AsahiLinux/vdmtool` or the KiCad project
  `https://git.kernel.org/pub/scm/linux/kernel/git/maz/cs-hw.git`, with
  1.8 V UART RX/level shifting. Not present/validated in this environment.
* Baud: Apple debug console default is 115200 8N1 per the serial-debug doc.
  m1n1's own UART baud rate/setup must be confirmed from m1n1 sources at
  test time.

Limitations:
* Needs a second computer/console hardware; our current environment has not
  verified availability.
* Requires physical access and the correct SuperSpeed cable; no disk changes
  are involved in attaching the debug console, but any reboot/serial
  enablement still requires approval.

### Option C — Internal display (not a serial substitute)

`vt(4)`/`simplefb` attaches in QEMU `virt` with a synthetic
`/chosen/framebuffer@70000000` node (`tests/logs/vm-simplefb-15.2.log`), but
Apple DCP/display handoff is unimplemented in SiliconBSD. The framebuffer
topology is not known to work on the M1 MacBook Air. Do not rely on a screen
for first-boot logs; record both display behavior and serial output if a
display appears.

### Option D — QEMU PL011 baseline (already validated)

All current VM tests capture serial through `scripts/vm_serial.py` to
`tests/logs/*.log`; QEMU `virt` uses PL011 at `0x9000000` with
`hw.fdt.console="/pl011@9000000"`. That verifies the FreeBSD loader/kernel
console mechanism, not Apple UART hardware or m1n1/U-Boot.

---

## 3. Required capture procedure for an approved hardware test

1. Before changing anything, record the chosen capture option and confirm
   the host sees the expected serial device while the target is off/on
   (with user approval for any boot). Start logging to a host file under
   git-ignored `build/hw/` with timestamps; do not rely on scrollback.
2. Prepare a bounded test: record board (`MacBookAir10,1`), artifact
   SHA-256 (`boot.bin`, ESP image), serial device name, baud and start time.
3. During boot capture all output from power-on to the first stable prompt
   or timeout. Keep raw bytes (including CR/LF) and also save a normalized
   text copy; record any display output separately.
4. On failure or timeout, stop and follow `docs/RECOVERY.md` §5; do not
   retry unbounded loops.
5. Only after the event: sanitize any serial numbers/MAC addresses from
   logs before committing evidence under `tests/logs/`; update
   `docs/HARDWARE_SUPPORT.md` and `docs/TESTING.md` from actual logs only.

---

## 4. Current status

| Path | Status | Evidence |
|---|---|---|
| QEMU `virt` PL011 serial capture | Tested in VM | `tests/logs/vm-*.log`, `scripts/vm_serial.py` |
| m1n1 USB virtual UART / proxy | Not researched on hardware; upstream tools present | `third_party/asahi-docs/docs/sw/tethered-boot*.md`, `third_party/m1n1/proxyclient/tools/freebsd.py` |
| Apple physical debug UART (macvdmtool / Central Scrutinizer) | Not implemented / no hardware path selected | `third_party/asahi-docs/docs/hw/soc/serial-debug.md` |
| Internal display simplefb | Not implemented on Apple hardware; synthetic DT only in VM | `tests/logs/vm-simplefb-15.2.log` |
| Physical serial capture log | Not attempted (requires explicit approval) | — |

No serial device has been opened, no m1n1 proxy has been run against
hardware, and no NVRAM/SIP setting has been changed by SiliconBSD.
