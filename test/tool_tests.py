#!/usr/bin/env python3
"""iSCSIMount tests: the Linux build of the tool (host/iscsimount) against
test/target.py. Mounts are recorded by host/plat_host.c in a state file.

    python3 test/tool_tests.py [-k name]
"""
import os
import random
import re
import shutil
import signal
import subprocess
import sys
import tempfile
import time

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
TOOL = os.path.join(ROOT, "host", "iscsimount")
TARGET = os.path.join(HERE, "target.py")
MKRDB = os.path.join(HERE, "mkrdb.py")
PORT = 3290


class Target:
    def __init__(self, *args):
        self.p = subprocess.Popen([sys.executable, TARGET, "--port", str(PORT)] + list(args),
                                  stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
        line = self.p.stdout.readline()
        if "READY" not in line:
            raise RuntimeError("target did not start: " + line + self.p.stderr.read())

    def stop(self):
        self.p.send_signal(signal.SIGINT)
        try:
            _, err = self.p.communicate(timeout=5)
        except subprocess.TimeoutExpired:
            self.p.kill()
            _, err = self.p.communicate()
        m = re.search(r"VIOLATIONS (\d+)", err)
        if not m or m.group(1) != "0":
            raise AssertionError("target reported protocol violations:\n" + err)


class Env:
    def __init__(self, d):
        self.d = d
        self.env = dict(os.environ, ISCSI_CONF=os.path.join(d, "iSCSI.config"),
                        ISCSI_MOUNTS=os.path.join(d, "mounts.txt"))

    def run(self, *args, rc=0):
        p = subprocess.run([TOOL] + list(args), env=self.env, capture_output=True, text=True, timeout=60)
        if rc is not None and p.returncode != rc:
            raise AssertionError(f"{args}: rc {p.returncode} (wanted {rc})\n{p.stdout}{p.stderr}")
        return p.stdout

    def mounts(self):
        try:
            return open(self.env["ISCSI_MOUNTS"]).read()
        except FileNotFoundError:
            return ""

    def conf(self):
        try:
            return open(self.env["ISCSI_CONF"]).read()
        except FileNotFoundError:
            return ""

    def image(self, kind, mb=64, *extra):
        path = os.path.join(self.d, f"{kind}.img")
        subprocess.check_call([sys.executable, MKRDB, kind, path, str(mb)] + list(extra))
        return path


def expect(cond, what, out=""):
    if not cond:
        raise AssertionError(what + ("\n--- output:\n" + out if out else ""))


H = ["HOST=127.0.0.1", f"PORT={PORT}"]


def t_rdb_pfs(e):
    t = Target("--image", e.image("rdb", 64, "--pfs"), "--target", "iqn.2026-12.test:a")
    try:
        out = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}")
        expect("iqn.2026-12.test:a LUN 0: PYTGT TESTDISK, 64.0 MB" in out, "discover line", out)
        out = e.run("ADD", *H, "TARGET=iqn.2026-12.test:a")
        expect("Unit 0." in out, "first unit is 0", out)
        out = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}")
        expect("(unit 0)" in out, "discover marks configured LUN", out)
        out = e.run("MOUNT=0")
        expect("Mounted DH0:, DH1:" in out, "mount both", out)
        m = e.mounts()
        expect("0 DH0 DOS\\3 1 65 system" in m and "0 DH1 PFS\\3 66 129 rdb" in m, "mount records", m)
        out = e.run("REMOVE=0", rc=10)
        expect("unmount it first" in out, "remove refused while mounted", out)
        e.run("UNMOUNT=0")
        expect(e.mounts().strip() == "", "unmounted", e.mounts())
    finally:
        t.stop()


def t_bare_and_empty(e):
    t = Target("--image", e.image("bare", 32), "--target", "iqn.2026-12.test:bare")
    try:
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:bare")
        out = e.run("MOUNT=0")
        expect("Mounted ISC0: (whole disk, DOS\\3)" in out, "whole-disk mount", out)
    finally:
        t.stop()
    t = Target("--image", e.image("empty", 16), "--target", "iqn.2026-12.test:bare")
    try:
        e.run("UNMOUNT=0")
        out = e.run("MOUNT=0")
        expect(out.strip() == "Unit 0: no partitions yet", "blank disk: short note, no error", out)
    finally:
        t.stop()


