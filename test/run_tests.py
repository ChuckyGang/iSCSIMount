#!/usr/bin/env python3
"""Core tests on Linux: host/iscsi-cli against test/target.py with many
parameter sets and injected faults. Every scenario also requires that the
target logged zero protocol VIOLATIONs.

    python3 test/run_tests.py [name-filter]
"""
import os
import random
import signal
import socket
import subprocess
import sys
import tempfile
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
CLI = os.path.join(ROOT, "host", "iscsi-cli")
TARGET = os.path.join(ROOT, "test", "target.py")
IQN = "iqn.2026-12.test:disk1"
TMP = tempfile.mkdtemp(prefix="isctest")


def free_port():
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    p = s.getsockname()[1]
    s.close()
    return p


class Target:
    def __init__(self, *args):
        self.port = free_port()
        self.log = open(os.path.join(TMP, f"target-{self.port}.log"), "w+")
        self.p = subprocess.Popen([sys.executable, TARGET, "--port", str(self.port), *args],
                                  stdout=subprocess.PIPE, stderr=self.log, text=True)
        assert self.p.stdout.readline().strip() == "READY"

    def stop(self):
        self.p.send_signal(signal.SIGINT)
        self.p.wait(10)
        self.log.seek(0)
        out = self.log.read()
        return out


def cli(port, *args, opts=(), timeout=120):
    cmd = [CLI, "-h", f"127.0.0.1:{port}", "-t", IQN, *opts, *args]
    r = subprocess.run(cmd, capture_output=True, text=True, timeout=timeout)
    return r.returncode, r.stdout + r.stderr


FAILS = []


def check(name, cond, detail=""):
    if not cond:
        FAILS.append(name)
        print(f"  FAIL {name}: {detail.strip()[:1500]}")


