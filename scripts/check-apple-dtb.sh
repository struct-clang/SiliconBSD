#!/bin/sh
# SiliconBSD — validate an Apple Silicon DTB against FreeBSD boot requirements.
#
# Usage: ./scripts/check-apple-dtb.sh [--stage preboot|ready] [dtb]
#
# Stages:
#   preboot  (default) Asahi/U-Boot source DT before m1n1 runs.  Placeholder
#            values are expected: /memory reg, /cpus/*/cpu-release-addr and
#            /chosen/framebuffer@0 are filled in by m1n1 at boot.  Placeholder
#            findings are reported as NOTE, not errors.
#   ready    DT as it should be handed to the FreeBSD kernel (after m1n1 and
#            U-Boot fixups, before loader.efi).  Placeholders are errors and
#            the serial console / simple-framebuffer properties must be valid.
#
# This script only inspects a DTB.  It cannot prove anything about physical
# M1 hardware; "ready" means "meets the requirements read from FreeBSD 15.2
# source", not "tested".
#
# Requirements checked (FreeBSD 15.2 arm64 GENERIC + Apple drivers):
#   * root compatible describes the SoC (`apple,t8103`) and board (`apple,j313`)
#   * /aliases/serial0 and /chosen/stdout-path resolve to an enabled
#     `apple,s5l-uart` node (else FreeBSD uart_cpu_fdt_probe finds no console)
#   * /chosen has a direct child compatible with `simple-framebuffer`; in
#     `ready` it must carry non-zero reg + width/height/stride/format (the
#     set accepted by sys/dev/vt/hw/simplefb/simplefb.c)
#   * /cpus/cpu@* use `spin-table` with an 8-byte cpu-release-addr
#   * /memory has a non-zero reg in `ready`
#   * AIC (`apple,aic`), pinctrl (`apple,pinctrl`), watchdog (`apple,wdt`)
#     nodes exist and are enabled
#   * /reserved-memory children with `no-map` carry `reg` (FreeBSD
#     fdt_foreach_reserved_mem only excludes no-map regions; other memory
#     reservations rely on the EFI memory map)
#
# Requires: fdtget (libfdt tools).
set -eu

HERE=$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)
PROJECT=$(dirname "$HERE")

STAGE=preboot
DTB=
while [ $# -gt 0 ]; do
    case "$1" in
        --stage) STAGE=${2:-}; shift 2 ;;
        --stage=*) STAGE=${1#*=}; shift ;;
        -h|--help) sed -n '2,40p' "$0"; exit 0 ;;
        --*) echo "ERROR: unknown option: $1" >&2; exit 2 ;;
        *) DTB=$1; shift ;;
    esac
done

case "$STAGE" in
    preboot|ready) ;;
    *) echo "ERROR: --stage must be preboot or ready (got '$STAGE')" >&2; exit 2 ;;
esac

if [ -z "$DTB" ]; then
    DTB="$PROJECT/build/dt/t8103-j313.dtb"
fi
if [ ! -f "$DTB" ]; then
    echo "ERROR: DTB not found: $DTB" >&2
    echo "       build it first with: make dtb   (or run scripts/build-dtb.sh)" >&2
    exit 2
fi
command -v fdtget >/dev/null 2>&1 || {
    echo "ERROR: required tool 'fdtget' not found in PATH" >&2
    exit 2
}

ERRORS=0
WARNINGS=0
err() { echo "ERROR: $*"; ERRORS=$((ERRORS + 1)); }
warn() { echo "WARN:  $*"; WARNINGS=$((WARNINGS + 1)); }
note() { echo "NOTE:  $*"; }
ok() { echo "ok:    $*"; }

str() { fdtget -t s "$DTB" "$1" "$2" 2>/dev/null || true; }
hex() { fdtget -t x "$DTB" "$1" "$2" 2>/dev/null || true; }
props() { fdtget -p "$DTB" "$1" 2>/dev/null || true; }
children() { fdtget -l "$DTB" "$1" 2>/dev/null || true; }
has_prop() { props "$1" | tr ' ' '\n' | grep -qx "$2"; }
non_zero_hex() {
    # Print nothing and return 1 if every 32-bit cell is zero or empty.
    echo "$1" | awk '{ for (i = 1; i <= NF; i++) if ($i != "0" && $i != "00000000") found=1 } END { exit(found ? 0 : 1) }'
}

echo "DTB:   $DTB"
echo "stage: $STAGE"
echo "size:  $(wc -c < "$DTB" | tr -d ' ') bytes"
echo "sha256: $(shasum -a 256 "$DTB" | awk '{print $1}')"
echo

# --- board identity ---------------------------------------------------------
base=$(basename "$DTB" .dtb)
root_compat=$(str / compatible)
echo "root compatible: ${root_compat:-<missing>}"
echo "model:           $(str / model)"
case "$base" in
    t*-*)
        soc=${base%%-*}
        board=${base#*-}
        board=${board%%-*}
        for want in "apple,$soc" "apple,$board"; do
            case " $root_compat " in
                *" $want "*) ok "compatible contains $want" ;;
                *) err "root compatible does not contain $want" ;;
            esac
        done
        ;;
    *) note "cannot derive SoC/board from filename '$base'; skipping compatible check" ;;