def t_chap(e):
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.test:c", "--chap", "amiga:verysecret12")
    try:
        out = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}", rc=10)
        expect("CHAP" in out, "discovery asks for CHAP", out)
        out = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}", "USER=amiga", "SECRET=verysecret12")
        expect("64.0 MB" in out, "discovery with CHAP", out)
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:c", "USER=amiga", "SECRET=verysecret12")
        out = e.run("MOUNT=0")
        expect("Mounted DH0:" in out, "mount with CHAP", out)
        expect('SECRET=verysecret12' in e.conf(), "secret saved", e.conf())
    finally:
        t.stop()


def t_acl(e):
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.test:acl", "--acl", "iqn.2026-12.nu.thegang:a3000")
    try:
        out = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}", rc=None)
        expect("iqn.2026-12.test:acl" not in out or "64.0 MB" not in out, "ACL blocks unknown initiator", out)
        m = re.search(r"initiator name (iqn\S+) on the NAS", out)
        expect(m, "ACL error names this Amiga", out)
        out2 = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}", rc=None)
        expect(m.group(1) in out2 and "INITIATOR=" + m.group(1) in e.conf(), "generated name is kept", out2 + e.conf())
        out = e.run("INITIATOR=bogus", rc=10)
        expect("iqn." in out, "bad initiator refused", out)
        e.run("INITIATOR=iqn.2026-12.nu.thegang:a3000")
        expect(e.conf().startswith("# iSCSI") and "INITIATOR=iqn.2026-12.nu.thegang:a3000" in e.conf(),
               "initiator after header", e.conf())
        out = e.run("DISCOVER=127.0.0.1", f"PORT={PORT}")
        expect("64.0 MB" in out, "allowed initiator sees the disk", out)
    finally:
        t.stop()


def t_mountall(e):
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.test:m1", "--target", "iqn.2026-12.test:m2")
    try:
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:m1", "AUTO")
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:m2")
        # Same LUN again: updates unit 0, no new unit.
        out = e.run("ADD", *H, "TARGET=iqn.2026-12.test:m1", "AUTO")
        expect("Unit 0." in out, "re-add keeps the unit", out)
        e.run("MOUNTALL")
        m = e.mounts()
        expect(m.count("\n") == 2 and all(l.startswith("0 ") for l in m.splitlines()), "only unit 0 mounted", m)
        out = e.run("LIST")
        expect("0: 127.0.0.1:%d iqn.2026-12.test:m1 LUN 0 MOUNT=YES, mounted as DH0: DH1:" % PORT in out, "list", out)
        expect("1: 127.0.0.1:%d iqn.2026-12.test:m2 LUN 0\n" % PORT in out, "list unit 1", out)
        # Second unit gets other names for the same drive names.
        out = e.run("MOUNT=1")
        expect("DH0_1:" in out and "DH1_1:" in out, "name clash renamed", out)
        e.run("MOUNTALL")   # nothing new
        expect(e.mounts().count("\n") == 4, "mountall idempotent", e.mounts())
    finally:
        t.stop()


def t_wait(e):
    """MOUNTALL WAIT (the logic of iSCSIStartup): the NAS comes up late."""
    args = ["--image", e.image("rdb"), "--target", "iqn.2026-12.test:w1", "--target", "iqn.2026-12.test:w2",
            "--target", "iqn.2026-12.test:w3"]
    t = Target(*args)
    try:
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:w1", "AUTO")
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:w2")
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:w3", "AUTO")
    finally:
        t.stop()
    p = subprocess.Popen([TOOL, "MOUNTALL", "WAIT"], env=e.env, stdout=subprocess.PIPE,
                         stderr=subprocess.STDOUT, text=True)
    try:
        time.sleep(4)
        expect(p.poll() is None and e.mounts() == "", "waits while the NAS is off", e.mounts())
        t = Target(*args)
        try:
            out, _ = p.communicate(timeout=20)
        finally:
            t.stop()
    finally:
        if p.poll() is None:
            p.kill()
    expect(p.returncode == 0 and out.count("Mounted ") == 2 and len(out.splitlines()) == 2,
           "says nothing but the two mounts", out)
    units = {l.split()[0] for l in e.mounts().splitlines()}
    expect(units == {"0", "2"}, "only the marked units", e.mounts())
    e.run("MOUNTALL", "WAIT")          # nothing left: ends at once


def t_wait_refused(e):
    """A NAS that answers but refuses: reported, tried again, Ctrl-C ends it."""
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.test:r", "--acl", "iqn.2026-12.nu.thegang:other")
    try:
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:r", "AUTO")
        p = subprocess.Popen([TOOL, "MOUNTALL", "WAIT"], env=e.env, stdout=subprocess.PIPE,
                             stderr=subprocess.STDOUT, text=True)
        time.sleep(7)
        expect(p.poll() is None, "still trying")
        p.kill()
        out, _ = p.communicate()
        expect(out.count("Cannot open unit 0") == 1, "one message, no hammering of the NAS", out)
        expect(e.mounts() == "", "nothing mounted", e.mounts())
    finally:
        t.stop()


