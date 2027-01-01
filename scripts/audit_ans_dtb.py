#!/usr/bin/env python3
"""Host-side audit of the Apple ANS2 NVMe node in a compiled Device Tree.

This is a static DTB inspection only.  It verifies that the target board DTB
matches the assumptions baked into drivers/storage/apple_ans:

  * exactly one enabled ANS2 node is a direct simple-bus (/soc) child with
    the Apple T8103 compatible strings and two reg entries named "nvme" and
    "ans" (the nvme window must cover the 0x40000-byte T8103 NVMe block and
    the ans/coproc window must cover the 0x4000-byte ASC block);
  * it has exactly one interrupt specifier;
  * its single "mboxes" phandle resolves to an enabled Apple ASC mailbox
    node with #mbox-cells = <0>, supported compatible, >= 0x4000 MMIO and
    all four named interrupts;
  * its "apple,sart" phandle resolves to an enabled Apple SART node with a
    supported compatible and >= 0x10000 MMIO window (ANS2 uses SART, not
    DART, on its master/DMA side);
  * its "power-domains" entries resolve to PMGR pwrstate nodes with
    #power-domain-cells = <0> and its single "resets" entry resolves to a
    PMGR pwrstate with #reset-cells = <0>;
  * the DT order of the mailbox, SART and ANS2 siblings is reported because
    FreeBSD has no deferred probe (and the required module load order is
    reported).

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
ANS_COMPAT = {"apple,t8103-nvme-ans2", "apple,nvme-ans2"}
MBOX_COMPAT = {"apple,t8103-asc-mailbox", "apple,asc-mailbox-v4",
               "apple,t8015-asc-mailbox", "apple,m3-mailbox-v2"}
SART_COMPAT = {"apple,t8103-sart", "apple,t8015-sart", "apple,t6000-sart"}
QUOTED = re.compile(r'"([^"]*)"')
CELL = re.compile(r"0x[0-9a-fA-F]+|\b\d+\b")
NVME_MIN_SIZE = 0x40000
ANS_MIN_SIZE = 0x4000
SART_MIN_SIZE = 0x10000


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


def status_of(node):
    raw = node["props"].get("status")
    status = raw.strip('"') if raw else "(none)"
    enabled = raw is None or status in ("okay", "ok")
    return status, enabled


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

    ans_nodes = [n for n in nodes
                 if any(c in ANS_COMPAT for c in
                        strings(n["props"].get("compatible")))]
    print(f"DTB: {args.dtb}")
    print(f"SHA-256: {sha256(args.dtb)}")
    print(f"nodes={len(nodes)} ans2_nodes={len(ans_nodes)}")
    if not ans_nodes:
        sys.exit("FAIL: no Apple ANS2 NVMe node found")

    failures = []
    warnings = []
    enabled = []
    for n in ans_nodes:
        status, is_enabled = status_of(n)
        print(f"  {n['path']}: status={status} "
              f"compatible={strings(n['props'].get('compatible'))}")
        if is_enabled:
            enabled.append(n)
    if len(enabled) != 1:
        failures.append(f"expected exactly one enabled ANS2 node, found "
                        f"{len(enabled)}")
    if not enabled:
        for f in failures:
            print(f"FAIL: {f}")
        sys.exit("AUDIT_RESULT=FAIL")

    ans = enabled[0]
    props = ans["props"]
    parent = ans["parent"]
    parent_comp = strings(parent["props"].get("compatible"))
    on_simplebus = "simple-bus" in parent_comp
    comp = strings(props.get("compatible"))
    print(f"  parent={parent['path']} simplebus={on_simplebus}")
    if not on_simplebus:
        failures.append("ANS2 parent is not a simple-bus node")
    if "apple,t8103-nvme-ans2" not in comp:
        failures.append("ANS2 node lacks apple,t8103-nvme-ans2 compatible "
                        "required by the T8103 driver layout")
    elif "apple,nvme-ans2" not in comp:
        warnings.append("ANS2 node lacks generic apple,nvme-ans2 compatible")

    regs = reg_entries(ans)
    reg_names = strings(props.get("reg-names"))
    print(f"  reg={[(hex(a), hex(s)) for a, s in regs]} "
          f"reg-names={reg_names}")
    if len(regs) != 2 or reg_names != ["nvme", "ans"]:
        failures.append(f"ANS2 must have two reg entries named nvme,ans "
                        f"(got regs={len(regs)} names={reg_names})")
    else:
        nvme_base, nvme_size = regs[0]
        ans_base, ans_size = regs[1]
        print(f"  nvme_reg=0x{nvme_base:x}+0x{nvme_size:x} "
              f"ans_reg=0x{ans_base:x}+0x{ans_size:x}")
        if nvme_size < NVME_MIN_SIZE:
            failures.append(
                f"ANS2 NVMe window 0x{nvme_size:x} smaller than expected "
                f"T8103 0x{NVME_MIN_SIZE:x} block")
        if ans_size < ANS_MIN_SIZE:
            failures.append(
                f"ANS2 coproc window 0x{ans_size:x} smaller than expected "
                f"T8103 0x{ANS_MIN_SIZE:x} block")

    irq_parent = cells(props.get("interrupt-parent"))
    irq_cells = cells(props.get("interrupts"))
    irq_ncells = None
    if irq_parent:
        ip = phandles.get(irq_parent[0])
        if ip is not None:
            irq_ncells = cell_prop(ip, "#interrupt-cells", None)
    print(f"  interrupts={irq_cells} interrupt-parent="
          f"{[hex(x) for x in irq_parent]} ncells={irq_ncells}")
    if not irq_cells:
        failures.append("ANS2 has no interrupts property")
    elif irq_ncells is not None and len(irq_cells) != irq_ncells:
        failures.append(
            f"ANS2 must reference exactly one interrupt (got "
            f"{len(irq_cells)} cells, parent expects {irq_ncells} per specifier)")
    elif irq_ncells is None and len(irq_cells) != 3:
        warnings.append("ANS2 interrupt-parent unresolved; assuming one "
                        "3-cell AIC interrupt")

    if "clocks" in props or "clock-names" in props:
        warnings.append("ANS2 node has clocks; apple_ans has no clock support")

    # SART phandle (the ANS2 DMA allow-list remapper).
    sart_cells = cells(props.get("apple,sart"))
    if len(sart_cells) != 1:
        failures.append(f"ANS2 must reference exactly one apple,sart phandle "
                        f"(got {sart_cells})")
    else:
        xref = sart_cells[0]
        sart = phandles.get(xref)
        if sart is None:
            failures.append(f"unresolved ANS2 apple,sart phandle 0x{xref:x}")
        else:
            sstatus, senabled = status_of(sart)
            scomp = strings(sart["props"].get("compatible"))
            sregs = reg_entries(sart)
            s_simplebus = "simple-bus" in strings(
                sart["parent"]["props"].get("compatible"))
            print(f"  sart=0x{xref:x} {sart['path']} status={sstatus} "
                  f"compatible={scomp} "
                  f"reg={[(hex(a), hex(s)) for a, s in sregs]} "
                  f"parent={sart['parent']['path']} simplebus={s_simplebus}")
            if not senabled:
                failures.append(f"ANS2 SART {sart['path']} is disabled")
            if not any(c in SART_COMPAT for c in scomp):
                failures.append(
                    f"ANS2 SART {sart['path']} has unsupported compatible "
                    f"{scomp}")
            if not s_simplebus:
                failures.append(
                    f"ANS2 SART parent {sart['parent']['path']} is not "
                    "simple-bus")
            if not sregs or sregs[0][1] < SART_MIN_SIZE:
                failures.append(
                    f"ANS2 SART {sart['path']} has no >= "
                    f"0x{SART_MIN_SIZE:x} MMIO region")
            if sart["parent"] is ans["parent"]:
                sibs = ans["parent"]["children"]
                sart_idx = sibs.index(sart)
                ans_idx = sibs.index(ans)
                print(f"  dt_order sart_index={sart_idx} "
                      f"ans_index={ans_idx}")
                if sart_idx > ans_idx:
                    warnings.append(
                        "ANS2 node precedes its SART sibling in DT; "
                        "FreeBSD has no deferred probe, so load apple_sart "
                        "before apple_ans")

    # ASC mailbox phandle.
    mbox_cells = cells(props.get("mboxes"))
    if len(mbox_cells) != 1:
        failures.append(f"ANS2 must reference exactly one mailbox phandle "
                        f"(got {mbox_cells})")
    else:
        xref = mbox_cells[0]
        mbox = phandles.get(xref)
        if mbox is None:
            failures.append(f"unresolved ANS2 mailbox phandle 0x{xref:x}")
        else:
            mstatus, menabled = status_of(mbox)
            mcomp = strings(mbox["props"].get("compatible"))
            mregs = reg_entries(mbox)
            mirq_names = strings(mbox["props"].get("interrupt-names"))
            m_simplebus = "simple-bus" in strings(
                mbox["parent"]["props"].get("compatible"))
            print(f"  mailbox=0x{xref:x} {mbox['path']} status={mstatus} "
                  f"compatible={mcomp} #mbox-cells="
                  f"{cell_prop(mbox, '#mbox-cells', None)} "
                  f"reg={[(hex(a), hex(s)) for a, s in mregs]} "
                  f"irq-names={mirq_names} parent={mbox['parent']['path']} "
                  f"simplebus={m_simplebus}")
            if not menabled:
                failures.append(f"ANS2 mailbox {mbox['path']} is disabled")
            if not any(c in MBOX_COMPAT for c in mcomp):
                failures.append(
                    f"ANS2 mailbox {mbox['path']} has unsupported compatible "
                    f"{mcomp}")
            if cell_prop(mbox, "#mbox-cells", None) != 0:
                failures.append(
                    f"ANS2 mailbox {mbox['path']} must have #mbox-cells = <0>")
            if not mregs or mregs[0][1] < 0x4000:
                failures.append(
                    f"ANS2 mailbox {mbox['path']} has no >= 0x4000 MMIO "
                    "region")
            for need in ("send-empty", "send-not-empty", "recv-empty",
                         "recv-not-empty"):
                if need not in mirq_names:
                    failures.append(
                        f"ANS2 mailbox {mbox['path']} missing interrupt "
                        f"name {need}")
            if not m_simplebus:
                failures.append(
                    f"ANS2 mailbox parent {mbox['parent']['path']} is not "
                    "simple-bus")
            if mbox["parent"] is ans["parent"]:
                sibs = ans["parent"]["children"]
                mbox_idx = sibs.index(mbox)
                ans_idx = sibs.index(ans)
                print(f"  dt_order mbox_index={mbox_idx} "
                      f"ans_index={ans_idx}")
                if mbox_idx > ans_idx:
                    warnings.append(
                        "ANS2 node precedes its mailbox sibling in DT; "
                        "FreeBSD has no deferred probe, so load apple_mailbox "
                        "before apple_ans")

    # PMGR power domains (T8103: ans and apcie0, zero cells each).
    pd_cells = cells(props.get("power-domains"))
    pd_names = strings(props.get("power-domain-names"))
    print(f"  power-domains={[hex(x) for x in pd_cells]} "
          f"power-domain-names={pd_names}")
    if not pd_cells:
        failures.append("ANS2 has no power-domains property")
    if pd_names and len(pd_names) != len(pd_cells):
        failures.append(
            f"ANS2 power-domains count ({len(pd_cells)}) does not match "
            f"power-domain-names ({len(pd_names)})")
    if pd_names and set(pd_names) != {"ans", "apcie0"}:
        warnings.append(f"ANS2 power-domain-names differ from T8103 expected "
                        f"ans/apcie0: {pd_names}")
    for i, p in enumerate(pd_cells):
        pn = phandles.get(p)
        name = pd_names[i] if i < len(pd_names) else f"#{i}"
        if pn is None:
            failures.append(f"unresolved ANS2 power-domain phandle 0x{p:x}")
            continue
        pcomp = strings(pn["props"].get("compatible"))
        label = strings(pn["props"].get("label"))
        pstatus, penabled = status_of(pn)
        print(f"  power-domain {name}=0x{p:x} -> {pn['path']} "
              f"status={pstatus} label={label[0] if label else ''} "
              f"compatible={pcomp}")
        if not any("pmgr-pwrstate" in c for c in pcomp):
            failures.append(
                f"power-domain {pn['path']} is not a PMGR pwrstate node")
        if cell_prop(pn, "#power-domain-cells", None) != 0:
            failures.append(
                f"power-domain {pn['path']} does not have "
                "#power-domain-cells = <0>")
        if not penabled:
            failures.append(f"power-domain {pn['path']} is disabled")

    # PMGR reset provider (single zero-cell reset entry).
    rst_cells = cells(props.get("resets"))
    print(f"  resets={[hex(x) for x in rst_cells]}")
    if len(rst_cells) != 1:
        failures.append(f"ANS2 must reference exactly one reset (got "
                        f"{rst_cells})")
    else:
        rp = phandles.get(rst_cells[0])
        if rp is None:
            failures.append(
                f"unresolved ANS2 reset phandle 0x{rst_cells[0]:x}")
        else:
            rcomp = strings(rp["props"].get("compatible"))
            rlabel = strings(rp["props"].get("label"))
            rstatus, renabled = status_of(rp)
            print(f"  reset=0x{rst_cells[0]:x} -> {rp['path']} "
                  f"status={rstatus} label={rlabel[0] if rlabel else ''} "
                  f"compatible={rcomp} #reset-cells="
                  f"{cell_prop(rp, '#reset-cells', None)}")
            if not any("pmgr-pwrstate" in c for c in rcomp):
                failures.append(
                    f"ANS2 reset provider {rp['path']} is not a PMGR "
                    "pwrstate node")
            if cell_prop(rp, "#reset-cells", None) != 0:
                failures.append(
                    f"ANS2 reset provider {rp['path']} does not have "
                    "#reset-cells = <0>")
            if not renabled:
                failures.append(f"ANS2 reset provider {rp['path']} is disabled")

    for w in warnings:
        print(f"WARN: {w}")
    print(f"ans2_enabled=1 reg_entries={len(regs)} reg_names={reg_names} "
          f"mboxes={len(mbox_cells)} sart={len(sart_cells)} "
          f"power_domains={len(pd_cells)} resets={len(rst_cells)}")
    print("ASSUMPTIONS:")
    print("  - apple_ans initial attach only powers PMGR domains, maps "
          "nvme/ans MMIO, allocates the IRQ resource, resolves the SART "
          "phandle, mailbox and reset handle, and implements the RTKit "
          "busdma/SART shmem callbacks.")
    print("  - it does NOT call apple_rtkit_init/boot/wake/shutdown, does not "
          "assert/deassert the reset, does not write any ANS2/NVMe register "
          "and does not program queues or NVMMU/TCB state.")
    print("  - SART (not DART) is the ANS2 DMA allow-list provider; DART is "
          "not referenced by this DT node.")
    print("  - required module load order: apple_pmgr, apple_sart, "
          "apple_mailbox, apple_rtkit, then apple_ans (mailbox/SART/PMGR "
          "providers must attach before the ANS2 consumer; FreeBSD has no "
          "deferred probe).")
    if failures:
        for f in failures:
            print(f"FAIL: {f}")
        sys.exit("AUDIT_RESULT=FAIL")
    print("AUDIT_RESULT=PASS")
    print("NOTE: static DTB check only; no driver, MMIO, PMGR, SART, "
          "mailbox, RTKit, IRQ or NVMe queue path was executed.")


if __name__ == "__main__":
    main()
