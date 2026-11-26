#!/usr/bin/env python3
"""Boot a mkqnximage QEMU image (x86_64) and run commands on its console.

    scripts/qemu-run.py VMDIR [--cmd 'shell line' ...] [--save REMOTE=LOCAL ...]

Boots VMDIR/output/ifs.bin with the image's disk, waits for the QNX shell,
runs each --cmd in order and prints its output, copies each REMOTE file's
text to LOCAL, then powers the VM off. Runs QEMU with plain TCG emulation,
so it works on any host (including Apple Silicon). --arch aarch64le runs the
Pi 5's architecture on QEMU's virt board.
"""
import argparse
import os
import re
import select
import subprocess
import sys
import time

PROMPT_RE = re.compile(rb"(# |\$ )$")


class Console:
    def __init__(self, vm, cpus, log, arch="x86_64"):
        out = os.path.join(vm, "output")
        common = ["-nographic", "-serial", "mon:stdio", "-m", "1G", "-smp", str(cpus),
                  "-object", "rng-random,filename=/dev/urandom,id=rng0",
                  "-kernel", f"{out}/ifs.bin"]
        if arch == "x86_64":   # mirrors mkqnximage's qemu/runimage
            cmd = ["qemu-system-x86_64", *common, "-cpu", "max",
                   "-drive", f"file={out}/disk-qemu.vmdk,if=ide,id=drv0",
                   "-netdev", "user,id=net0", "-device", "virtio-net-pci,netdev=net0",
                   "-device", "virtio-rng-pci,rng=rng0"]
        else:
            cmd = ["qemu-system-aarch64", *common, "-machine", "virt-4.2", "-cpu", "cortex-a57",
                   "-drive", f"file={out}/disk-qemu.vmdk,if=none,id=drv0",
                   "-device", "virtio-blk-device,drive=drv0",
                   "-netdev", "user,id=net0", "-device", "virtio-net-device,netdev=net0",
                   "-device", "virtio-rng-device,rng=rng0"]
        self.log = open(log, "wb")
        self.p = subprocess.Popen(cmd, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  stderr=subprocess.STDOUT, bufsize=0)
        self.buf = b""

    def read_until(self, pred, timeout):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            if pred(self.buf):
                return True
            r, _, _ = select.select([self.p.stdout], [], [], 0.5)
            if r:
                chunk = os.read(self.p.stdout.fileno(), 65536)
                if not chunk:
                    return pred(self.buf)
                self.log.write(chunk)
                self.log.flush()
                self.buf += chunk
        return pred(self.buf)

    def send(self, line):
        self.p.stdin.write(line.encode() + b"\r")
        self.p.stdin.flush()

    def wait_shell(self, timeout):
        # Wait for the post-start line, then poke the console for a prompt.
        self.read_until(lambda b: b"Process count:" in b, timeout)
        time.sleep(2)
        for _ in range(20):
            self.buf = b""
            self.send("echo READY_$((40+2))")
            if self.read_until(lambda b: b"READY_42" in b, 5):
                return True
        return False

    def run(self, line, timeout=600):
        # Run into a file, then print it between markers, so console noise
        # (kernel or secpolgenerate messages) never mixes with the output.
        n = int(time.time() * 1000) % 100000
        start, end = f"__FB_OUT_{n}__", f"__FB_END_{n}__"
        self.buf = b""
        self.send(f"( {line} ) > /tmp/fbrun.out 2>&1; echo {start} rc=$?; cat /tmp/fbrun.out; echo {end}")
        pat = re.compile(rb"\n" + start.encode() + rb" rc=(\d+)\r?\n(.*?)\r?\n" + end.encode(), re.S)
        ok = self.read_until(lambda b: pat.search(b) is not None, timeout)
        m = pat.search(self.buf)
        if not ok or not m:
            return None, self.buf.decode(errors="replace")[-2000:] + "\n[timed out]"
        return int(m.group(1)), m.group(2).decode(errors="replace").replace("\r", "")

    def close(self):
        try:
            self.send("shutdown -b")
            self.read_until(lambda b: False, 5)
        finally:
            self.p.kill()
            self.p.wait()
            self.log.close()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("vm")
    ap.add_argument("--cmd", action="append", default=[])
    ap.add_argument("--save", action="append", default=[])
    ap.add_argument("--cpus", type=int, default=2)
    ap.add_argument("--arch", default="x86_64", choices=["x86_64", "aarch64le"])
    ap.add_argument("--boot-timeout", type=int, default=600)
    ap.add_argument("--log", default=None)
    ap.add_argument("--timeout", type=int, default=600, help="seconds allowed per --cmd")
    args = ap.parse_args()

    log = args.log or os.path.join(args.vm, "output", "console.log")
    c = Console(args.vm, args.cpus, log, args.arch)
    worst = 0
    try:
        if not c.wait_shell(args.boot_timeout):
            print("QNX shell never came up; see", log)
            return 2
        print("== QNX shell up")
        for line in args.cmd:
            print(f"$ {line}")
            rc, out = c.run(line, args.timeout)
            print(out)
            print(f"[rc={rc}]")
            if rc != 0:
                worst = 1
        for spec in args.save:
            remote, local = spec.split("=", 1)
            rc, out = c.run(f"cat {remote}")
            with open(local, "w") as f:
                f.write(out.replace("\r", "") + "\n")
            print(f"saved {remote} -> {local} (rc={rc})")
    finally:
        c.close()
    return worst


if __name__ == "__main__":
    sys.exit(main())
