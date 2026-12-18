#!/usr/bin/env python3
"""Upload a firmware release over SMP/UDP on a lossy link -- with retransmits.

  tools/smp_upload.py --ip 10.255.255.23 btgw-1.234.smp.bin [--mtu 512] [--rto 1.5]

smpmgr / smpclient send each request once over UDP and then wait out the whole
timeout: one lost datagram (request or reply) ends the upload, and on a link
that loses a few percent of its packets (WireGuard over a busy uplink) a
3000-packet upload rarely finishes. This sends the same request again after
--rto seconds instead. That is safe: an ImageUploadWrite carries its offset,
and the firmware answers an offset it has already passed with the offset it is
at (img_mgmt.c, the resume protocol), so a request whose reply was lost is
simply acknowledged again. The first request carries the file's SHA-256, so a
new run resumes an upload the board still has in progress.

A request that stays unanswered for --stall resends is reported, and the board
is asked an SMP echo then: an answer means only that request is being lost or
refused; silence means the SMP server itself is not answering. By default the
upload aborts after --max-stalls silent stalls, --max-resends consecutive
unanswered sends for a single packet, or --give-up seconds without progress.

Then, as with smpmgr: `image state-read`, `image state-write <hash>`,
`os reset`, and after checking the new image, `image state-write --confirm`.
Needs smpclient (pipx install smpmgr brings it).
"""
from __future__ import annotations

import argparse
import hashlib
import socket
import sys
import time

