#!/usr/bin/env python3
"""Minimal QEMU serial-console driver for SiliconBSD VM tests.

Runs qemu-system-aarch64 with the serial port on stdio, waits for patterns,
sends command lines and captures the full console transcript to a log file.

The reader keeps a monotonic cursor (``pos``) into the receive buffer so
patterns that arrived in the same chunk as a previous match are never lost.

Usage (library):
    vm = QemuVM(disk="path.qcow2", log_path="...")
    vm.start()
    vm.read_until(b"login:", timeout=120)
    ...
    vm.stop()
"""
import os
import re
import select
import signal
import subprocess
import sys
import time

QEMU = os.environ.get("QEMU_SYSTEM_AARCH64", "qemu-system-aarch64")
EDK2 = os.environ.get(
    "EDK2_AARCH64",
    "/opt/homebrew/share/qemu/edk2-aarch64-code.fd",
)


class QemuVM:
    def __init__(
        self,
        disk,
        log_path,
        mem="4096",
        cpus=4,
        accel="hvf",
        cpu="host",
        extra_args=None,
        net_user=True,
        fwd_ssh_port=None,
        snapshot=True,
        disk_format="qcow2",
    ):
        self.disk = disk
        self.log_path = log_path
        self.mem = str(mem)
        self.cpus = str(cpus)
        self.accel = accel
        self.cpu = cpu
        self.extra_args = list(extra_args or [])
        self.net_user = net_user
        self.disk_format = disk_format
        self.fwd_ssh_port = fwd_ssh_port
        self.snapshot = snapshot
        self.proc = None
        self.buf = b""
        self.pos = 0
        self.transcript = bytearray()
        self._log = None

    def build_cmd(self):
        cmd = [QEMU]
        if self.snapshot:
            cmd.append("-snapshot")
        cmd += [
            "-M", "virt",
            "-accel", self.accel,
            "-cpu", self.cpu,
            "-smp", self.cpus,
            "-m", self.mem,
            "-bios", EDK2,
            "-drive", f"if=virtio,format={self.disk_format},file={self.disk}",
            "-display", "none",
            "-monitor", "none",
            "-serial", "stdio",
        ]
        if self.net_user:
            netdev = "user,id=n0"
            if self.fwd_ssh_port:
                netdev += f",hostfwd=tcp:127.0.0.1:{self.fwd_ssh_port}-:22"
            cmd += ["-netdev", netdev, "-device", "virtio-net-pci,netdev=n0"]
        cmd += self.extra_args
        return cmd

    def start(self):
        os.makedirs(os.path.dirname(os.path.abspath(self.log_path)), exist_ok=True)
        self._log = open(self.log_path, "wb")
        self._log.write(("$ " + " ".join(self.build_cmd()) + "\n").encode())
        self._log.flush()
        self.proc = subprocess.Popen(
            self.build_cmd(),
            stdin=subprocess.PIPE,
            stdout=subprocess.PIPE,
            stderr=subprocess.STDOUT,
            bufsize=0,
            start_new_session=True,
        )

    def _pump(self, timeout=0.2):
        """Read available output into the buffer. Returns True if bytes arrived."""
        if self.proc is None or self.proc.poll() is not None:
            return False
        r, _, _ = select.select([self.proc.stdout], [], [], timeout)
        if not r:
            return False
        try:
            data = os.read(self.proc.stdout.fileno(), 65536)
        except OSError:
            return False
        if not data:
            return False
        self.buf += data
        self.transcript += data
        if self._log:
            self._log.write(data)
            self._log.flush()
        return True

    def read_until(self, patterns, timeout=120):
        """Wait until one of patterns occurs at/after the cursor; consume it.

        patterns may be bytes or compiled regexes (or a single one of either,
        or a list of either).  Returns the matched pattern (or regex match);
        None on timeout.
        """
        if isinstance(patterns, (bytes, str, re.Pattern)):
            patterns = [patterns]
        compiled = []
        for p in patterns:
            if isinstance(p, re.Pattern):
                compiled.append(p)
            elif isinstance(p, str):
                compiled.append(re.compile(re.escape(p.encode())))
            else:
                compiled.append(re.compile(re.escape(p)))
        deadline = time.time() + timeout
        while True:
            seg = self.buf[self.pos:]
            best = None
            for rx in compiled:
                m = rx.search(seg)
                if m is not None and (best is None or m.start() < best[1].start()):
                    best = (rx, m)
            if best is not None:
                rx, m = best
                self.pos += m.end()
                if rx.pattern in (re.escape(b"login:"),):
                    return m.group(0)
                return m.group(0) if m.groups() else m.group(0)
            if time.time() >= deadline:
                return None
            if not self._pump(0.2) and self.proc.poll() is not None:
                # drain remaining buffer then final check
                seg = self.buf[self.pos:]
                for rx in compiled:
                    m = rx.search(seg)
                    if m is not None:
                        self.pos += m.end()
                        return m.group(0)
                return None

    def alive(self):
        return self.proc is not None and self.proc.poll() is None

    def send(self, data):
        if not self.alive():
            return False
        if isinstance(data, str):
            data = data.encode()
        try:
            self.proc.stdin.write(data)
            self.proc.stdin.flush()
        except (BrokenPipeError, OSError):
            return False
        return True

    def sendline(self, line):
        return self.send(line + "\n")

    def drain(self, quiet=0.3, max_time=2.0):
        """Consume any pending output (server banners, prompts) before a command."""
        t0 = time.time()
        last = time.time()
        while time.time() - t0 < max_time:
            if self._pump(quiet):
                last = time.time()
            elif time.time() - last > quiet:
                break
        self.pos = len(self.buf)

    @staticmethod
    def _at_prompt(data):
        # Only the tail can hold the prompt.  Requirements:
        #  - the data must end (ignoring trailing spaces/tabs only, NOT a
        #    newline) with '#', so a finished prompt on an earlier line is not
        #    mistaken for the current one;
        #  - tolerate NUL bytes (e.g. from a truncated/corrupted file dump) by
        #    treating them as line separators;
        #  - tolerate a prompt glued to output without a trailing newline
        #    (e.g. `tail` of a file lacking a final newline).
        tail = data[-256:].replace(b"\x00", b"\n")
        if not re.search(rb"#[ \t]*$", tail):
            return False
        last_nl = max(tail.rfind(b"\n"), tail.rfind(b"\r"))
        line = tail[last_nl + 1:]
        if re.search(rb"root@[^\r\n]*#[ \t]*$", line):
            return True
        # bare root prompt "# " at the start of a line (single-user/installer)
        return re.match(rb"^#[ \t]*$", line) is not None

    def command(self, cmd, timeout=60):
        """Run a shell command at the root prompt; return output bytes (or None).

        The echoed command line and the trailing prompt are stripped from the
        returned output.
        """
        self.drain()
        if not self.alive():
            return None
        if not self.send(cmd + "\n"):
            return None
        deadline = time.time() + timeout
        echo_nl = None
        while time.time() < deadline:
            if not self._pump(0.2) and self.proc.poll() is not None:
                # QEMU exited (crash, host sleep, external kill): drain any
                # remaining buffered output and report failure.
                while self._pump(0.01):
                    pass
                return None
            seg = self.buf[self.pos:]
            if echo_nl is None:
                nl = seg.find(b"\n")
                if nl == -1:
                    continue
                echo_nl = nl
                rest = seg[nl + 1:]
                if self._at_prompt(rest):
                    self.pos = len(self.buf)
                    return b""
                continue
            if self._at_prompt(seg):
                time.sleep(0.05)
                self._pump(0.02)
                seg = self.buf[self.pos:]
                self.pos = len(self.buf)
                out = seg[echo_nl + 1:]
                # drop trailing prompt line
                idx = out.rfind(b"\n")
                if idx != -1:
                    out = out[:idx]
                return out
        return None

    def wait_poweroff(self, timeout=120):
        deadline = time.time() + timeout
        while time.time() < deadline:
            if self.proc.poll() is not None:
                self._pump(0.05)
                return True
            self._pump(0.25)
        return False

    def poweroff(self, timeout=180):
        """Flush the guest filesystem and power off cleanly.

        Falls back to SIGTERM only if the guest does not shut down in time;
        an abrupt QEMU kill can leave the UFS root needing fsck.
        """
        if not self.alive():
            return True
        try:
            self.command("sync", timeout=60)
        except Exception:
            pass
        self.sendline("shutdown -p now")
        if self.wait_poweroff(timeout):
            return True
        return False

    def stop(self):
        if self.proc is None:
            return
        if self.proc.poll() is None:
            try:
                os.killpg(os.getpgid(self.proc.pid), signal.SIGTERM)
            except OSError:
                pass
            try:
                self.proc.wait(timeout=10)
            except subprocess.TimeoutExpired:
                try:
                    os.killpg(os.getpgid(self.proc.pid), signal.SIGKILL)
                except OSError:
                    pass
        try:
            while self._pump(0.05):
                pass
        except Exception:
            pass
        if self._log:
            self._log.close()
            self._log = None


