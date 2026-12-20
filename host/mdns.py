"""Browse _btgw._tcp on UDP 5353. No third-party packages.

The self-test packet is the uncompressed announcement esp32c5/main/mdns_adv.c
sends (PTR, SRV, TXT, A). Only records for that service enter the table, so a
busy LAN does not turn every .local name into a board.
"""

import select
import socket
import struct
import threading
import time

MCAST = "224.0.0.251"
MDNS_PORT = 5353
DROP_S = 15.0


def _name_at(pkt, off):
    """Decode a DNS name at off. Returns (text, next_offset)."""
    labels = []
    jumped = False
    nxt = off
    seen = 0
    while off < len(pkt) and seen < 16:
        n = pkt[off]
        if n == 0:
            if not jumped:
                nxt = off + 1
            return ".".join(labels), nxt
        if n & 0xC0 == 0xC0:
            if off + 1 >= len(pkt):
                break
            ptr = ((n & 0x3F) << 8) | pkt[off + 1]
            if not jumped:
                nxt = off + 2
            off = ptr
            jumped = True
            seen += 1
            continue
        if n > 63 or off + 1 + n > len(pkt):
            break
        labels.append(pkt[off + 1:off + 1 + n].decode("utf-8", "replace"))
        off += 1 + n
        if not jumped:
            nxt = off
        seen += 1
    return ".".join(labels), nxt


def _encode_name(name):
    out = bytearray()
    for label in name.rstrip(".").split("."):
        b = label.encode()
        out.append(len(b))
        out += b
    out.append(0)
    return bytes(out)


def parse_mdns(pkt):
    """Pull PTR/SRV/TXT/A records out of one message."""
    if len(pkt) < 12:
        return []
    qd, an, ns, ar = struct.unpack("!HHHH", pkt[4:12])
    off = 12
    for _ in range(qd):
        _, off = _name_at(pkt, off)
        off += 4
        if off > len(pkt):
            return []
    recs = []
    for _ in range(an + ns + ar):
        if off >= len(pkt):
            break
        name, off = _name_at(pkt, off)
        if off + 10 > len(pkt):
            break
        typ, _cls, _ttl, rdlen = struct.unpack("!HHIH", pkt[off:off + 10])
        off += 10
        rd_off = off
        off += rdlen
        if off > len(pkt):
            break
        recs.append((typ, name, rd_off, rdlen))
    return recs


def _label0(name):
    return name.split(".", 1)[0] if name else ""


def _txt(rdata):
    board = ""
    assets = None
    i = 0
    while i < len(rdata):
        n = rdata[i]
        i += 1
        item = rdata[i:i + n].decode("utf-8", "replace")
        i += n
        if item.startswith("board="):
            board = item[6:]
        elif item.startswith("assets=") and item[7:].isdigit():
            assets = int(item[7:])
    return board, assets


def _ptr_query():
    name = _encode_name("_btgw._tcp.local")
    return struct.pack("!HHHHHH", 0, 0, 1, 0, 0, 0) + name + struct.pack("!HH", 12, 1)


def _local_ips():
    ips = {"127.0.0.1"}
    try:
        host = socket.gethostname()
        for res in socket.getaddrinfo(host, None, socket.AF_INET):
            ips.add(res[4][0])
    except OSError:
        pass
    return ips


