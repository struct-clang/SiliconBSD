#!/usr/bin/env python3
"""Host-side audit of the Apple SMC node in a compiled Device Tree.

This is a static DTB inspection only.  It verifies that the target board DTB
matches the assumptions baked into drivers/soc/apple_smc:

  * an enabled SMC node compatible with apple,t8103-smc / apple,smc is a
    direct simple-bus (/soc) child with two reg entries named "smc" and
    "sram" (the SRAM window must hold the 0x1000-byte RTKit shared memory
    buffer and is the only region the driver maps);
  * its single "mboxes" phandle resolves to an enabled Apple ASC mailbox
    node with #mbox-cells = <0>, supported compatible, MMIO window and all
    four named interrupts;
  * any power-domains phandle resolves to a PMGR pwrstate node with
    #power-domain-cells = <0>, and no clocks/resets are present (the driver
    does not handle them yet);
  * child cells (GPIO, reboot, hwmon, RTC) are listed: apple_smc instantiates
    them as child devices, but only apple,smc-hwmon has a child driver
    (apple_smc_hwmon).  Its sensor children are validated for a supported
    name prefix and a four-character apple,key-id string, and per-prefix
    counts are reported; GPIO/reboot/RTC are reported as unimplemented;
  * the SMC node's position relative to its mailbox sibling is reported
    because the driver has no deferred probe.

It does NOT touch hardware, execute a driver, or prove register/protocol
semantics.
"""
import argparse
import hashlib
import os
import re
import subprocess
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
DEFAULT_DTB = os.path.join(PROJECT, "build/dt/t8103-j313.dtb")
SMC_COMPAT = {"apple,t8103-smc", "apple,smc"}
MBOX_COMPAT = {"apple,t8103-asc-mailbox", "apple,asc-mailbox-v4",
               "apple,t8015-asc-mailbox", "apple,m3-mailbox-v2"}
QUOTED = re.compile(r'"([^"]*)"')
CELL = re.compile(r"0x[0-9a-fA-F]+|\b\d+\b")
SMC_SHMEM_SIZE = 0x1000


def sha256(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(65536), b""):
            h.update(chunk)
    return h.hexdigest()


def decompile(dtb):
    r = subprocess.run(["dtc", "-q", "-I", "dtb", "-O", "dts", dtb],
                       capture_output=True, text=True)
    if r.returncode != 0:
        sys.exit(f"FAIL: dtc decompile failed: {r.stderr.strip()}")
    return r.stdout


def parse_dts(dts):
    nodes = []
    stack = []
    lines = dts.splitlines()
    i = 0
    while i < len(lines):
        s = lines[i].strip()
        i += 1
        if not s or s.startswith("/dts-v1/") or s.startswith("/memreserve/"):
            continue
        if s == "/ {":
            root = {"name": "/", "path": "/", "props": {}, "parent": None,
                    "children": []}
            stack.append(root)
            nodes.append(root)
            continue
        if s == "};":
            if stack:
                stack.pop()
            continue
        if s.endswith("{"):
            name = s[:-1].strip()
            parent = stack[-1]
            path = "/" + name if parent["path"] == "/" else (
                parent["path"] + "/" + name)
            node = {"name": name, "path": path, "props": {},
                    "parent": parent, "children": []}
            parent["children"].append(node)
            stack.append(node)
            nodes.append(node)
            continue
        buf = s
        while not buf.endswith(";") and i < len(lines):
            buf += " " + lines[i].strip()
            i += 1
        if not buf.endswith(";") or not stack:
            continue
        buf = buf[:-1].strip()
        if "=" in buf:
            key, val = buf.split("=", 1)
            stack[-1]["props"][key.strip()] = val.strip()
        else:
            stack[-1]["props"][buf] = None
    return nodes


def cells(prop):
    if prop is None:
        return []
    return [int(x, 0) for x in CELL.findall(prop)]


def strings(prop):
    return QUOTED.findall(prop or "")


def cell_prop(node, name, default):
    vals = cells(node["props"].get(name))
    return vals[0] if vals else default