import cbor2
from smp import header as smphdr
from smpclient import SMPClient
from smpclient.requests.image_management import ImageUploadWrite
from smpclient.requests.os_management import EchoWrite
from smpclient.transport.udp import SMPUDPTransport


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("file")
    ap.add_argument("--ip", required=True)
    ap.add_argument("--port", type=int, default=1337)
    ap.add_argument("--mtu", type=int, default=512, help="IP MTU the datagrams are sized for (default 512)")
    ap.add_argument("--rto", type=float, default=1.5, help="seconds before a request is sent again (default 1.5)")
    ap.add_argument("--stall", type=int, default=4,
                    help="unanswered sends of one request before probing SMP echo (default 4, 0 disables)")
    ap.add_argument("--max-resends", type=int, default=6,
                    help="max consecutive unanswered sends for one packet before aborting (default 6, 0 disables)")
    ap.add_argument("--max-stalls", type=int, default=1,
                    help="max consecutive silent stalls (echo also unanswered) before aborting (default 1, 0 disables)")
    ap.add_argument("--give-up", type=float, default=30.0,
                    help="seconds without progress before giving up (default 30.0)")
    a = ap.parse_args()

    target = f"[{a.ip}]:{a.port}" if ":" in a.ip else f"{a.ip}:{a.port}"
    with open(a.file, "rb") as f:
        image = f.read()
    tr = SMPUDPTransport(mtu=a.mtu)
    tr._is_ipv6 = ":" in a.ip
    cl = SMPClient(tr, a.ip)                      # only its packet builder is used

    with socket.socket(socket.AF_INET6 if ":" in a.ip else socket.AF_INET, socket.SOCK_DGRAM) as s:
        s.connect((a.ip, a.port))

        seq = [0]

        def build(off: int) -> tuple[bytes, int]:
            first = off == 0
            req = ImageUploadWrite(off=off, data=b"", len=len(image) if first else None, image=0 if first else None,
                                   sha=hashlib.sha256(image).digest() if first else None)
            pkt = bytearray(bytes(cl._maximize_upload_packet(req, image)))
            seq[0] = (seq[0] + 1) & 0xFF
            pkt[6] = seq[0]                       # header byte 6: sequence
            return bytes(pkt), seq[0]

        def exchange(pkt: bytes, sq: int, rto: float) -> tuple[dict | None, OSError | None]:
            try:
                s.send(pkt)
            except OSError as exc:
                return None, exc
            end = time.monotonic() + rto
            while True:
                left = end - time.monotonic()
                if left <= 0:
                    return None, None
                s.settimeout(left)
                try:
                    r = s.recv(4096)
                except socket.timeout:
                    return None, None
                except OSError as exc:
                    return None, exc
                if len(r) >= 8 and r[6] == sq:    # a stale reply to an earlier send is skipped
                    return (cbor2.loads(r[8:]) if len(r) > 8 else {}), None

        def echo() -> tuple[bool, OSError | None]:
            e = bytearray(bytes(EchoWrite(d="smp_upload")))
            seq[0] = (seq[0] + 1) & 0xFF
            e[6] = seq[0]
            echo_rto = max(a.rto, min(3.0, a.rto * 1.5))
            rsp, err = exchange(bytes(e), seq[0], echo_rto)
            return rsp is not None, err

        def fail(msg: str) -> int:
            if printed_progress:
                print("", flush=True)
            print(f"error: {msg}", file=sys.stderr, flush=True)
            return 1

        t0 = last_progress = time.monotonic()
        off, sends, resends, stalls = 0, 0, 0, []
        silent_stalls = 0
        printed_progress = False
        while off < len(image):
            pkt, sq = build(off)
            tries = 0
            pkt_t0 = time.monotonic()
            last_err: OSError | None = None
            last_alive: bool | None = None
            while True:
                sends += 1
                rsp, err = exchange(pkt, sq, a.rto)
                if rsp is not None:
                    silent_stalls = 0
                    break
                if err is not None:
                    last_err = err
                tries += 1
                resends += 1
                if a.stall > 0 and tries % a.stall == 0:
                    alive, echo_err = echo()
                    if echo_err is not None:
                        last_err = echo_err
                    last_alive = alive
                    stalls.append((off, alive))
                    if alive:
                        silent_stalls = 0
                    else:
                        silent_stalls += 1
                    prefix = "\n" if printed_progress else ""
                    print(f"{prefix}  stall at {off}: {tries} sends unanswered; the SMP server "
                          f"{'answers an echo' if alive else 'does not answer an echo either'}", flush=True)
                    printed_progress = False
                    if not alive and (off == 0 or (a.max_stalls > 0 and silent_stalls >= a.max_stalls)):
                        el_pkt = time.monotonic() - pkt_t0
                        err_note = f", {last_err.strerror or last_err}" if last_err else ""
                        at_note = "" if off == 0 else f" at offset {off}/{len(image)}"
                        return fail(f"no SMP server responding at {target}{at_note} after {tries} unanswered sends "
                                    f"and failed echo probe ({el_pkt:.1f}s{err_note})")
                if a.max_resends > 0 and tries >= a.max_resends:
                    el_pkt = time.monotonic() - pkt_t0
                    err_note = f", {last_err.strerror or last_err}" if last_err else ""
                    if last_alive:
                        return fail(f"upload packet unanswered at {target} offset {off}/{len(image)} after {tries} "
                                    f"attempts ({el_pkt:.1f}s{err_note}); echo succeeded (check --mtu {a.mtu} or link loss)")
                    at_note = "" if off == 0 else f" at offset {off}/{len(image)}"
                    return fail(f"no SMP server responding at {target}{at_note} after {tries} unanswered sends "
                                f"({el_pkt:.1f}s{err_note})")
                if time.monotonic() - last_progress > a.give_up:
                    if off == 0:
                        return fail(f"no SMP server responding at {target} after {a.give_up:.1f}s without progress")
                    return fail(f"gave up at {off}/{len(image)} against {target}: no progress for {a.give_up:.1f}s")
            if rsp.get("rc") or rsp.get("err"):
                return fail(f"the board refused the upload at {off}: {rsp}")
            new = rsp.get("off")
            if new is None:
                return fail(f"no offset in the reply at {off}: {rsp}")
            if new != off:
                last_progress = time.monotonic()
            elif time.monotonic() - last_progress > a.give_up:
                return fail(f"gave up at {off}/{len(image)} against {target}: offset stuck for {a.give_up:.1f}s")
            off = new
            el = time.monotonic() - t0
            print(f"\r  {off}/{len(image)} B  {100 * off / len(image):5.1f}%  {off / max(el, 1e-3) / 1000:5.1f} kB/s  "
                  f"{resends} resends", end="", flush=True)
            printed_progress = True
        el = time.monotonic() - t0
        print(f"\ndone: {len(image)} B in {el:.0f} s, {sends} requests, {resends} resends "
              f"({100 * resends / max(sends, 1):.1f}%), {len(stalls)} stalls{': ' + str(stalls) if stalls else ''}")
        return 0


if __name__ == "__main__":
    sys.exit(main())