if __name__ == "__main__":
    import argparse

    ap = argparse.ArgumentParser(description="Boot a FreeBSD arm64 QEMU VM, log in over serial, run commands.")
    ap.add_argument("--disk", required=True)
    ap.add_argument("--log", required=True)
    ap.add_argument("--password", default="root")
    ap.add_argument("--mem", default="2048")
    ap.add_argument("--cpus", default="4")
    ap.add_argument("--timeout", type=int, default=240)
    ap.add_argument("--cmd", action="append", default=[])
    ap.add_argument("--no-snapshot", action="store_true")
    ap.add_argument("--fwd-ssh", type=int, default=None)
    ap.add_argument("--extra-arg", action="append", default=[])
    ap.add_argument("--cmd-timeout", type=int, default=180)
    args = ap.parse_args()

    vm = QemuVM(
        disk=args.disk,
        log_path=args.log,
        mem=args.mem,
        cpus=args.cpus,
        snapshot=not args.no_snapshot,
        fwd_ssh_port=args.fwd_ssh,
        extra_args=args.extra_arg,
    )
    vm.start()
    rc = 0
    try:
        if not vm.read_until(b"login:", timeout=args.timeout):
            print("FAIL: no login prompt")
            rc = 1
        else:
            vm.sendline("root")
            m = vm.read_until([b"Password:", re.compile(rb"root@[^\n]*# ")], timeout=30)
            if m == b"Password:":
                vm.sendline(args.password)
                if not vm.read_until(re.compile(rb"root@[^\n]*# "), timeout=30):
                    print("FAIL: no root prompt after password")
                    rc = 1
            elif m is None:
                print("FAIL: no root prompt after login")
                rc = 1
            if rc == 0:
                for c in args.cmd:
                    print(">>>", c, flush=True)
                    out = vm.command(c, timeout=args.cmd_timeout)
                    print((out or b"<timeout>").decode("utf-8", "replace"), flush=True)
                    if out is None:
                        rc = 1
                        break
                if rc == 0:
                    vm.command("sync; poweroff", timeout=20)
                    vm.wait_poweroff(timeout=40)
    finally:
        vm.stop()
    print("OK" if rc == 0 else "FAILED")
    sys.exit(rc)
