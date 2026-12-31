#!/usr/bin/env python3
"""Host-side audit of Apple DART nodes in a compiled Device Tree.

This is a static DTB inspection only.  It verifies that the target board DTB
matches the assumptions baked into drivers/soc/apple_dart and documents which
DART nodes the current driver will and will not probe:

  * every DART node's compatible string is recognised or explicitly reported;
  * DARTs that are enabled and direct children of a simple-bus node
    (/soc) have a >= 0x4000 byte MMIO window, an interrupt, #iommu-cells,
    no clocks/dma-range properties that the driver ignores, and only
    0-cell PMGR power-domain phandles that resolve to PMGR pwrstate nodes;
  * DART nodes nested below non-simple-bus parents (the USB4 ACIO nodes) are
    listed as not probed by DRIVER_MODULE(apple_dart, simplebus, ...).

It does NOT touch hardware, execute a driver, or prove register semantics.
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
SUPPORTED = {
    "apple,t8103-dart",
    "apple,t8103-usb4-dart",
    "apple,t6000-dart",
    "apple,t8110-dart",
}
QUOTED = re.compile(r'"([^"]*)"')
CELL = re.compile(r"0x[0-9a-fA-F]+|\b\d+\b")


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
    """Return list of node dicts with paths, parents and raw properties."""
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
            root = {"name": "/", "path": "/", "props": {}, "parent": None}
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
            node = {"name": name, "path": path, "props": {}, "parent": parent}
            stack.append(node)
            nodes.append(node)
            continue
        # Property; dtc emits one line normally, join continuation lines.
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


def reg_sizes(node):
    """Decode reg entries using the parent's address/size cell counts."""
    parent = node["parent"]
    ac = cell_prop(parent, "#address-cells", 2) if parent else 2
    sc = cell_prop(parent, "#size-cells", 1) if parent else 2
    vals = cells(node["props"].get("reg"))
    out = []
    stride = ac + sc
    for off in range(0, len(vals) - stride + 1, stride):
        size = 0
        for v in vals[off + ac:off + stride]:
            size = (size << 32) | v
        out.append(size)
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

    darts = []
    for n in nodes:
        comp = strings(n["props"].get("compatible"))
        if any("dart" in c and c.startswith("apple,") for c in comp):
            darts.append(n)

    print(f"DTB: {args.dtb}")
    print(f"SHA-256: {sha256(args.dtb)}")
    print(f"nodes={len(nodes)} dart_nodes={len(darts)}")
    if not darts:
        sys.exit("FAIL: no Apple DART nodes found")

    failures = []
    enabled_simplebus = 0
    enabled_nested = 0
    pmgr_deps = set()
    for n in darts:
        props = n["props"]
        comp = strings(props.get("compatible"))
        supported = [c for c in comp if c in SUPPORTED]
        status_raw = props.get("status")
        status = status_raw.strip('"') if status_raw else "(none)"
        # Match ofw_bus_status_okay(): absent status is enabled.
        enabled = status_raw is None or status in ("okay", "ok")
        parent = n["parent"]
        parent_comp = strings(parent["props"].get("compatible"))
        on_simplebus = "simple-bus" in parent_comp
        sizes = reg_sizes(n)
        iommu_cells = cell_prop(n, "#iommu-cells", None)
        pd = cells(props.get("power-domains"))
        pdnodes = [phandles.get(p) for p in pd]
        print(f"  {n['path']}: status={status} compatible={comp} "
              f"reg_size={[hex(s) for s in sizes]} "
              f"#iommu-cells={iommu_cells} irq={'interrupts' in props} "
              f"parent={parent['path']} simplebus={on_simplebus} "
              f"power_domains={[hex(p) for p in pd]}")

        if enabled and on_simplebus:
            enabled_simplebus += 1
            if not supported:
                failures.append(
                    f"{n['path']}: enabled simplebus DART has no supported "
                    f"compatible ({comp})")
            if not sizes or any(s < 0x4000 for s in sizes):
                failures.append(
                    f"{n['path']}: MMIO region smaller than 0x4000: {sizes}")
            if "interrupts" not in props:
                failures.append(f"{n['path']}: missing interrupts property")
            if iommu_cells is None:
                failures.append(f"{n['path']}: missing #iommu-cells")
            if "clocks" in props or "clock-names" in props:
                failures.append(
                    f"{n['path']}: clocks present but apple_dart has no "
                    "clock support")
            if "apple,dma-range" in props:
                failures.append(
                    f"{n['path']}: apple,dma-range present but apple_dart "
                    "does not parse it")
            for p, pn in zip(pd, pdnodes):
                if pn is None:
                    failures.append(
                        f"{n['path']}: unresolved power-domain phandle "
                        f"0x{p:x}")
                    continue
                pmgr_deps.add(pn["path"])
                pcomp = strings(pn["props"].get("compatible"))
                if not any("pmgr-pwrstate" in c for c in pcomp):
                    failures.append(
                        f"{n['path']}: power-domain 0x{p:x} -> {pn['path']} "
                        f"is not a PMGR pwrstate node ({pcomp})")
                pcells = cell_prop(pn, "#power-domain-cells", None)
                if pcells != 0:
                    failures.append(
                        f"{n['path']}: power-domain {pn['path']} has "
                        f"#power-domain-cells={pcells}, expected 0")
        elif enabled:
            enabled_nested += 1

    print(f"dart_enabled_simplebus={enabled_simplebus} "
          f"dart_enabled_nested_not_probed={enabled_nested} "
          f"pmgr_pwrstate_deps={len(pmgr_deps)}")
    if enabled_simplebus == 0:
        failures.append("no enabled simplebus DART nodes")
    if failures:
        for f in failures:
            print(f"FAIL: {f}")
        sys.exit("AUDIT_RESULT=FAIL")
    print("AUDIT_RESULT=PASS")
    print("NOTE: static DTB check only; no driver, MMIO, PMGR or IRQ path "
          "was executed. Nested ACIO DARTs need an ACIO/simple-bus bridge "
          "driver before apple_dart's simplebus attachment can see them.")


if __name__ == "__main__":
    main()