def reg_entries(node):
    parent = node["parent"]
    ac = cell_prop(parent, "#address-cells", 2)
    sc = cell_prop(parent, "#size-cells", 2)
    vals = cells(node["props"].get("reg"))
    out = []
    stride = ac + sc
    for off in range(0, len(vals) - stride + 1, stride):
        addr = 0
        for v in vals[off:off + ac]:
            addr = (addr << 32) | v
        size = 0
        for v in vals[off + ac:off + stride]:
            size = (size << 32) | v
        out.append((addr, size))
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--dtb", default=DEFAULT_DTB)
    args = ap.parse_args()
    if not os.path.exists(args.dtb):
        sys.exit(f"FAIL: DTB not found: {args.dtb}")

    nodes = parse_dts(decompile(args.dtb))
    phandles = {}
    for n in nodes:
        for key in ("phandle", "linux,phandle"):
            if key in n["props"]:
                vals = cells(n["props"][key])
                if vals:
                    phandles[vals[0]] = n

    smcs = [n for n in nodes
            if any(c in SMC_COMPAT for c in strings(n["props"].get("compatible")))]
    print(f"DTB: {args.dtb}")
    print(f"SHA-256: {sha256(args.dtb)}")
    print(f"nodes={len(nodes)} smc_nodes={len(smcs)}")
    if not smcs:
        sys.exit("FAIL: no Apple SMC node found")

    failures = []
    warnings = []
    enabled = []
    for n in smcs:
        status_raw = n["props"].get("status")
        status = status_raw.strip('"') if status_raw else "(none)"
        is_enabled = status_raw is None or status in ("okay", "ok")
        print(f"  {n['path']}: status={status} "
              f"compatible={strings(n['props'].get('compatible'))}")
        if is_enabled:
            enabled.append(n)
    if len(enabled) != 1:
        failures.append(f"expected exactly one enabled SMC node, found "
                        f"{len(enabled)}")
    if not enabled:
        for f in failures:
            print(f"FAIL: {f}")
        sys.exit("AUDIT_RESULT=FAIL")

    smc = enabled[0]
    props = smc["props"]
    parent = smc["parent"]
    parent_comp = strings(parent["props"].get("compatible"))
    on_simplebus = "simple-bus" in parent_comp
    regs = reg_entries(smc)
    reg_names = strings(props.get("reg-names"))
    print(f"  parent={parent['path']} simplebus={on_simplebus}")
    print(f"  reg={[(hex(a), hex(s)) for a, s in regs]} "
          f"reg-names={reg_names}")
    if not on_simplebus:
        failures.append("SMC parent is not a simple-bus node")
    if len(regs) != 2 or reg_names != ["smc", "sram"]:
        failures.append(f"SMC must have two reg entries named smc,sram "
                        f"(got regs={len(regs)} names={reg_names})")
    else:
        smc_base, smc_size = regs[0]
        sram_base, sram_size = regs[1]
        print(f"  smc_reg=0x{smc_base:x}+0x{smc_size:x} "
              f"sram=0x{sram_base:x}+0x{sram_size:x}")
        if sram_size < SMC_SHMEM_SIZE:
            failures.append(
                f"SMC SRAM region 0x{sram_size:x} smaller than "
                f"0x{SMC_SHMEM_SIZE:x} shared-memory buffer")
        if smc_size == 0:
            failures.append("SMC register window has zero size")

    if "clocks" in props or "clock-names" in props:
        failures.append("SMC node has clocks but apple_smc has no clock support")
    if "resets" in props or "reset-names" in props:
        failures.append("SMC node has resets but apple_smc does not handle them")

    for p in cells(props.get("power-domains")):
        pn = phandles.get(p)
        if pn is None:
            failures.append(f"unresolved SMC power-domain phandle 0x{p:x}")
            continue
        pcomp = strings(pn["props"].get("compatible"))
        print(f"  power-domain 0x{p:x} -> {pn['path']} {pcomp}")
        if not any("pmgr-pwrstate" in c for c in pcomp):
            failures.append(
                f"power-domain 0x{p:x} -> {pn['path']} is not a PMGR "
                "pwrstate node")
        if cell_prop(pn, "#power-domain-cells", None) != 0:
            failures.append(
                f"power-domain {pn['path']} does not have "
                "#power-domain-cells = <0>")

    mbox_cells = cells(props.get("mboxes"))
    if len(mbox_cells) != 1:
        failures.append(f"SMC must reference exactly one mailbox phandle "
                        f"(got {mbox_cells})")
    else:
        xref = mbox_cells[0]
        mbox = phandles.get(xref)
        if mbox is None:
            failures.append(f"unresolved SMC mailbox phandle 0x{xref:x}")
        else:
            mcomp = strings(mbox["props"].get("compatible"))
            mregs = reg_entries(mbox)
            mstatus_raw = mbox["props"].get("status")
            mstatus = mstatus_raw.strip('"') if mstatus_raw else "(none)"
            menabled = mstatus_raw is None or mstatus in ("okay", "ok")
            mbox_iparent = mbox["parent"]
            mbox_simplebus = "simple-bus" in strings(
                mbox_iparent["props"].get("compatible"))
            irq_names = strings(mbox["props"].get("interrupt-names"))
            print(f"  mailbox=0x{xref:x} {mbox['path']} status={mstatus} "
                  f"compatible={mcomp} #mbox-cells="
                  f"{cell_prop(mbox, '#mbox-cells', None)} "
                  f"reg={[(hex(a), hex(s)) for a, s in mregs]} "
                  f"irq-names={irq_names} parent={mbox_iparent['path']} "
                  f"simplebus={mbox_simplebus}")
            if not menabled:
                failures.append(f"SMC mailbox {mbox['path']} is disabled")
            if not any(c in MBOX_COMPAT for c in mcomp):
                failures.append(
                    f"SMC mailbox {mbox['path']} has unsupported compatible "
                    f"{mcomp}")
            if cell_prop(mbox, "#mbox-cells", None) != 0:
                failures.append(
                    f"SMC mailbox {mbox['path']} must have #mbox-cells = <0>")
            if not mregs or mregs[0][1] < 0x4000:
                failures.append(
                    f"SMC mailbox {mbox['path']} has no >= 0x4000 MMIO region")
            for need in ("send-empty", "send-not-empty", "recv-empty",
                         "recv-not-empty"):
                if need not in irq_names:
                    failures.append(
                        f"SMC mailbox {mbox['path']} missing interrupt "
                        f"name {need}")
            if not mbox_simplebus:
                failures.append(
                    f"SMC mailbox parent {mbox_iparent['path']} is not "
                    "simple-bus")
            if mbox["parent"] is smc["parent"]:
                sibs = smc["parent"]["children"]
                try:
                    smc_idx = sibs.index(smc)
                    mbox_idx = sibs.index(mbox)
                except ValueError:
                    smc_idx = mbox_idx = -1
                print(f"  dt_order smc_index={smc_idx} "
                      f"mbox_index={mbox_idx}")
                if smc_idx < mbox_idx:
                    warnings.append(
                        "SMC node precedes its mailbox sibling in DT; "
                        "FreeBSD has no deferred probe, so load "
                        "apple_mailbox before apple_smc (or attach the "
                        "mailbox first)")

    child_compat = []
    hwmon_nodes = []
    unimplemented_cells = []
    sensor_prefixes = {
        "current-": "current",
        "fan-": "fan",
        "power-": "power",
        "temperature-": "temp",
        "voltage-": "voltage",
    }
    for c in smc["children"]:
        comp = strings(c["props"].get("compatible"))
        child_compat.append((c["name"], comp))
        print(f"  child {c['path']}: compatible={comp}")
        if "apple,smc-hwmon" in comp:
            hwmon_nodes.append(c)
        else:
            unimplemented_cells.append(c["name"])
    hwmon_sensor_total = 0
    for h in hwmon_nodes:
        counts = {}
        for sensor in h["children"]:
            kind = None
            for prefix, name in sensor_prefixes.items():
                if sensor["name"].startswith(prefix):
                    kind = name
                    break
            if kind is None:
                continue
            key_prop = strings(sensor["props"].get("apple,key-id"))
            if len(key_prop) != 1 or len(key_prop[0]) != 4:
                failures.append(
                    f"hwmon sensor {sensor['path']} has invalid/missing "
                    f"apple,key-id={key_prop}")
                continue
            counts[kind] = counts.get(kind, 0) + 1
            hwmon_sensor_total += 1
        summary = " ".join(f"{k}={counts[k]}" for k in sorted(counts))
        print(f"  hwmon {h['path']}: sensors={sum(counts.values())} "
              f"{summary}")
        if sum(counts.values()) == 0:
            failures.append(
                f"hwmon node {h['path']} has no supported sensor children "
                "(apple_smc_hwmon would fail to attach)")
    if hwmon_nodes:
        print(f"  hwmon_nodes={len(hwmon_nodes)} "
              f"hwmon_sensors={hwmon_sensor_total}")
    if unimplemented_cells:
        warnings.append(
            "SMC child cells not implemented yet: " +
            ", ".join(sorted(set(unimplemented_cells))) +
            " (only apple,smc-hwmon has a child driver)")

    for w in warnings:
        print(f"WARN: {w}")
    print(f"smc_enabled=1 reg_entries={len(regs)} "
          f"reg_names={reg_names} mboxes={len(mbox_cells)}")
    if failures:
        for f in failures:
            print(f"FAIL: {f}")
        sys.exit("AUDIT_RESULT=FAIL")
    print("AUDIT_RESULT=PASS")
    print("NOTE: static DTB check only; no driver, RTKit, mailbox, SRAM, "
          "interrupt or SMC protocol path was executed.")


if __name__ == "__main__":
    main()
