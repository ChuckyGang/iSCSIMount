#!/usr/bin/env python3
"""Strict little iSCSI target for testing the Amiga initiator core.

Not a production target: RAM (or file) backed disk, one connection per
session, ERL 0. What it is good for: it checks every PDU the initiator sends
against what the negotiated parameters allow and logs "VIOLATION: ..." when
something is off, and it can inject faults (dropped connections, NOP-In
pings, unit attentions, redirects, closed command windows, async logout).

    target.py --port 3261 --size 64 --target iqn.test:disk1 [options]
"""
import argparse
import hashlib
import os
import random
import socket
import socketserver
import struct
import sys
import threading
import time

LOCK = threading.Lock()
VIOLATIONS = []


def log(*a):
    if ARGS.verbose:
        print("[target]", *a, file=sys.stderr, flush=True)


def violation(msg):
    VIOLATIONS.append(msg)
    print("VIOLATION:", msg, file=sys.stderr, flush=True)


class Disk:
    def __init__(self, size_mb, block, image):
        self.block = block
        if image:
            self.f = open(image, "r+b")
            self.f.seek(0, 2)
            self.blocks = self.f.tell() // block
            self.mem = None
        else:
            self.mem = bytearray(size_mb * 1024 * 1024)
            self.blocks = len(self.mem) // block
            self.f = None

    def read(self, lba, n):
        with LOCK:
            if self.f:
                self.f.seek(lba * self.block)
                return self.f.read(n * self.block)
            return bytes(self.mem[lba * self.block:(lba + n) * self.block])

    def write(self, lba, data):
        with LOCK:
            if self.f:
                self.f.seek(lba * self.block)
                self.f.write(data)
            else:
                self.mem[lba * self.block:lba * self.block + len(data)] = data


def parse_text(data):
    out = []
    for part in data.split(b"\0"):
        if not part:
            continue
        k, _, v = part.partition(b"=")
        out.append((k.decode(), v.decode()))
    return out


def text(pairs):
    return b"".join(f"{k}={v}".encode() + b"\0" for k, v in pairs)


class Drop(Exception):
    pass


