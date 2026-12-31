#!/usr/bin/env python3
"""Build unmodified FreeBSD 15.2-RELEASE (arm64) kernel + userland inside a
FreeBSD arm64 VM running on QEMU/HVF, driven over the serial console.

The VM is an official FreeBSD VM image enlarged to 40 GB.  Source is the
official src.txz for 15.2-RELEASE (verified against the release MANIFEST).

Phases (each is resumable; results/logs stay on the VM disk and are uploaded
to the host):

  source   - fetch + verify + extract src.txz into /usr/src
  kernel   - make buildkernel KERNCONF=GENERIC
  world    - make buildworld
  install  - make installworld installkernel into the VM root, reboot, verify
  export   - upload logs + artifact metadata to the host

Usage:
  freebsd_vm_build.py --disk ... --log-dir ... [--http-port 8099]
                      [--phases source,kernel,world,install,export]
"""
import argparse
import http.server
import os
import re
import socket
import socketserver
import sys
import threading
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from vm_serial import QemuVM  # noqa: E402

SRC_SHA256 = "721bdb69c0a33db4269120b7870b30a229bbc7d2831faf7fc222eca60984ad1d"
SRC_URL_PATH = "/src.txz"

HERE = os.path.dirname(os.path.abspath(__file__))
PROJECT = os.path.dirname(HERE)
DEFAULT_DISK = os.path.join(PROJECT, "build/vm/siliconbsd-build-15.2.qcow2")
DEFAULT_LOG_DIR = os.path.join(PROJECT, "tests/logs")
SRC_DIR_HOST = os.path.join(PROJECT, "build/freebsd/release-15.2")


class UploadServer(threading.Thread):
    """Tiny TCP sink: guest sends 'FILE <name>\\n' then raw bytes; saved locally."""

    def __init__(self, dest_dir, port=8097):
        super().__init__(daemon=True)
        self.dest_dir = dest_dir
        self.port = port
        self.sock = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        self.sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        self.sock.bind(("127.0.0.1", port))
        self.sock.listen(8)
        self.sock.settimeout(0.5)
        self.stop_evt = threading.Event()
        self.received = []
        os.makedirs(dest_dir, exist_ok=True)

    def run(self):
        while not self.stop_evt.is_set():
            try:
                conn, _ = self.sock.accept()
            except socket.timeout:
                continue
            except OSError:
                break
            with conn:
                data = bytearray()
                while True:
                    chunk = conn.recv(65536)
                    if not chunk:
                        break
                    data += chunk
                nl = data.find(b"\n")
                if nl == -1:
                    continue
                header = bytes(data[:nl]).decode("utf-8", "replace")
                body = bytes(data[nl + 1:])
                if header.startswith("FILE "):
                    name = os.path.basename(header[5:].strip())
                    path = os.path.join(self.dest_dir, name)
                    with open(path, "wb") as f:
                        f.write(body)
                    self.received.append((name, len(body)))
                    print(f"[upload] {name}: {len(body)} bytes", flush=True)

    def stop(self):
        self.stop_evt.set()
        try:
            self.sock.close()
        except OSError:
            pass


def start_http_server(directory, port):
    handler = lambda *a, **kw: http.server.SimpleHTTPRequestHandler(*a, directory=directory, **kw)
    httpd = socketserver.ThreadingTCPServer(("127.0.0.1", port), handler)
    httpd.daemon_threads = True
    t = threading.Thread(target=httpd.serve_forever, daemon=True)
    t.start()
    return httpd