esac

# --- serial console ---------------------------------------------------------
serial_path=
if has_prop /aliases serial0; then
    serial_path=$(str /aliases serial0)
    aname=$(basename "$serial_path")
    if children / | tr ' ' '\n' | grep -qx "$aname"; then
        err "/aliases/serial0 points to $serial_path, which does not exist"
    else
        sc=$(str "$serial_path" compatible)
        ss=$(str "$serial_path" status)
        case " $sc " in
            *" apple,s5l-uart "*) ok "serial0 -> $serial_path ($sc, status ${ss:-okay})" ;;
            *) err "serial0 -> $serial_path is not compatible with apple,s5l-uart (got '$sc')" ;;
        esac
        if [ -n "$ss" ] && [ "$ss" != "okay" ]; then
            err "serial0 node status is '$ss', FreeBSD would not probe it"
        fi
    fi
else
    err "/aliases/serial0 missing"
fi

stdout_raw=$(str /chosen stdout-path)
stdout_ref=${stdout_raw%%:*}
stdout_path=
case "$stdout_ref" in
    "") ;;
    /*) stdout_path=$stdout_ref ;;
    *) stdout_path=$(str /aliases "$stdout_ref") ;;
esac
echo "stdout-path:     ${stdout_raw:-<missing>} -> ${stdout_path:-<unresolved>}"

if [ -z "$stdout_raw" ]; then
    warn "/chosen/stdout-path missing; FreeBSD falls back to serial0, set hw.fdt.console to be explicit"
elif [ -z "$stdout_path" ]; then
    err "/chosen/stdout-path '$stdout_raw' does not resolve to a DT node"
else
    scompat=$(str "$stdout_path" compatible)
    if [ "$stdout_path" = "$serial_path" ] || [ "$stdout_ref" = "serial0" ]; then
        ok "/chosen/stdout-path resolves to serial0 ($stdout_path)"
    else
        case " $scompat " in
            *" apple,s5l-uart "*)
                if [ "$stdout_path" != "$serial_path" ]; then
                    warn "/chosen/stdout-path points to $stdout_path, not aliases/serial0 ($serial_path); verify FreeBSD picks the intended UART"
                else
                    ok "/chosen/stdout-path resolves to a serial node"
                fi
                ;;
            *)
                if [ "$STAGE" = "ready" ]; then
                    err "/chosen/stdout-path points to non-serial $stdout_path ('$scompat'); FreeBSD uart_cpu_fdt_probe would find no serial console. Restore 'serial0' or set hw.fdt.console=\"$serial_path\"."
                else
                    note "/chosen/stdout-path points to non-serial $stdout_path ('$scompat'); U-Boot ft_board_setup may rewrite it to /chosen/framebuffer when a keyboard is present. FreeBSD then needs hw.fdt.console=\"$serial_path\" or an fdt fixup."
                fi
                ;;
        esac
    fi
fi

# --- /chosen simple-framebuffer ---------------------------------------------
fb_path=
for n in $(children /chosen); do
    c=$(str "/chosen/$n" compatible)
    case " $c " in
        *" simple-framebuffer "*) fb_path="/chosen/$n"; break ;;
    esac
done
if [ -z "$fb_path" ]; then
    err "/chosen has no direct child compatible with simple-framebuffer (FreeBSD simplefb would not attach)"
else
    fb_status=$(str "$fb_path" status)
    fb_reg=$(hex "$fb_path" reg)
    fb_compat=$(str "$fb_path" compatible)
    ok "simple-framebuffer node: $fb_path ($fb_compat)"
    if [ "$STAGE" = "preboot" ]; then
        if [ "${fb_status:-okay}" != "okay" ] || ! non_zero_hex "$fb_reg" 2>/dev/null; then
            note "$fb_path is a preboot placeholder (status '${fb_status:-<none>}', reg '${fb_reg:-<none>}'); m1n1 fills reg/width/height/stride/format and removes status at boot"
        else
            note "$fb_path already has reg and status okay; still verify width/height/stride/format after m1n1"
        fi
    else
        if [ -n "$fb_status" ] && [ "$fb_status" != "okay" ]; then
            err "$fb_path status is '$fb_status'; FreeBSD simplefb ignores disabled nodes"
        fi
        if ! non_zero_hex "$fb_reg" 2>/dev/null; then
            err "$fb_path reg is zero/unset; m1n1/U-Boot did not hand over a framebuffer"
        fi
        for p in width height stride format; do
            has_prop "$fb_path" "$p" || err "$fb_path missing required FreeBSD simplefb property '$p'"
        done
        if has_prop "$fb_path" format; then
            fmt=$(str "$fb_path" format)
            case "$fmt" in
                r5g6b5|r8g8b8|a8r8g8b8|x8r8g8b8|x2r10g10b10)
                    ok "$fb_path format '$fmt' supported by FreeBSD simplefb" ;;
                *)
                    err "$fb_path format '$fmt' is not in FreeBSD simplefb_formats[]" ;;
            esac
        fi
    fi
fi

# --- CPUs / spin-table ------------------------------------------------------
cpu_count=0
cpu_placeholder=0
for n in $(children /cpus); do
    case "$n" in cpu@*) ;; *) continue ;; esac
    cpu_count=$((cpu_count + 1))
    p="/cpus/$n"
    dt=$(str "$p" device_type)
    em=$(str "$p" enable-method)
    ra=$(hex "$p" cpu-release-addr)
    [ "$dt" = "cpu" ] || err "$p device_type is '${dt:-<missing>}', expected 'cpu'"
    [ "$em" = "spin-table" ] || err "$p enable-method is '${em:-<missing>}', FreeBSD expects 'spin-table'"
    # A 64-bit cpu-release-addr prints two 32-bit cells (e.g. "0 0").
    words=$(echo "$ra" | wc -w | tr -d ' ')
    if [ "$words" -ne 2 ]; then
        err "$p cpu-release-addr has $words cells, expected 2 (64-bit)"
    elif ! non_zero_hex "$ra" 2>/dev/null; then
        cpu_placeholder=$((cpu_placeholder + 1))
        if [ "$STAGE" = "ready" ]; then
            err "$p cpu-release-addr is zero; m1n1 must fill it before handoff"
        fi
    fi
done
if [ "$cpu_count" -eq 0 ]; then
    err "no /cpus/cpu@* nodes found"
else
    if [ "$cpu_placeholder" -gt 0 ]; then
        if [ "$STAGE" = "preboot" ]; then
            note "$cpu_count CPU nodes, $cpu_placeholder with placeholder cpu-release-addr=0 (m1n1 fills at boot)"
        fi
    else
        ok "$cpu_count CPU nodes use spin-table with non-zero cpu-release-addr"
    fi
fi

# --- memory -----------------------------------------------------------------
mem_path=
for n in $(children /); do
    case "$n" in memory|memory@*) mem_path="/$n"; break ;; esac
done
if [ -z "$mem_path" ]; then
    err "no /memory node found; FreeBSD cannot determine physical memory without an EFI map"
else
    mreg=$(hex "$mem_path" reg)
    if non_zero_hex "$mreg" 2>/dev/null; then
        ok "$mem_path reg = $mreg"
    elif [ "$STAGE" = "ready" ]; then
        err "$mem_path reg is zero/unset; m1n1 must fill it before handoff"
    else
        note "$mem_path reg is a placeholder (${mreg:-<empty>}); m1n1 fills DRAM range at boot"
    fi
fi

# --- reserved-memory --------------------------------------------------------
if children / | tr ' ' '\n' | grep -qx reserved-memory; then
    for n in $(children /reserved-memory); do
        p="/reserved-memory/$n"
        if has_prop "$p" no-map; then
            r=$(hex "$p" reg)
            if ! non_zero_hex "$r" 2>/dev/null; then
                if [ "$STAGE" = "ready" ]; then
                    warn "$p has no-map with zero reg; m1n1 did not fill this reservation (FreeBSD adds an empty exclusion)"
                elif [ "$n" = "isp-heap@0" ]; then
                    note "$p is a preboot placeholder filled by m1n1 only if the ISP heap is initialized"
                else
                    note "$p has no-map with zero reg (placeholder before m1n1)"
                fi
            else
                ok "$p (no-map) reg = $r"
            fi
        fi
    done
    note "/reserved-memory: FreeBSD only excludes children with 'no-map' + reg from fdt_foreach_reserved_mem(); other reservations rely on the EFI memory map"
else
    warn "/reserved-memory missing"
fi

# --- drivers FreeBSD 15.2 GENERIC has for this SoC --------------------------
check_compat() {
    label=$1; want=$2; found=
    for n in $(children /soc); do
        c=$(str "/soc/$n" compatible)
        case " $c " in
            *" $want "*) found="/soc/$n"; break ;;
        esac
    done
    if [ -z "$found" ]; then
        err "$label: no node with compatible '$want' under /soc"
    else
        s=$(str "$found" status)
        if [ -n "$s" ] && [ "$s" != "okay" ]; then
            err "$label: $found status is '$s' (FreeBSD skips disabled nodes)"
        else
            ok "$label: $found ($want)"
        fi
    fi
}
check_compat "AIC" "apple,t8103-aic"
check_compat "pinctrl" "apple,t8103-pinctrl"
check_compat "watchdog" "apple,t8103-wdt"

echo
if [ "$ERRORS" -eq 0 ]; then
    echo "PASS ($STAGE): $WARNINGS warning(s)"
    exit 0
else
    echo "FAIL ($STAGE): $ERRORS error(s), $WARNINGS warning(s)"
    exit 1
fi