def roundtrip(t, nbytes, lba=100, opts=()):
    data = random.randbytes(nbytes)
    fin = os.path.join(TMP, "in.bin")
    fout = os.path.join(TMP, "out.bin")
    open(fin, "wb").write(data)
    rc, out = cli(t.port, "write", str(lba), fin, opts=opts)
    if rc:
        return False, "write: " + out
    rc, out = cli(t.port, "read", str(lba), str(nbytes // 512), fout, opts=opts)
    if rc:
        return False, "read: " + out
    return open(fout, "rb").read() == data, "data mismatch"


def scenario(name, targs, body):
    if len(sys.argv) > 1 and sys.argv[1] not in name:
        return
    print(f"- {name}")
    t = Target(*targs)
    try:
        body(t)
    finally:
        log = t.stop()
        check(name + " (no violations)", "VIOLATIONS 0" in log, log[-1500:])


def s_basic(t):
    rc, out = cli(t.port, "info")
    check("info", rc == 0 and "blocks=32768" in out and "block=512" in out, out)
    ok, d = roundtrip(t, 300 * 1024)
    check("roundtrip 300K", ok, d)
    ok, d = roundtrip(t, 512, lba=0)
    check("roundtrip 1 block", ok, d)
    ok, d = roundtrip(t, 1024 * 1024 + 512, lba=5000)
    check("roundtrip 1M+512", ok, d)
    rc, out = cli(t.port, "read", "32767", "2", os.path.join(TMP, "x"))
    check("read past end refused", rc != 0, out)


def s_small(t):
    ok, d = roundtrip(t, 200 * 1024)
    check("roundtrip small segments", ok, d)
    rc, out = cli(t.port, "stress", "3", opts=("-x", "65536"))
    check("stress small segments", rc == 0, out)


def s_noimm(t):
    ok, d = roundtrip(t, 100 * 1024)
    check("roundtrip no immediate data", ok, d)


def s_chap_ok(t):
    rc, out = cli(t.port, "info", opts=("-U", "amiga", "-S", "secret123456"))
    check("chap login", rc == 0, out)
    rc, out = cli(t.port, "info", opts=("-U", "amiga", "-S", "wrong"))
    check("chap wrong secret refused", rc != 0 and "authentication failed" in out, out)
    rc, out = cli(t.port, "info")
    check("chap missing reported", rc != 0 and "CHAP" in out, out)


def s_acl(t):
    rc, out = cli(t.port, "info", opts=("-i", "iqn.2026-12.nu.thegang:other"))
    check("acl refused", rc != 0 and "not allowed" in out, out)
    rc, out = cli(t.port, "info", opts=("-i", "iqn.2026-12.test:allowed"))
    check("acl allowed", rc == 0, out)


def s_notfound(t):
    rc, out = subprocess.run([CLI, "-h", f"127.0.0.1:{t.port}", "-t", "iqn.nope:x", "info"],
                             capture_output=True, text=True).returncode, ""
    check("unknown target refused", rc != 0)


def s_drops(t):
    rc, out = cli(t.port, "stress", "8", opts=("-R", "30"))
    check("stress with drops", rc == 0 and "reconnects" in out and " 0 reconnects" not in out, out)


def s_nopin(t):
    rc, out = cli(t.port, "idle", "3")
    check("idle with pings", rc == 0 and "up=1" in out, out)


def s_ua(t):
    rc, out = cli(t.port, "info")
    check("unit attention retried", rc == 0, out)


def s_window(t):
    rc, out = cli(t.port, "stress", "3")
    check("closed command window", rc == 0, out)


def s_async(t):
    rc, out = cli(t.port, "stress", "3")
    check("async logout request", rc == 0, out)


def s_readonly(t):
    rc, out = cli(t.port, "info")
    check("write protect seen", "wp=1" in out, out)
    fin = os.path.join(TMP, "ro.bin")
    open(fin, "wb").write(bytes(512))
    rc, out = cli(t.port, "write", "0", fin)
    check("write refused", rc != 0 and "DATA PROTECT" in out, out)


def s_rc16(t):
    rc, out = cli(t.port, "info")
    check("read capacity 16", rc == 0 and "blocks=32768" in out, out)


def s_nosync(t):
    ok, d = roundtrip(t, 4096)
    check("no sync cache ok", ok, d)


def s_unknown(t):
    rc, out = cli(t.port, "info")
    check("unknown key answered", rc == 0, out)


def s_4k(t):
    rc, out = cli(t.port, "info")
    check("4K blocks", rc == 0 and "block=4096" in out, out)
    data = random.randbytes(64 * 1024)
    fin = os.path.join(TMP, "4k.bin")
    fout = os.path.join(TMP, "4k.out")
    open(fin, "wb").write(data)
    rc1, o1 = cli(t.port, "write", "3", fin)
    rc2, o2 = cli(t.port, "read", "3", "16", fout)
    check("4K roundtrip", rc1 == 0 and rc2 == 0 and open(fout, "rb").read() == data, o1 + o2)


def s_discover(t):
    rc, out = subprocess.run([CLI, "discover", f"127.0.0.1:{t.port}"], capture_output=True, text=True).returncode, None
    r = subprocess.run([CLI, "discover", f"127.0.0.1:{t.port}"], capture_output=True, text=True)
    lines = r.stdout.strip().splitlines()
    check("discover", r.returncode == 0 and lines[0] == f"{IQN} 127.0.0.1:{t.port},1"
          and lines[-1].strip() == "iqn.test:no-address" and len(lines) == 2, r.stdout + r.stderr)


def s_redirect(t):
    t2 = Target()
    try:
        r = subprocess.run([CLI, "-h", f"127.0.0.1:{t.port}", "-t", IQN, "-d", "1", "info"],
                           capture_output=True, text=True)
        check("redirect followed", r.returncode == 0 and "redirected" in r.stderr, r.stdout + r.stderr)
    finally:
        log = t2.stop()
        check("redirect target clean", "VIOLATIONS 0" in log, log[-800:])


def s_delay_timeout(t):
    rc, out = cli(t.port, "info", opts=("-T", "1", "-R", "3"))
    check("command timeout gives up", rc != 0, out)


def s_conf(t):
    conf = os.path.join(TMP, "iSCSI.config")
    open(conf, "w").write(
        "# test\nINITIATOR=iqn.2026-12.test:amiga\nTIMEOUT=10\n"
        f"UNIT=0 HOST=127.0.0.1:{t.port} TARGET={IQN} LUN=0\n"
        f"UNIT=3 HOST=nas TARGET=iqn.x:y USER=u SECRET=\"two words\" RECONNECT=0 ; comment\n")
    r = subprocess.run([CLI, "conf", conf, "3"], capture_output=True, text=True)
    check("conf parse", "host=nas port=3260 target=iqn.x:y" in r.stdout and "secret=two words" in r.stdout
          and "timeout=10" in r.stdout and "reconnect=0" in r.stdout
          and "initiator=iqn.2026-12.test:amiga" in r.stdout, r.stdout + r.stderr)
    r = subprocess.run([CLI, "conf", conf, "1"], capture_output=True, text=True)
    check("conf missing unit", r.returncode != 0, r.stdout)
    r = subprocess.run([CLI, "-c", conf, "-u", "0", "info"], capture_output=True, text=True)
    check("login from conf", r.returncode == 0, r.stdout + r.stderr)
    bad = os.path.join(TMP, "bad.config")
    open(bad, "w").write("UNIT=0 HOST=x TARGET=y BOGUS=1\n")
    r = subprocess.run([CLI, "conf", bad, "0"], capture_output=True, text=True)
    check("conf bad key", r.returncode != 0 and "BOGUS" in r.stdout, r.stdout)


def main():
    if not os.path.exists(CLI):
        subprocess.check_call(["make", "-C", os.path.join(ROOT, "host")])
    random.seed(7)
    scenario("basic", [], s_basic)
    scenario("small-segments", ["--mrdsl", "512", "--max-burst", "4096", "--first-burst", "1024",
                                "--datain-max", "1000", "--status-in-datain"], s_small)
    scenario("no-immediate", ["--immediate", "No", "--max-burst", "16384"], s_noimm)
    scenario("chap", ["--chap", "amiga:secret123456"], s_chap_ok)
    scenario("acl", ["--acl", "iqn.2026-12.test:allowed"], s_acl)
    scenario("not-found", [], s_notfound)
    scenario("drops", ["--drop-every", "6"], s_drops)
    scenario("nopin", ["--nopin", "0.5"], s_nopin)
    scenario("unit-attention", ["--ua"], s_ua)
    scenario("window", ["--close-window-every", "3", "--window", "2"], s_window)
    scenario("async-logout", ["--async-logout-every", "4"], s_async)
    scenario("readonly", ["--readonly"], s_readonly)
    scenario("rc16", ["--force-rc16"], s_rc16)
    scenario("no-sync", ["--no-sync"], s_nosync)
    scenario("unknown-key", ["--propose-unknown"], s_unknown)
    scenario("block-4k", ["--block", "4096"], s_4k)
    scenario("discover", [], s_discover)
    scenario("delay-timeout", ["--delay", "2500"], s_delay_timeout)
    scenario("conf", [], s_conf)
    # redirect last: the redirecting target points at a second one
    if len(sys.argv) <= 1 or "redirect" in sys.argv[1]:
        print("- redirect")
        t2port = free_port()
        # second target must exist at the redirect address: start it first
        t2 = Target()
        t = Target("--redirect", f"127.0.0.1:{t2.port}")
        try:
            r = subprocess.run([CLI, "-h", f"127.0.0.1:{t.port}", "-t", IQN, "-d", "1", "info"],
                               capture_output=True, text=True)
            check("redirect followed", r.returncode == 0 and "redirected" in r.stderr, r.stdout + r.stderr)
        finally:
            for x in (t, t2):
                log = x.stop()
                check("redirect clean", "VIOLATIONS 0" in log, log[-800:])
    print("ALL PASS" if not FAILS else f"{len(FAILS)} FAILED: {', '.join(FAILS)}")
    sys.exit(1 if FAILS else 0)


if __name__ == "__main__":
    main()