class BuildDriver:
    def __init__(self, args):
        self.args = args
        self.vm = None
        self.uploads = UploadServer(args.log_dir, args.upload_port)
        self.log_path = os.path.join(args.log_dir, args.session_log)

    # ---- VM lifecycle -------------------------------------------------
    def login(self, boot_timeout=300):
        """Wait for a login prompt on the serial console and log in as root."""
        if not self.vm.read_until(b"login:", timeout=boot_timeout):
            self.fail("no login prompt")
        self.vm.sendline("root")
        prompt = re.compile(rb"root@[^\n]*# ")
        m = self.vm.read_until([b"Password:", prompt], timeout=30)
        if m == b"Password:":
            self.vm.sendline("root")
            if not self.vm.read_until(prompt, timeout=30):
                self.fail("login failed after password")
        elif m is None:
            self.fail("login failed: no prompt")
        print("[vm] logged in", flush=True)

    def boot_and_login(self, boot_timeout=300):
        self.vm = QemuVM(
            disk=self.args.disk,
            log_path=self.log_path,
            mem=self.args.mem,
            cpus=self.args.cpus,
            snapshot=False,
        )
        self.uploads.start()
        self.vm.start()
        self.login(boot_timeout)

    def fail(self, msg):
        tail = bytes(self.vm.transcript[-4000:]).decode("utf-8", "replace") if self.vm else ""
        print(f"[FAIL] {msg}\n--- console tail ---\n{tail}", flush=True)
        # run()'s finally block performs a clean guest poweroff.
        raise SystemExit(1)

    def sh(self, cmd, timeout=120, tag=None):
        out = self.vm.command(cmd, timeout=timeout)
        if out is None:
            self.fail(f"command timed out: {cmd}")
        text = out.decode("utf-8", "replace")
        if tag:
            print(f"[{tag}] {text.strip()}", flush=True)
        return text

    def upload(self, remote, local_name):
        """Ask guest to nc the file to the host upload listener."""
        print(f"[upload] requesting {remote} -> {local_name}", flush=True)
        self.sh(
            f"(echo 'FILE {local_name}'; cat {remote}) | nc -N 10.0.2.2 {self.args.upload_port}",
            timeout=300,
        )

    # ---- background jobs ---------------------------------------------
    @staticmethod
    def _shquote(s):
        """POSIX single-quote a string (safe for any content)."""
        return "'" + s.replace("'", "'\\''") + "'"

    def run_bg(self, name, cmd):
        """Start cmd in background in guest with stdout/stderr to /root/<name>.log
        and exit status to /root/<name>.rc."""
        log = f"/root/{name}.log"
        rc = f"/root/{name}.rc"
        self.sh(f"rm -f {log} {rc}")
        inner = f"{cmd}; echo $? > {rc}"
        launch = f"nohup sh -c {self._shquote(inner)} > {log} 2>&1 < /dev/null &"
        self.sh(launch, timeout=30)
        print(f"[bg] started {name}: {cmd}", flush=True)

    def wait_bg(self, name, poll=45, timeout=7200):
        rc = f"/root/{name}.rc"
        log = f"/root/{name}.log"
        t0 = time.time()
        last_lines = 0
        while time.time() - t0 < timeout:
            out = self.sh(f"cat {rc} 2>/dev/null || echo RUNNING", tag=None).strip()
            # Response text contains echo and prompt; find status token.
            status = None
            m = re.search(r"\b(0|[1-9][0-9]*|RUNNING)\b", out.replace("cat " + rc, ""))
            if m:
                status = m.group(1)
            lines = self.sh(f"wc -l < {log} 2>/dev/null || echo 0", tag=None)
            try:
                nlines = int(re.search(r"(\d+)", lines).group(1))
            except Exception:
                nlines = 0
            elapsed = int(time.time() - t0)
            print(f"[bg] {name}: {elapsed}s, log lines={nlines}, status={status}", flush=True)
            if status not in (None, "RUNNING"):
                return int(status)
            time.sleep(poll)
        return None

    # ---- phases -------------------------------------------------------
    def phase_source(self):
        print("== phase: source ==", flush=True)
        self.sh("df -h / | tail -1", tag="disk")
        have = self.sh("test -f /usr/src/Makefile.inc1 && test -f /usr/src/sys/conf/newvers.sh && echo PRESENT || echo MISSING")
        if "PRESENT" in have:
            print("[source] /usr/src already present", flush=True)
        else:
            # Fetch official src.txz from the host HTTP server if not already there.
            has_txz = self.sh("test -f /root/src.txz && echo YES || echo NO")
            if "YES" not in has_txz:
                self.run_bg(
                    "fetchsrc",
                    f"fetch -q -o /root/src.txz http://10.0.2.2:{self.args.http_port}{SRC_URL_PATH}",
                )
                rc = self.wait_bg("fetchsrc", poll=10, timeout=1200)
                if rc != 0:
                    self.fail(f"fetchsrc failed rc={rc}")
            sha = self.sh("sha256 -q /root/src.txz").strip().splitlines()[0].strip()
            print(f"[source] src.txz sha256 = {sha}", flush=True)
            if sha != SRC_SHA256:
                self.fail(f"src.txz checksum mismatch: {sha}")
            self.run_bg("extractsrc", "tar -xf /root/src.txz -C /")
            rc = self.wait_bg("extractsrc", poll=15, timeout=1800)
            if rc != 0:
                self.sh("tail -n 20 /root/extractsrc.log", tag="extract-tail")
                self.fail(f"extractsrc failed rc={rc}")
            self.sh("rm -f /root/src.txz")
        self.sh("ls /usr/src/Makefile.inc1 && sed -n '1,40p' /usr/src/sys/conf/newvers.sh | grep -E 'REVISION|BRANCH|REVISION_DATE' | head -5", tag="source")

    def phase_kernel(self):
        print("== phase: kernel ==", flush=True)
        self.run_bg(
            "buildkernel",
            "cd /usr/src && make -j{cpus} buildkernel KERNCONF=GENERIC".format(cpus=self.args.jobs),
        )
        rc = self.wait_bg("buildkernel", poll=30)
        print(f"[kernel] rc={rc}", flush=True)
        if rc != 0:
            self.sh("tail -n 60 /root/buildkernel.log", tag="kernel-tail")
            self.fail("buildkernel failed")

    def phase_world(self):
        print("== phase: world ==", flush=True)
        self.run_bg(
            "buildworld",
            "cd /usr/src && make -j{cpus} buildworld".format(cpus=self.args.jobs),
        )
        # buildworld includes the full LLVM/clang cross-toolchain and can take
        # several hours under HVF on a laptop; allow a generous window.
        rc = self.wait_bg("buildworld", poll=45, timeout=43200)
        print(f"[world] rc={rc}", flush=True)
        if rc != 0:
            self.sh("tail -n 60 /root/buildworld.log", tag="world-tail")
            self.fail("buildworld failed")

    def collect_facts(self):
        facts = []
        facts.append(self.sh("uname -a", tag="fact"))
        facts.append(self.sh("ls -l /usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel* 2>/dev/null | head -20", tag="fact"))
        facts.append(self.sh("sha256 /usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel /usr/obj/usr/src/arm64.aarch64/sys/GENERIC/kernel.bin 2>/dev/null", tag="fact"))
        facts.append(self.sh("du -sh /usr/obj 2>/dev/null; df -h / | tail -1", tag="fact"))
        return "".join(facts)

    def export_logs(self):
        print("== phase: export ==", flush=True)
        for name in ("buildkernel", "buildworld", "installworld", "fetchsrc"):
            exists = self.sh(f"test -f /root/{name}.log && echo YES || echo NO")
            if "YES" in exists:
                self.upload(f"/root/{name}.log", f"freebsd-15.2-{name}.log")
        facts = self.collect_facts()
        facts_path = os.path.join(self.args.log_dir, "freebsd-15.2-build-facts.txt")
        with open(facts_path, "w") as f:
            f.write(facts)
        print(f"[export] wrote {facts_path}", flush=True)

    def phase_install(self):
        """Install the locally built world+kernel into the VM root, reboot into
        the locally built kernel and record post-reboot evidence."""
        print("== phase: install ==", flush=True)
        # The official 15.2-RELEASE VM image is a pkgbase-installed system, so
        # FreeBSD's Makefile.inc1 refuses in-place installworld/installkernel
        # unless overridden.  This only runs in the disposable build VM; the
        # pkg database becomes stale and pkg(8) must not be used afterwards.
        allow = ""
        if self.args.allow_pkgbase:
            allow = " ALLOW_PKGBASE_INSTALLWORLD=yes ALLOW_PKGBASE_INSTALLKERNEL=yes"
        self.run_bg(
            "installworld",
            "cd /usr/src && make installworld installkernel KERNCONF=GENERIC" + allow,
        )
        rc = self.wait_bg("installworld", poll=20, timeout=3600)
        print(f"[install] rc={rc}", flush=True)
        if rc != 0:
            self.sh("tail -n 60 /root/installworld.log", tag="install-tail")
            self.fail("installworld failed")
        self.sh("sync")
        facts = []
        facts.append("### pre-reboot\n")
        facts.append(self.sh("sha256 /boot/kernel/kernel"))
        facts.append(self.sh("uname -v"))
        # Reboot into the newly installed kernel.  The serial console stays
        # attached to the same QEMU process, so the boot transcript is appended
        # to the same session log (the primary piece of evidence).
        self.vm.drain()
        self.vm.sendline("shutdown -r now")
        print("[install] rebooting into locally built kernel...", flush=True)
        self.login(boot_timeout=420)
        facts.append("### post-reboot\n")
        for cmd in (
            "uname -v",
            "uname -a",
            "sysctl -n hw.model; sysctl -n hw.ncpu; uname -m",
            "sha256 /boot/kernel/kernel",
            "ls -l /boot/kernel/kernel /boot/kernel/kernel.bin 2>/dev/null",
            "kldstat",
            "dmesg | head -40",
            "df -h / | tail -1",
        ):
            facts.append(self.sh(cmd, tag="fact"))
        facts_path = os.path.join(self.args.log_dir, "freebsd-15.2-installed-facts.txt")
        with open(facts_path, "w") as f:
            f.write("".join(facts))
        print(f"[install] wrote {facts_path}", flush=True)
        if "YES" in self.sh("test -f /root/installworld.log && echo YES || echo NO"):
            self.upload("/root/installworld.log", "freebsd-15.2-installworld.log")

    def run(self, phases):
        self.boot_and_login()
        try:
            if "source" in phases:
                self.phase_source()
            if "kernel" in phases:
                self.phase_kernel()
            if "world" in phases:
                self.phase_world()
            if "export" in phases:
                self.export_logs()
            if "install" in phases:
                self.phase_install()
        finally:
            if self.vm:
                # Always try a clean guest shutdown so the UFS root stays
                # consistent (an abrupt QEMU kill can require fsck).
                if not self.vm.poweroff():
                    self.vm.stop()
            self.uploads.stop()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disk", default=DEFAULT_DISK)
    ap.add_argument("--log-dir", default=DEFAULT_LOG_DIR)
    ap.add_argument("--session-log", default="vm-build-session.log")
    ap.add_argument("--mem", default="4096")
    ap.add_argument("--cpus", default="4")
    ap.add_argument("--jobs", default="4")
    ap.add_argument("--http-port", type=int, default=8099)
    ap.add_argument("--upload-port", type=int, default=8097)
    ap.add_argument("--phases", default="source,kernel,world,export")
    ap.add_argument("--allow-pkgbase", action="store_true",
                    help="pass ALLOW_PKGBASE_INSTALL{WORK,KERNEL}=yes for the "
                         "pkgbase-installed official VM image (build VM only)")
    args = ap.parse_args()

    httpd = None
    if any(p in args.phases.split(",") for p in ("source",)):
        httpd = start_http_server(SRC_DIR_HOST, args.http_port)
        print(f"[host] serving {SRC_DIR_HOST} on 127.0.0.1:{args.http_port}", flush=True)
    try:
        BuildDriver(args).run(args.phases.split(","))
    finally:
        if httpd:
            httpd.shutdown()


if __name__ == "__main__":
    main()