class Conn(socketserver.BaseRequestHandler):
    def setup(self):
        self.sock = self.request
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.statsn = random.randint(0, 0xFFFFFFFF)
        self.last_expstatsn = None
        self.expcmdsn = 0
        self.window = ARGS.window
        self.max_frozen = None   # MaxCmdSN held still to close the window
        self.cur_max = None
        self.params = {}
        self.ini_mrdsl = 8192
        self.tgt_mrdsl = ARGS.mrdsl
        self.first_burst = 65536
        self.max_burst = 262144
        self.immediate = True
        self.initial_r2t = True
        self.discovery = False
        self.target = None
        self.cmds = 0
        self.ua_pending = ARGS.ua
        self.last_rx = time.time()
        self.ttt = 0x100
        self.sense = None
        self.nop_outstanding = None

    # ---------------------------------------------------------- PDU I/O
    def recv_exact(self, n):
        buf = b""
        while len(buf) < n:
            chunk = self.sock.recv(n - len(buf))
            if not chunk:
                raise Drop("peer closed")
            buf += chunk
        return buf

    def recv_pdu(self, timeout=None):
        self.sock.settimeout(timeout)
        try:
            hdr = self.recv_exact(48)
        except socket.timeout:
            return None, None
        finally:
            self.sock.settimeout(None)
        ahs = hdr[4] * 4
        dsl = int.from_bytes(hdr[5:8], "big")
        if ahs:
            self.recv_exact(ahs)
        data = self.recv_exact(dsl + ((4 - dsl % 4) % 4))[:dsl]
        limit = 8192 if self.phase == "login" else self.tgt_mrdsl
        if dsl > limit:
            violation(f"data segment {dsl} > target MaxRecvDataSegmentLength {limit} (op {hdr[0] & 0x3f:#x})")
        self.last_rx = time.time()
        return hdr, data

    def send_pdu(self, hdr, data=b""):
        hdr = bytearray(hdr)
        hdr[5:8] = len(data).to_bytes(3, "big")
        pad = (4 - len(data) % 4) % 4
        self.sock.sendall(bytes(hdr) + data + b"\0" * pad)

    def maxcmdsn(self):
        m = self.max_frozen if self.max_frozen is not None else (self.expcmdsn + self.window - 1) & 0xFFFFFFFF
        self.cur_max = m
        return m

    def sn_fields(self, hdr, advance=True):
        struct.pack_into(">III", hdr, 24, self.statsn, self.expcmdsn, self.maxcmdsn())
        if advance:
            self.statsn = (self.statsn + 1) & 0xFFFFFFFF

    def check_sn(self, hdr, immediate, may_lag=False):
        cmdsn, expstatsn = struct.unpack_from(">II", hdr, 24)
        if self.phase != "login":
            if may_lag:
                # A NOP-Out can cross a response on the wire, so its
                # ExpStatSN may lag (RFC 7143 11.18), but never run ahead
                # of StatSN or go back.
                ahead = (expstatsn - self.statsn) & 0xFFFFFFFF
                last = expstatsn if self.last_expstatsn is None else self.last_expstatsn
                back = (last - expstatsn) & 0xFFFFFFFF
                if 0 < ahead < 0x80000000:
                    violation(f"ExpStatSN {expstatsn:#x} ahead of StatSN {self.statsn:#x}")
                if 0 < back < 0x80000000:
                    violation(f"ExpStatSN went back {self.last_expstatsn:#x} -> {expstatsn:#x}")
            elif expstatsn != self.statsn:
                violation(f"ExpStatSN {expstatsn:#x} != StatSN {self.statsn:#x} (op {hdr[0] & 0x3f:#x})")
            self.last_expstatsn = expstatsn
        if self.phase == "login":
            return
        if not immediate:
            if cmdsn != self.expcmdsn:
                violation(f"CmdSN {cmdsn} != expected {self.expcmdsn}")
            if self.cur_max is not None and ((cmdsn - self.cur_max) & 0xFFFFFFFF) not in (0,) and \
                    ((cmdsn - self.cur_max) & 0x80000000) == 0:
                violation(f"CmdSN {cmdsn} beyond MaxCmdSN {self.cur_max} (window closed)")
            self.expcmdsn = (cmdsn + 1) & 0xFFFFFFFF
        elif cmdsn != self.expcmdsn:
            violation(f"immediate PDU CmdSN {cmdsn} != ExpCmdSN {self.expcmdsn}")

    # -------------------------------------------------------------- login
    def handle(self):
        self.phase = "login"
        try:
            if not self.login():
                return
            self.phase = "ffp"
            self.ffp()
        except (Drop, ConnectionError, OSError) as e:
            log("connection ended:", e)
        finally:
            try:
                self.sock.close()
            except OSError:
                pass

    def login_rsp(self, req, flags, pairs, status=(0, 0), tsih=0):
        h = bytearray(48)
        h[0] = 0x23
        h[1] = flags
        h[8:14] = req[8:14]
        struct.pack_into(">H", h, 14, tsih)
        h[16:20] = req[16:20]
        if self.expcmdsn == 0:
            self.expcmdsn = struct.unpack_from(">I", req, 24)[0]
        self.sn_fields(h)
        h[36], h[37] = status
        self.send_pdu(h, text(pairs))

    def login(self):
        stage = None
        chap = None
        authed = not ARGS.chap
        while True:
            hdr, data = self.recv_pdu()
            op = hdr[0] & 0x3f
            if op != 0x03:
                violation(f"opcode {op:#x} during login")
                return False
            if not hdr[0] & 0x40:
                violation("login request without I bit")
            if hdr[5:8] == b"\0\0\0" and hdr[1] & 0x40:
                pass
            self.check_sn(hdr, True)
            t, c, csg, nsg = hdr[1] & 0x80, hdr[1] & 0x40, (hdr[1] >> 2) & 3, hdr[1] & 3
            if c and t:
                violation("login with both T and C")
            keys = parse_text(data)
            kd = dict(keys)
            log("login rx csg", csg, "nsg", nsg, "T", bool(t), keys)
            if "InitiatorName" in kd:
                self.initiator = kd["InitiatorName"]
                self.discovery = kd.get("SessionType", "Normal") == "Discovery"
                if not self.discovery:
                    self.target = kd.get("TargetName")
                    if ARGS.redirect and not getattr(self.server, "redirected", False):
                        self.server.redirected = True
                        self.login_rsp(hdr, 0, [("TargetAddress", ARGS.redirect + ",1")], (1, 1))
                        return False
                    if self.target not in ARGS.target:
                        self.login_rsp(hdr, 0, [], (2, 3))
                        return False
                if ARGS.acl and self.initiator != ARGS.acl:
                    self.login_rsp(hdr, 0, [], (2, 2))
                    return False
            reply = []
            flags = 0
            if csg == 0:
                if "AuthMethod" in kd:
                    offered = kd["AuthMethod"].split(",")
                    if ARGS.chap:
                        if "CHAP" not in offered:
                            self.login_rsp(hdr, 0, [], (2, 1))
                            return False
                        reply.append(("AuthMethod", "CHAP"))
                    else:
                        reply.append(("AuthMethod", "None"))
                if "CHAP_A" in kd:
                    if "5" not in kd["CHAP_A"].split(","):
                        violation("CHAP_A without 5")
                    chap = (random.randint(0, 255), os.urandom(16))
                    reply += [("CHAP_A", "5"), ("CHAP_I", str(chap[0])), ("CHAP_C", "0x" + chap[1].hex())]
                if "CHAP_R" in kd:
                    user, secret = ARGS.chap.split(":", 1)
                    want = hashlib.md5(bytes([chap[0]]) + secret.encode() + chap[1]).hexdigest()
                    got = kd["CHAP_R"].lower().replace("0x", "")
                    if kd.get("CHAP_N") != user or got != want:
                        self.login_rsp(hdr, 0, [], (2, 1))
                        return False
                    authed = True
                if t and authed:
                    flags = 0x80 | (0 << 2) | nsg
                    stage = nsg
                else:
                    flags = 0
            elif csg == 1:
                if not authed:
                    self.login_rsp(hdr, 0, [], (2, 1))
                    return False
                for k, v in keys:
                    if k == "MaxRecvDataSegmentLength":
                        self.ini_mrdsl = int(v)
                    elif k == "HeaderDigest" or k == "DataDigest":
                        if "None" not in v.split(","):
                            violation("no None digest offered")
                        reply.append((k, "None"))
                    elif k == "InitialR2T":
                        self.initial_r2t = v == "Yes" or ARGS.initial_r2t == "Yes"
                        reply.append((k, "Yes" if self.initial_r2t else "No"))
                    elif k == "ImmediateData":
                        self.immediate = v == "Yes" and ARGS.immediate == "Yes"
                        reply.append((k, "Yes" if self.immediate else "No"))
                    elif k == "FirstBurstLength":
                        self.first_burst = min(int(v), ARGS.first_burst)
                        reply.append((k, str(self.first_burst)))
                    elif k == "MaxBurstLength":
                        self.max_burst = min(int(v), ARGS.max_burst)
                        reply.append((k, str(self.max_burst)))
                    elif k in ("MaxConnections", "MaxOutstandingR2T", "ErrorRecoveryLevel",
                               "DefaultTime2Wait", "DefaultTime2Retain"):
                        reply.append((k, str(min(int(v), {"MaxConnections": 1, "MaxOutstandingR2T": 1,
                                                          "ErrorRecoveryLevel": 0, "DefaultTime2Wait": 2,
                                                          "DefaultTime2Retain": 20}[k]))))
                    elif k in ("DataPDUInOrder", "DataSequenceInOrder"):
                        reply.append((k, "Yes"))
                    elif k == "X-Test-Answer":
                        pass
                    else:
                        reply.append((k, "Irrelevant" if self.discovery else "NotUnderstood"))
                if not getattr(self, "sent_tmrdsl", False):
                    reply.append(("MaxRecvDataSegmentLength", str(self.tgt_mrdsl)))
                    reply.append(("TargetPortalGroupTag", "1"))
                    if ARGS.propose_unknown:
                        reply.append(("X-com.example.Thing", "1"))
                    self.sent_tmrdsl = True
                if t:
                    flags = 0x80 | (1 << 2) | nsg
                    stage = nsg
                else:
                    flags = 1 << 2
            if stage == 3:
                self.login_rsp(hdr, flags, reply, tsih=0x1234)
                log("login complete; initiator mrdsl", self.ini_mrdsl, "immediate", self.immediate)
                return True
            self.login_rsp(hdr, flags | (csg << 2), reply)

    # ----------------------------------------------------- full feature
    def ffp(self):
        last_ping = time.time()
        while True:
            timeout = None
            if ARGS.nopin:
                timeout = 0.2
            hdr, data = self.recv_pdu(timeout)
            if hdr is None:
                now = time.time()
                if self.nop_outstanding and now - self.nop_outstanding[1] > 5:
                    violation("no NOP-Out answer to NOP-In ping within 5 s")
                    raise Drop("ping timeout")
                if not self.nop_outstanding and now - last_ping > ARGS.nopin:
                    self.ping()
                    last_ping = now
                continue
            op = hdr[0] & 0x3f
            imm = bool(hdr[0] & 0x40)
            if op == 0x00:
                self.nop_out(hdr, data, imm)
            elif op == 0x01:
                self.check_sn(hdr, imm)
                self.scsi(hdr, data)
            elif op == 0x04:
                self.check_sn(hdr, imm)
                self.text_req(hdr, data)
            elif op == 0x06:
                self.check_sn(hdr, imm)
                h = bytearray(48)
                h[0] = 0x26
                h[1] = 0x80
                h[16:20] = hdr[16:20]
                self.sn_fields(h)
                self.send_pdu(h)
                log("logout")
                return
            elif op == 0x05:
                violation("unsolicited Data-Out")
            else:
                violation(f"unexpected opcode {op:#x}")

    def ping(self):
        h = bytearray(48)
        h[0] = 0x20
        h[1] = 0x80
        struct.pack_into(">II", h, 16, 0xFFFFFFFF, self.ttt)
        self.nop_outstanding = (self.ttt, time.time())
        self.ttt += 1
        self.sn_fields(h, advance=False)
        self.send_pdu(h)

    def nop_out(self, hdr, data, imm):
        itt, ttt = struct.unpack_from(">II", hdr, 16)
        if ttt != 0xFFFFFFFF:
            if not self.nop_outstanding or ttt != self.nop_outstanding[0]:
                violation(f"NOP-Out with unknown TTT {ttt:#x}")
            if itt != 0xFFFFFFFF:
                violation("NOP-Out answer must have ITT 0xffffffff")
            if not imm:
                violation("NOP-Out answer must be immediate")
            self.check_sn(hdr, True, may_lag=True)
            self.nop_outstanding = None
            return
        self.check_sn(hdr, imm, may_lag=True)
        if itt == 0xFFFFFFFF:
            return
        self.max_frozen = None  # a ping reopens a closed window
        h = bytearray(48)
        h[0] = 0x20
        h[1] = 0x80
        struct.pack_into(">II", h, 16, itt, 0xFFFFFFFF)
        self.sn_fields(h)
        self.send_pdu(h, data)

    def text_req(self, hdr, data):
        kd = dict(parse_text(data))
        pairs = []
        if kd.get("SendTargets") == "All" or (self.discovery and "SendTargets" in kd):
            for t in ARGS.target:
                pairs.append(("TargetName", t))
                pairs.append(("TargetAddress", f"127.0.0.1:{ARGS.port},1"))
            pairs.append(("TargetName", "iqn.test:no-address"))
        h = bytearray(48)
        h[0] = 0x24
        h[1] = 0x80
        h[16:20] = hdr[16:20]
        struct.pack_into(">I", h, 20, 0xFFFFFFFF)
        self.sn_fields(h)
        self.send_pdu(h, text(pairs))

    # ------------------------------------------------------------- SCSI
    def scsi_rsp(self, itt, status, sense=b"", resid=0, under=False):
        h = bytearray(48)
        h[0] = 0x21
        h[1] = 0x80 | (0x02 if under else 0)
        h[3] = status
        h[16:20] = itt
        self.sn_fields(h)
        struct.pack_into(">I", h, 44, resid)
        data = (struct.pack(">H", len(sense)) + sense) if sense else b""
        self.send_pdu(h, data)

    def check(self, itt, key, asc, ascq=0):
        sense = bytearray(18)
        sense[0] = 0x70
        sense[2] = key
        sense[7] = 10
        sense[12] = asc
        sense[13] = ascq
        self.scsi_rsp(itt, 0x02, bytes(sense))

    def data_in(self, hdr, payload, edtl):
        itt = hdr[16:20]
        payload = payload[:edtl]
        maxseg = min(self.ini_mrdsl, ARGS.datain_max or 1 << 30)
        off = 0
        datasn = 0
        with_status = ARGS.status_in_datain
        while True:
            n = min(maxseg, len(payload) - off)
            last = off + n >= len(payload)
            h = bytearray(48)
            h[0] = 0x25
            h[1] = 0x80 if last else 0
            h[16:20] = itt
            struct.pack_into(">I", h, 20, 0xFFFFFFFF)
            struct.pack_into(">II", h, 36, datasn, off)
            if last and with_status:
                h[1] |= 0x01
                if len(payload) < edtl:
                    h[1] |= 0x02
                    struct.pack_into(">I", h, 44, edtl - len(payload))
                h[3] = 0
                self.sn_fields(h)
            else:
                struct.pack_into(">III", h, 24, 0, self.expcmdsn, self.maxcmdsn())
            if n or last:
                self.send_pdu(h, payload[off:off + n])
            datasn += 1
            off += n
            if last:
                break
        if not with_status:
            self.scsi_rsp(itt, 0, resid=edtl - len(payload), under=len(payload) < edtl)

    def collect_write(self, hdr, data, edtl):
        """Gather write data: immediate + R2T sequences, validating each Data-Out."""
        itt = hdr[16:20]
        if len(data) and not self.immediate:
            violation("immediate data although ImmediateData=No")
        if len(data) > self.first_burst:
            violation(f"immediate data {len(data)} > FirstBurstLength {self.first_burst}")
        if len(data) > edtl:
            violation("immediate data > expected length")
        if not hdr[1] & 0x80:
            violation("SCSI write without F bit (unsolicited Data-Out not expected)")
        buf = bytearray(edtl)
        buf[:len(data)] = data
        have = len(data)
        r2tsn = 0
        while have < edtl:
            want = min(self.max_burst, edtl - have)
            ttt = self.ttt
            self.ttt += 1
            h = bytearray(48)
            h[0] = 0x31
            h[1] = 0x80
            h[16:20] = itt
            struct.pack_into(">I", h, 20, ttt)
            struct.pack_into(">III", h, 24, self.statsn, self.expcmdsn, self.maxcmdsn())
            struct.pack_into(">III", h, 36, r2tsn, have, want)
            r2tsn += 1
            self.send_pdu(h)
            got = 0
            datasn = 0
            while got < want:
                dh, dd = self.recv_pdu()
                op = dh[0] & 0x3f
                if op == 0x00:
                    self.nop_out(dh, dd, bool(dh[0] & 0x40))
                    continue
                if op != 0x05:
                    violation(f"expected Data-Out, got {op:#x}")
                    raise Drop("bad sequence")
                ditt, dttt = dh[16:20], struct.unpack_from(">I", dh, 20)[0]
                dsn, doff = struct.unpack_from(">II", dh, 36)
                if ditt != itt or dttt != ttt:
                    violation("Data-Out ITT/TTT mismatch")
                if dsn != datasn:
                    violation(f"DataSN {dsn} != {datasn}")
                if doff != have + got:
                    violation(f"Data-Out offset {doff} != {have + got}")
                if struct.unpack_from(">I", dh, 28)[0] != self.statsn:
                    violation("Data-Out ExpStatSN wrong")
                datasn += 1
                buf[doff:doff + len(dd)] = dd
                got += len(dd)
                final = bool(dh[1] & 0x80)
                if final != (got >= want):
                    violation(f"Data-Out F bit {final} at {got}/{want}")
            if got != want:
                violation("Data-Out overran the R2T")
            have += got
        return bytes(buf)

    def scsi(self, hdr, data):
        itt = hdr[16:20]
        edtl = struct.unpack_from(">I", hdr, 20)[0]
        cdb = hdr[32:48]
        op = cdb[0]
        flags = hdr[1]
        lun = hdr[9]
        self.cmds += 1

        if ARGS.delay:
            time.sleep(ARGS.delay / 1000)

        if ARGS.drop_every and self.cmds > 2 and random.randint(1, ARGS.drop_every) == 1:
            log("injected drop at command", self.cmds)
            # Half the time drop before reading write data, half after.
            if op in (0x2a, 0x8a, 0x0a) and random.random() < 0.5 and self.immediate:
                pass
            raise Drop("injected")

        if ARGS.async_logout_every and self.cmds % ARGS.async_logout_every == 0:
            h = bytearray(48)
            h[0] = 0x32
            h[1] = 0x80
            struct.pack_into(">I", h, 16, 0xFFFFFFFF)
            self.sn_fields(h)
            h[36] = 1
            struct.pack_into(">HHH", h, 38, 0, 2, 0)
            self.send_pdu(h)

        if ARGS.close_window_every and self.cmds % ARGS.close_window_every == 0:
            if self.max_frozen is None:
                self.max_frozen = self.cur_max  # closes once the initiator catches up; reopened by a ping

        if lun != 0 and op not in (0x12, 0xa0):
            return self.check(itt, 5, 0x25)
        if self.ua_pending and op not in (0x12, 0xa0, 0x03):
            self.ua_pending = False
            return self.check(itt, 6, 0x29)

        reading = bool(flags & 0x40)
        writing = bool(flags & 0x20)
        blk = DISK.block

        if op in (0x28, 0x88, 0x08, 0x2a, 0x8a, 0x0a):
            if op == 0x28 or op == 0x2a:
                lba, n = struct.unpack_from(">I", cdb, 2)[0], struct.unpack_from(">H", cdb, 7)[0]
            elif op == 0x88 or op == 0x8a:
                lba, n = struct.unpack_from(">Q", cdb, 2)[0], struct.unpack_from(">I", cdb, 10)[0]
            else:
                lba = ((cdb[1] & 0x1f) << 16) | (cdb[2] << 8) | cdb[3]
                n = cdb[4] or 256
            is_write = op in (0x2a, 0x8a, 0x0a)
            if n * blk != edtl:
                violation(f"EDTL {edtl} != {n} blocks")
            if is_write and not writing or not is_write and not reading:
                violation("R/W bits wrong")
            if is_write:
                payload = self.collect_write(hdr, data, edtl)
            if lba + n > DISK.blocks:
                return self.check(itt, 5, 0x21)
            if is_write:
                if ARGS.readonly:
                    return self.check(itt, 7, 0x27)
                DISK.write(lba, payload)
                return self.scsi_rsp(itt, 0)
            return self.data_in(hdr, DISK.read(lba, n), edtl)

        if writing:
            self.collect_write(hdr, data, edtl)

        if op == 0x00 or op == 0x1b:
            return self.scsi_rsp(itt, 0)
        if op == 0x12:
            if cdb[1] & 1:
                page = cdb[2]
                if page == 0:
                    d = bytes([0, 0, 0, 3, 0, 0x80, 0x83])
                elif page == 0x80:
                    d = bytes([0, 0x80, 0, 8]) + b"AMIGA001"
                else:
                    return self.check(itt, 5, 0x24)
            else:
                d = bytearray(36)
                d[0] = 0 if lun == 0 else 0x7f
                d[1] = 0x80 if ARGS.removable else 0
                d[2] = 5
                d[3] = 2
                d[4] = 31
                d[8:16] = b"PYTGT   "
                d[16:32] = b"TESTDISK        "
                d[32:36] = b"0001"
                d = bytes(d)
            return self.data_in(hdr, d, edtl)
        if op == 0x25:
            last = min(DISK.blocks - 1, 0xFFFFFFFF)
            if ARGS.force_rc16:
                last = 0xFFFFFFFF
            return self.data_in(hdr, struct.pack(">II", last, blk), edtl)
        if op == 0x9e and (cdb[1] & 0x1f) == 0x10:
            return self.data_in(hdr, struct.pack(">QI", DISK.blocks - 1, blk) + bytes(20), edtl)
        if op == 0x1a:
            return self.data_in(hdr, bytes([3, 0, 0x80 if ARGS.readonly else 0, 0]), edtl)
        if op == 0x5a:
            return self.data_in(hdr, bytes([0, 6, 0, 0, 0x80 if ARGS.readonly else 0, 0, 0, 0]), edtl)
        if op in (0x35, 0x91):
            if ARGS.no_sync:
                return self.check(itt, 5, 0x20)
            return self.scsi_rsp(itt, 0)
        if op == 0x03:
            s = bytearray(18)
            s[0] = 0x70
            s[7] = 10
            return self.data_in(hdr, bytes(s), edtl)
        if op == 0xa0:
            return self.data_in(hdr, struct.pack(">II", 8, 0) + bytes(8), edtl)
        return self.check(itt, 5, 0x20)