def t_info(e):
    """INFO: state and numbers (the counters are made up by plat_host.c), SPEED."""
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.test:i")
    try:
        e.run("ADD", *H, "TARGET=iqn.2026-12.test:i")
        out = e.run("INFO=0")
        expect("Not in use, no connection; the NAS answers" in out and "not mounted" in out, "unused unit", out)
        e.run("MOUNT=0")
        out = e.run("INFO=0", "SPEED")
        for want in ("Mounted as  DH0: DH1:", "PYTGT TESTDISK 1.0, 64.0 MB, 512 byte blocks",
                     "Connected 1 h 2 min, 2 reconnects, NAS heard 4 s ago",
                     "6144 MB in 1000 requests, 6.1 MB/s while busy",
                     "1024 KB in 10 requests, 512 KB/s while busy",
                     "992.0 ms per request on average, slowest 249.9 ms"):
            expect(want in out, "info has: " + want, out)
        expect(re.search(r"Reads \d+\.?\d* [KM]B/s in a row; single blocks take \d+\.\d ms each", out), "speed", out)
        expect("(online)" in e.run("LIST"), "list says online")
        e.env["ISCSI_FAKE_LOST"] = "1"
        out = e.run("INFO=0")
        expect("Connection lost, comes back when used; the NAS answers" in out, "lost", out)
        expect("(lost)" in e.run("LIST"), "list says lost")
        e.run("INFO=7", rc=10)
    finally:
        t.stop()
    e.run("UNMOUNT=0")
    out = e.run("INFO=0")
    expect("the NAS does not answer!" in out, "NAS off", out)


def t_no_portal(e):
    out = e.run("DISCOVER=127.0.0.1", "PORT=3299", rc=10)
    expect(out.strip() != "", "error text when nothing listens", out)


GUI = os.path.join(ROOT, "host", "iscsimount-gui")


def t_window(e):
    """The window (Linux build, headless): Find disks, select, Use and mount."""
    if not os.path.exists(GUI):
        print("  (skipped: no host/iscsimount-gui, make -C host gui)")
        return
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.nas:work")
    try:
        script = os.path.join(e.d, "script")
        with open(script, "w") as f:
            # 1 = portal field, 2 = port field, 4 = Find disks (gui.c GID_*)
            # 2 = port, 1 = NAS field (Return = Find), 6 = disk list, 8 = Use and mount
            f.write("gadid 2\n" + "key 127\n" * 6 + "key 8\n" * 6 + f"type {PORT}\nkey 9\n"
                    "gadid 1\ntype 127.0.0.1\nenter\nlvrow 6 0\ngadid 8\n"
                    "gadid 17\ngadid 18\nshot " + os.path.join(e.d, "info.ppm") + "\ngadid 19\n"
                    "shot " + os.path.join(e.d, "main.ppm") + "\nquit\n")
        env = dict(e.env, ISCSI_GUI_HEADLESS="1", ISCSI_GUI_SCRIPT=script)
        p = subprocess.run([GUI], env=env, capture_output=True, text=True, timeout=60)
        expect(p.returncode == 0, "window ran", p.stdout + p.stderr)
        m = e.mounts()
        expect("0 DH0 DOS\\3" in m and "0 DH1 DOS\\3" in m, "mounted from the window", m + p.stdout)
        expect("TARGET=iqn.2026-12.nas:work" in e.conf(), "unit saved", e.conf())
    finally:
        t.stop()


def t_window_startup(e):
    """Select a unit: the At startup box shows its setting; click = change it."""
    if not os.path.exists(GUI):
        print("  (skipped: no host/iscsimount-gui, make -C host gui)")
        return
    t = Target("--image", e.image("rdb"), "--target", "iqn.2026-12.nas:s0", "--target", "iqn.2026-12.nas:s1")
    try:
        e.run("ADD", *H, "TARGET=iqn.2026-12.nas:s0", "AUTO")
        e.run("ADD", *H, "TARGET=iqn.2026-12.nas:s1")

        def gui(*lines):
            script = os.path.join(e.d, "script")
            with open(script, "w") as f:
                f.write("\n".join(lines) + "\nquit\n")
            p = subprocess.run([GUI], env=dict(e.env, ISCSI_GUI_HEADLESS="1", ISCSI_GUI_SCRIPT=script),
                               capture_output=True, text=True, timeout=60)
            expect(p.returncode == 0, "window ran", p.stdout + p.stderr)
            return [("MOUNT=YES" in l) for l in e.conf().splitlines() if l.startswith("UNIT=")]
        expect(gui("lvrow 9 0", "lvrow 9 1") == [True, False], "selecting changes nothing", e.conf())
        expect(gui("lvrow 9 0", "gadid 12") == [False, False], "unit 0 off", e.conf())
        expect(gui("lvrow 9 1", "gadid 12") == [False, True], "unit 1 on", e.conf())
        expect(gui("lvrow 9 1", "gadid 12", "gadid 12") == [False, True], "off and on again", e.conf())
        # Use and mount on a disk that is marked already keeps the mark
        expect(gui("gadid 3", "lvrow 6 1", "gadid 8") == [False, True], "mark survives Use and mount", e.conf())
        expect("1 DH0" in e.mounts(), "and it is mounted", e.mounts())
    finally:
        t.stop()