class Browser:
    def __init__(self):
        self.peers = {}
        self.enabled = True
        self.lock = threading.Lock()
        self._kick = threading.Event()
        self._stop = threading.Event()
        self.sock = None

    def set_enabled(self, on):
        on = bool(on)
        with self.lock:
            self.enabled = on
            if not on:
                self.peers.clear()
        if on:
            self._kick.set()

    def start(self):
        t = threading.Thread(target=self._run, name="mdns", daemon=True)
        t.start()

    def kick(self):
        if self.enabled:
            self._kick.set()

    def stop(self):
        self._stop.set()
        self._kick.set()
        sock = self.sock
        if sock is not None:
            try:
                sock.close()
            except OSError:
                pass

    def lookup(self, name):
        """(display_name, ip, port) or None. Names are case-insensitive."""
        if not name or not self.enabled:
            return None
        now = time.monotonic()
        with self.lock:
            if not self.enabled:
                return None
            p = self.peers.get(name.lower())
            if not p or now - p["seen"] > DROP_S or not p.get("ip"):
                return None
            return p["name"], p["ip"], p.get("port") or 80

    def endpoint(self, name):
        found = self.lookup(name)
        if not found:
            return None
        return found[1], found[2]

    def snapshot(self):
        now = time.monotonic()
        local = _local_ips()
        out = []
        with self.lock:
            if not self.enabled:
                return {"enabled": False, "peers": []}
            dead = []
            for key, p in self.peers.items():
                age = now - p["seen"]
                if age > DROP_S:
                    dead.append(key)
                    continue
                out.append({
                    "name": p["name"],
                    "ip": p.get("ip") or "",
                    "port": p.get("port") or 80,
                    "board": p.get("board") or "",
                    "assets": p.get("assets", -1),
                    "age_ms": int(age * 1000),
                    "self": p.get("ip") in local,
                })
            for key in dead:
                del self.peers[key]
        out.sort(key=lambda p: p["name"].lower())
        return {"enabled": True, "peers": out}

    def _note(self, name, **fields):
        if not name:
            return
        with self.lock:
            p = self.peers.get(name.lower())
            if not p:
                p = {"name": name, "port": 80, "assets": -1, "board": "", "ip": ""}
                self.peers[name.lower()] = p
            p["seen"] = time.monotonic()
            for k, v in fields.items():
                if v is not None and v != "":
                    p[k] = v

    def _known(self, name):
        with self.lock:
            return name.lower() in self.peers

    def _ingest(self, pkt):
        for typ, name, rd_off, rdlen in parse_mdns(pkt):
            rdata = pkt[rd_off:rd_off + rdlen]
            if typ == 12 and rdlen:
                target, _ = _name_at(pkt, rd_off)
                inst = _label0(target)
                if inst and "_btgw._tcp" in name:
                    self._note(inst)
            elif typ == 33 and rdlen >= 6 and "_btgw._tcp" in name:
                port = struct.unpack("!H", rdata[4:6])[0]
                self._note(_label0(name), port=port)
            elif typ == 16 and "_btgw._tcp" in name:
                board, assets = _txt(rdata)
                self._note(_label0(name), board=board, assets=assets)
            elif typ == 1 and rdlen == 4:
                # A records are on <host>.local, not the service instance.
                # Attach only after PTR/SRV has introduced that board.
                label = _label0(name)
                if label and self._known(label):
                    self._note(label, ip=socket.inet_ntoa(rdata))

    def _run(self):
        sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        if hasattr(socket, "SO_REUSEPORT"):
            try:
                sock.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEPORT, 1)
            except OSError:
                pass
        try:
            sock.bind(("", MDNS_PORT))
            mreq = struct.pack("4s4s", socket.inet_aton(MCAST), socket.inet_aton("0.0.0.0"))
            sock.setsockopt(socket.IPPROTO_IP, socket.IP_ADD_MEMBERSHIP, mreq)
        except OSError:
            sock.close()
            sock = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
        self.sock = sock
        sock.setblocking(False)
        query = _ptr_query()
        next_q = 0.0
        while not self._stop.is_set():
            now = time.monotonic()
            if self.enabled and (self._kick.is_set() or now >= next_q):
                self._kick.clear()
                try:
                    sock.sendto(query, (MCAST, MDNS_PORT))
                except OSError:
                    pass
                next_q = now + 2.0
            elif not self.enabled:
                self._kick.clear()
            try:
                r, _, _ = select.select([sock], [], [], 0.5)
            except OSError:
                break
            if not r:
                continue
            try:
                pkt, _addr = sock.recvfrom(1500)
            except OSError:
                continue
            if self.enabled:
                self._ingest(pkt)