class Server(socketserver.ThreadingTCPServer):
    allow_reuse_address = True
    daemon_threads = True


def main():
    global ARGS, DISK
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=3261)
    ap.add_argument("--size", type=int, default=16, help="MB")
    ap.add_argument("--block", type=int, default=512)
    ap.add_argument("--image")
    ap.add_argument("--target", action="append", default=[])
    ap.add_argument("--chap", help="user:secret")
    ap.add_argument("--acl", help="only this initiator name may log in")
    ap.add_argument("--mrdsl", type=int, default=8192)
    ap.add_argument("--first-burst", type=int, default=65536)
    ap.add_argument("--max-burst", type=int, default=262144)
    ap.add_argument("--immediate", default="Yes")
    ap.add_argument("--initial-r2t", default="Yes")
    ap.add_argument("--datain-max", type=int, default=0)
    ap.add_argument("--status-in-datain", action="store_true")
    ap.add_argument("--drop-every", type=int, default=0, help="random drop, ~1 in N commands")
    ap.add_argument("--nopin", type=float, default=0, help="ping when idle this many seconds")
    ap.add_argument("--ua", action="store_true", help="unit attention after login")
    ap.add_argument("--window", type=int, default=32)
    ap.add_argument("--close-window-every", type=int, default=0)
    ap.add_argument("--async-logout-every", type=int, default=0)
    ap.add_argument("--redirect", help="host:port for the first normal login")
    ap.add_argument("--readonly", action="store_true")
    ap.add_argument("--removable", action="store_true")
    ap.add_argument("--force-rc16", action="store_true")
    ap.add_argument("--no-sync", action="store_true")
    ap.add_argument("--propose-unknown", action="store_true")
    ap.add_argument("--delay", type=int, default=0, help="ms per SCSI command")
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("-v", "--verbose", action="store_true")
    ARGS = ap.parse_args()
    if not ARGS.target:
        ARGS.target = ["iqn.2026-12.test:disk1"]
    random.seed(ARGS.seed)
    DISK = Disk(ARGS.size, ARGS.block, ARGS.image)
    srv = Server(("127.0.0.1", ARGS.port), Conn)
    print("READY", flush=True)
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        print(f"VIOLATIONS {len(VIOLATIONS)}", file=sys.stderr, flush=True)


if __name__ == "__main__":
    main()