def t_translation(e):
    """The translator's way: template, translate, check, build the catalog."""
    gen, cd = os.path.join(ROOT, "support", "gencat.py"), os.path.join(ROOT, "catalogs", "iSCSIMount.cd")
    ct, cat = os.path.join(e.d, "x.ct"), os.path.join(e.d, "x.catalog")

    def g(*a):
        return subprocess.run([sys.executable, gen] + list(a), capture_output=True, text=True)
    p = g("ct", cd, ct, "deutsch")
    expect(p.returncode == 0, "template", p.stderr)
    s = open(ct, encoding="latin-1").read()
    expect(s.count("\nMounted %s\n") == 1, "message is in the template")
    open(ct, "w", encoding="latin-1").write(s.replace("\nMounted %s\n", "\nEingeh\xe4ngt: %s\n"))
    p = g("catalog", cd, ct, cat)
    expect(p.returncode == 0, "catalog", p.stdout + p.stderr)
    b = open(cat, "rb").read()
    expect(b[:4] == b"FORM" and b[8:12] == b"CTLG" and b"Eingeh\xe4ngt: %s" in b and b"deutsch" in b, "catalog contents")
    open(ct, "w", encoding="latin-1").write(s.replace("\nMounted %s\n", "\nEingehaengt: %d\n"))
    expect(g("catalog", cd, ct, cat).returncode != 0, "wrong placeholder is refused")


def t_lha(e):
    """The release archive is compressed by our own code: unpack it with 7z."""
    if not shutil.which("7z"):
        print("  (skipped: no 7z)")
        return
    r = random.Random(5)
    noise = r.randbytes(8192)
    files = {"empty": b"", "one": b"x", "same": b"a" * 70000, "noise": noise, "window": noise + noise,
             "text": open(os.path.join(ROOT, "README.md"), "rb").read(),
             "program": open(GUI if os.path.exists(GUI) else TOOL, "rb").read()[:200000]}
    for i in range(20):
        files["r%d" % i] = bytes(r.choices(range(r.choice([1, 2, 3, 20, 256])), k=r.randrange(1, 30000)))
    args = []
    for n, data in files.items():
        with open(os.path.join(e.d, n), "wb") as f:
            f.write(data)
        args.append("Dir/%s:%s" % (n, os.path.join(e.d, n)))
    lha = os.path.join(e.d, "a.lha")
    subprocess.run([sys.executable, os.path.join(ROOT, "support", "make_lha.py"), lha] + args,
                   check=True, capture_output=True)
    out = os.path.join(e.d, "unpacked")
    p = subprocess.run(["7z", "x", "-y", "-o" + out, lha], capture_output=True, text=True)
    expect(p.returncode == 0, "7z reads it", p.stdout + p.stderr)
    for n, data in files.items():
        with open(os.path.join(out, "Dir", n), "rb") as f:
            expect(f.read() == data, "contents of " + n)
    expect(os.path.getsize(lha) < sum(map(len, files.values())) * 3 // 4, "it is compressed")


TESTS = [t_rdb_pfs, t_bare_and_empty, t_chap, t_acl, t_mountall, t_wait, t_wait_refused, t_info, t_no_portal, t_window, t_window_startup, t_translation, t_lha]


def main():
    only = sys.argv[sys.argv.index("-k") + 1] if "-k" in sys.argv else None
    bad = 0
    for t in TESTS:
        name = t.__name__[2:]
        if only and only not in name:
            continue
        with tempfile.TemporaryDirectory() as d:
            try:
                t(Env(d))
                print(f"PASS {name}")
            except Exception as ex:
                bad += 1
                print(f"FAIL {name}: {ex}")
    print("ALL PASS" if not bad else f"{bad} FAILED")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
