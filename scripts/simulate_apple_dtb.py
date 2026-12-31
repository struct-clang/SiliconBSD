#!/usr/bin/env python3
"""Static simulation of the m1n1 + U-Boot Device Tree fixups for Apple j313.

This is a HOST-SIDE TEXT/DTB SIMULATION only.  It starts from the compiled
Asahi `t8103-j313.dtb` (preboot sources), decompiles it with `dtc`, applies
the property/name changes that m1n1's kboot and Asahi U-Boot's ft_board_setup
would make at boot, recompiles it, and validates the result with
`scripts/check-apple-dtb.sh --stage ready`.

It does NOT run m1n1 or U-Boot, does NOT prove the real m1n1/U-Boot output
matches, and does NOT touch hardware, disks, NVRAM or any boot setting.

Modelled source behaviour:
  m1n1 src/kboot.c:dt_set_memory()
    /memory reg := usable range from boot_args (phys_base, mem_size);
    no-map/disabled/unpagealigned reserved-memory children are skipped and
    valid reservations outside RAM would be added as extra regions.
    Simulated as a single region with explicit synthetic defaults (see
    --mem-base/--mem-size); the checked DTB has no additional valid region.
  m1n1 src/kboot.c:dt_set_fb()
    finds /chosen/framebuffer, sets reg = <base fb_size>, renames the node
    to framebuffer@<base>, writes width/height/stride/format, deletes status.
    Simulated with synthetic 2560x1600 x8r8g8b8 defaults (MacBook Air M1
    panel geometry; not a captured framebuffer address).
  m1n1 src/kboot.c + src/smp.c (CPU spin-table)
    cpu-release-addr := &spin_table[cpu].target in m1n1's shared table.
    Simulated with synthetic per-CPU addresses (0x10 bytes into 0x40-byte
    entries) because the real runtime addresses depend on m1n1's load
    address; values are non-zero and distinct so FreeBSD/validator checks
    have something to inspect.
  Asahi U-Boot arch/arm/mach-apple/board.c:ft_board_setup()
    When not at EL1 and a keyboard + enabled framebuffer exist and stdout
    contains "vidconsole", sets /chosen/stdout-path = "/chosen/framebuffer".
    Produces a second DTB variant with that rewrite.  The validator must
    reject its non-serial stdout-path in the `ready` stage, which is why the
    Apple ESP image sets hw.fdt.console="/soc/serial@235200000" in
    /boot/loader.conf (override validated separately in QEMU, T14).
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
DEFAULT_DTB = os.path.join(PROJECT, "build/dt/apple/t8103-j313.dtb")
DEFAULT_OUT = os.path.join(PROJECT, "build/dt/apple-sim")
CHECK = os.path.join(HERE, "check-apple-dtb.sh")
SUPPORTED_FORMATS = ("x8r8g8b8", "x2r10g10b10", "r5g6b5")


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def cells64(v):
    v &= (1 << 64) - 1
    return f"<0x{(v >> 32):x} 0x{v & 0xffffffff:x}>"


def reg64(addr, size):
    addr &= (1 << 64) - 1
    size &= (1 << 64) - 1
    return (f"<0x{(addr >> 32):x} 0x{addr & 0xffffffff:x} "
            f"0x{(size >> 32):x} 0x{size & 0xffffffff:x}>")


def find_node(dts, name_re, indent=r"\t*"):
    pat = re.compile(r"(?m)^([ \t]*)" + name_re +
                     r"\s*\{\n(.*?)^\1\};", re.S)
    return pat


def patch_prop(body, name, value):
    """Set a scalar property line in a DTS node body, preserving indent."""
    pat = re.compile(r"(?m)^([ \t]*)" + re.escape(name) +
                     r"\s*=\s*[^;]*;")
    m = pat.search(body)
    if m:
        indent = m.group(1)
        return pat.sub(lambda _m: f"{indent}{name} = {value};", body, count=1)
    # Insert after reg if present, else at top of body.
    reg = re.search(r"(?m)^([ \t]*)reg\s*=\s*[^;]*;\n", body)
    if reg:
        indent = reg.group(1)
        pos = reg.end()
        return body[:pos] + f"{indent}{name} = {value};\n" + body[pos:]
    return f"\t\t\t{name} = {value};\n" + body


def delete_prop(body, name):
    pat = re.compile(r"(?m)^[ \t]*" + re.escape(name) + r"\s*=[^;]*;\n?")
    return pat.sub("", body)


def transform_dts(dts, args, cpu_release_addr):
    # --- /memory reg (m1n1 dt_set_memory) ---------------------------------
    mem_re = find_node(dts, r"memory(?:@[0-9a-fA-F]+)?")
    m = mem_re.search(dts)
    if not m:
        sys.exit("ERROR: no /memory node in input DTS")
    if len(mem_re.findall(dts)) != 1:
        sys.exit("ERROR: expected exactly one memory node")
    body = m.group(2)
    newbody, n = re.subn(r"(?m)^([ \t]*)reg\s*=\s*[^;]*;",
                         lambda mm: f"{mm.group(1)}reg = "
                         f"{reg64(args.mem_base, args.mem_size)};",
                         body, count=1)
    if n != 1:
        sys.exit("ERROR: memory node has no reg property")
    mem_node = f"{m.group(1)}memory@800000000 {{\n{newbody}{m.group(1)}}};"
    # Preserve original node name (m1n1 only changes reg, not name).
    orig_name = dts[m.start():dts.index("{", m.start())].strip()
    mem_node = f"{m.group(1)}{orig_name} {{\n{newbody}{m.group(1)}}};"
    dts = dts[:m.start()] + mem_node + dts[m.end():]

    # --- /chosen/framebuffer (m1n1 dt_set_fb) -----------------------------
    fb_re = find_node(dts, r"framebuffer(?:@[0-9a-fA-F]+)?")
    m = fb_re.search(dts)
    if not m:
        sys.exit("ERROR: no /chosen/framebuffer node in input DTS")
    if len(fb_re.findall(dts)) != 1:
        sys.exit("ERROR: expected exactly one framebuffer node")
    body = m.group(2)
    fb_size = args.fb_stride * args.fb_height
    body, n = re.subn(r"(?m)^([ \t]*)reg\s*=\s*[^;]*;",
                      lambda mm: f"{mm.group(1)}reg = "
                      f"{reg64(args.fb_base, fb_size)};", body, count=1)
    if n != 1:
        sys.exit("ERROR: framebuffer node has no reg property")
    body = patch_prop(body, "width", f"<0x{args.fb_width:x}>")
    body = patch_prop(body, "height", f"<0x{args.fb_height:x}>")
    body = patch_prop(body, "stride", f"<0x{args.fb_stride:x}>")
    body = patch_prop(body, "format", f'"{args.fb_format}"')
    body = delete_prop(body, "status")
    # m1n1 fdt_set_name(): framebuffer@<base hex, no leading zeros>
    fb_node = (f"{m.group(1)}framebuffer@{args.fb_base:x} {{\n"
               f"{body}{m.group(1)}}};")
    dts = dts[:m.start()] + fb_node + dts[m.end():]

    # --- CPU spin-table release addresses (m1n1 kboot.c/smp.c) ------------
    cpu_re = find_node(dts, r"cpu@[0-9a-fA-F]+")
    idx = 0
    out = []
    pos = 0
    for cm in cpu_re.finditer(dts):
        out.append(dts[pos:cm.start()])
        body = cm.group(2)
        newbody, n = re.subn(
            r"(?m)^([ \t]*)cpu-release-addr\s*=\s*[^;]*;",
            lambda mm, a=cpu_release_addr(idx): f"{mm.group(1)}"
            f"cpu-release-addr = {cells64(a)};",
            body, count=1)
        if n != 1:
            sys.exit("ERROR: CPU node missing cpu-release-addr")
        out.append(f"{cm.group(1)}cpu@{cm.group(0).split('cpu@')[1].split()[0]} {{\n"
                   f"{newbody}{cm.group(1)}}};")
        idx += 1
        pos = cm.end()
    out.append(dts[pos:])
    dts = "".join(out)
    if idx != 8:
        sys.exit(f"ERROR: expected 8 CPU nodes, found {idx}")
    return dts


def compile_dts(dts_text, dts_path, dtb_path):
    with open(dts_path, "w") as f:
        f.write("/* Generated by scripts/simulate_apple_dtb.py — host simulation */\n")
        f.write(dts_text)
    r = subprocess.run(["dtc", "-q", "-I", "dts", "-O", "dtb",
                        "-o", dtb_path, dts_path],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    if r.returncode != 0:
        sys.exit(f"ERROR: dtc failed for {dtb_path}:\n{r.stdout}")


def run_check(dtb_path, log, expect_pass):
    r = subprocess.run(["sh", CHECK, "--stage", "ready", dtb_path],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                       text=True)
    print(f"--- check-apple-dtb.sh --stage ready {os.path.basename(dtb_path)} "
          f"(rc={r.returncode}, expected {'PASS' if expect_pass else 'FAIL'}) ---",
          file=log)
    print(r.stdout.rstrip(), file=log)
    passed = (r.returncode == 0)
    if passed != expect_pass:
        raise SystemExit(f"ERROR: unexpected validator result for {dtb_path}")
    return r.stdout


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--input", default=DEFAULT_DTB)
    ap.add_argument("--out-dir", default=DEFAULT_OUT)
    ap.add_argument("--log", default=None)
    # Synthetic defaults: 8 GiB MacBook Air M1 class DRAM and 2560x1600
    # panel geometry.  Addresses are illustrative, not captured from hardware.
    ap.add_argument("--mem-base", type=lambda x: int(x, 0), default=0x800000000)
    ap.add_argument("--mem-size", type=lambda x: int(x, 0), default=0x1F0000000)
    ap.add_argument("--fb-base", type=lambda x: int(x, 0), default=0x900000000)
    ap.add_argument("--fb-width", type=int, default=2560)
    ap.add_argument("--fb-height", type=int, default=1600)
    ap.add_argument("--fb-stride", type=int, default=2560 * 4)
    ap.add_argument("--fb-format", default="x8r8g8b8")
    ap.add_argument("--cpu-release-base", type=lambda x: int(x, 0),
                    default=0x9E0000000)
    args = ap.parse_args()

    if args.fb_format not in SUPPORTED_FORMATS:
        sys.exit(f"ERROR: unsupported format {args.fb_format}")
    for name, val in (("mem-base", args.mem_base), ("mem-size", args.mem_size),
                      ("fb-base", args.fb_base)):
        if val & 0xfff:
            sys.exit(f"ERROR: --{name} must be 4 KiB aligned")
    if args.fb_width * 4 > args.fb_stride:
        sys.exit("ERROR: fb stride too small for 32bpp width")

    if not os.path.exists(args.input):
        sys.exit(f"ERROR: input DTB not found: {args.input} (run make dtbs)")
    os.makedirs(args.out_dir, exist_ok=True)
    log = open(args.log, "w") if args.log else sys.stdout

    def say(msg):
        print(msg, file=log)

    try:
        say("# SiliconBSD Apple j313 DTB post-m1n1/U-Boot simulation")
        say("# scope: host-side DT transform + static validation only; "
            "no hardware, no execution of m1n1/U-Boot")
        say(f"input_dtb: {args.input}")
        say(f"input_sha256: {sha256(args.input)}")
        say(f"simulated_memory: base=0x{args.mem_base:x} size=0x{args.mem_size:x}")
        say(f"simulated_framebuffer: base=0x{args.fb_base:x} "
            f"{args.fb_width}x{args.fb_height} stride={args.fb_stride} "
            f"format={args.fb_format}")
        say(f"simulated_cpu_release_base: 0x{args.cpu_release_base:x} "
            "(per-CPU entry stride 0x40, target offset 0x10)")
        say("")

        r = subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts",
                            "-o", "/dev/stdout", args.input],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           text=True, check=True)
        dts = r.stdout

        # Variant A: post-m1n1 / pre-U-Boot-rewrite, serial console kept.
        sim_dts = transform_dts(dts, args, lambda i:
                                args.cpu_release_base + 0x40 * i + 0x10)
        a_dts = os.path.join(args.out_dir, "t8103-j313-post-m1n1.dts")
        a_dtb = os.path.join(args.out_dir, "t8103-j313-post-m1n1.dtb")
        compile_dts(sim_dts, a_dts, a_dtb)
        say(f"output_dtb: {a_dtb}")
        say(f"output_sha256: {sha256(a_dtb)}")
        say(f"output_size: {os.path.getsize(a_dtb)} bytes")
        say("")
        run_check(a_dtb, log, expect_pass=True)
        say("")

        # Variant B: U-Boot ft_board_setup() rewrite of stdout-path.
        uboot_dts = re.sub(r'(?m)^([ \t]*)stdout-path\s*=\s*"serial0";',
                           r'\1stdout-path = "/chosen/framebuffer";',
                           sim_dts, count=1)
        if uboot_dts == sim_dts:
            sys.exit("ERROR: could not find stdout-path = \"serial0\" to rewrite")
        b_dts = os.path.join(args.out_dir,
                             "t8103-j313-post-m1n1-uboot-rewrite.dts")
        b_dtb = os.path.join(args.out_dir,
                             "t8103-j313-post-m1n1-uboot-rewrite.dtb")
        compile_dts(uboot_dts, b_dts, b_dtb)
        say(f"output_dtb: {b_dtb}")
        say(f"output_sha256: {sha256(b_dtb)}")
        say(f"output_size: {os.path.getsize(b_dtb)} bytes")
        say("")
        out_b = run_check(b_dtb, log, expect_pass=False)
        say("")
        say("# static property assertions")
        for label, dtb, node, prop in (
                ("memory reg", a_dtb, "/memory@800000000", "reg"),
                ("fb reg", a_dtb, "/chosen/framebuffer@900000000", "reg"),
                ("fb width", a_dtb, "/chosen/framebuffer@900000000", "width"),
                ("fb height", a_dtb, "/chosen/framebuffer@900000000", "height"),
                ("fb stride", a_dtb, "/chosen/framebuffer@900000000", "stride"),
                ("fb format", a_dtb, "/chosen/framebuffer@900000000", "format"),
                ("cpu0 release", a_dtb, "/cpus/cpu@0", "cpu-release-addr"),
                ("cpu7 release", a_dtb, "/cpus/cpu@10103", "cpu-release-addr"),
                ("uboot stdout", b_dtb, "/chosen", "stdout-path")):
            val = subprocess.run(["fdtget", "-t",
                                  "s" if prop in ("format", "stdout-path") else "x",
                                  dtb, node, prop],
                                 stdout=subprocess.PIPE,
                                 stderr=subprocess.STDOUT, text=True)
            out = (val.stdout or "").strip()
            if val.returncode != 0:
                sys.exit(f"ERROR: fdtget failed for {label}: {out}")
            say(f"{label}: {out}")
        if "non-serial" not in out_b and "does not resolve" not in out_b:
            raise SystemExit("ERROR: U-Boot rewrite variant did not produce "
                             "the expected non-serial console finding")
        say("")
        say("RESULT: PASS (simulation only) — post-m1n1 DTB passes ready-stage "
            "requirements; U-Boot stdout-path rewrite is caught as non-serial, "
            "requiring hw.fdt.console=\"/soc/serial@235200000\" in loader.conf "
            "(override tested in QEMU T14).")
        say("NOTE: synthetic memory/framebuffer/CPU-release values; this does "
            "not prove real m1n1/U-Boot DT output and is not a hardware test.")
    finally:
        if args.log:
            log.close()


if __name__ == "__main__":
    main()
