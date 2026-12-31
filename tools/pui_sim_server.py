#!/usr/bin/env python3
"""
PC Simulator BTGW WebSocket Server for testing the Generic Pebble Thin Client
(in QEMU Pebble emulator or automated protocol tests) and the PEX UI Builder
against the REAL C pui_core.c + pui_meter.c + anker_pui.c!

Features:
  - Compiles pex/modules/pebble_ui/pui_core.c + pui_meter.c + pex/modules/drivers/anker_pui.c
    into /tmp/libbtgw_pui_core.so (atomically via temp file + rename so concurrent instances
    never SIGBUS).
  - Strict attached-only multi-device architecture:
      * --capture-fixture (default ON when --live-host and --no-devices are omitted):
          - Anker slot 0: SOLIX C1000 (/anker/c1000_0, hero battery bar 82%, +245W)
          - Anker slot 1: Prime 160W (/anker/p160_1, 87.4W C1:65W C2:22W C3:0W,
            73-record 6-hour charging history graph with 5V/9V/20V phases & 0xFFFF idle C3)
          - Meter slot 0: KM003C (/meter/m_0, 9,000s 2.5h live USB-PD capture + 2 archived
            SD captures "20261229-091500" 45m & "20261228-210000" 2h10m)
          - Meter slot 1: KM001 (/meter/m_1, 1,800s 30m live capture at ~5.05V 0.85A)
      * --no-devices: boots with 0 attached devices (strict empty attached-only state).
      * --live-host <ip>: polls usb_meter.status, usb_meter.log_sessions, and
        usb_meter.log_query from a real BTGW board into /meter/m_<k>!
  - Simulated BLE Link Latency & Jitter (--latency-ms, --jitter-ms) using per-connection
    strict-FIFO ordered RX & TX delay queues (realistic RTT & pacing, NEVER reordered!).
  - Simulated Async SD Card MROL / Prime 160W 6h Read Latency (--sd-latency-ms) wired into
    pui_core_set_hist_req_slot_handler() -> pui_core_deliver_hist_window_slot() and
    anker_pui_set_dev_callbacks() -> anker_pui_feed_p160_hist().
  - Per-message RTT logging, wire frame byte-length tracking, >950 B TX budget warnings,
    and strict per-path channel-mask compliance assertions for /meter/m_* AND /anker/p160_*/graph!
"""
import argparse
import base64
import ctypes
import hashlib
import json
import math
import os
import queue
import random
import socket
import struct
import subprocess
import sys
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SO_PATH = "/tmp/libbtgw_pui_core.so"
WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

BLE_FRAME_WARN_BYTES = 950
PKJS_DROP_BYTES = 980

# Channel quantization full-scale limits (must match pui_core.c pui_core_quant_meter_ch)
CH_FULL_SCALE = (
    28000,   # 0: VBUS 0..28V  (mV)
    5000,    # 1: IBUS 0..5A   (mA)
    5000,    # 2: CC1  0..5V   (mV)
    5000,    # 3: CC2  0..5V   (mV)
    100000,  # 4: PWR  0..100W (mW)
)


def quant_meter_ch(ch: int, val: int) -> int:
    if ch < 0 or ch >= len(CH_FULL_SCALE):
        return 0
    if val <= 0:
        return 0
    q = (int(val) * 255) // CH_FULL_SCALE[ch]
    return 255 if q > 255 else q


def fmt_span_short(secs: int) -> str:
    secs = max(0, int(secs))
    if secs >= 3600:
        return f"{secs // 3600}h{(secs % 3600) // 60:02d}m"
    if secs >= 60:
        return f"{secs // 60}m{secs % 60:02d}s"
    return f"{secs}s"


def build_p160_6h_history_bytes(phase_shift: int = 0) -> bytes:
    """
    Generate 73 realistic 12-byte little-endian Prime 160W 5-minute history records (6h00m).
    Record layout: <6H (c1_mv, c1_ma, c2_mv, c2_ma, c3_mv, c3_ma); 0xFFFF = idle/disconnected.
    Covers 5V, 9V, and 20V charging phases plus 0xFFFF idle C3 intervals!
    """
    buf = bytearray()
    for i in range(73):
        k = i + phase_shift
        if i < 15:
            # -6h00m..-4h50m: 9V phone on C1 + 5V accessory on C2, C3 disconnected (0xFFFF)
            c1_mv = 9000
            c1_ma = 1800 + (k % 5) * 120
            c2_mv = 5000
            c2_ma = 1200 + (k % 4) * 150
            c3_mv, c3_ma = 0xFFFF, 0xFFFF
        elif i < 36:
            # -4h45m..-3h05m: 20V laptop burst on C1 + 9V fast charge on C2 + 5V watch on C3
            c1_mv = 20000
            c1_ma = 3600 + int(650 * math.sin(k * 0.35))
            c2_mv = 9000
            c2_ma = 2400 + (k % 6) * 110
            c3_mv = 5000
            c3_ma = 1900 + (k % 3) * 120
        elif i < 56:
            # -3h00m..-1h25m: 20V laptop CV taper on C1 + 9V tablet on C2, C3 idle (0xFFFF)
            frac = (i - 36) / 20.0
            c1_mv = 20000
            c1_ma = int(3500 - frac * 1100 + 180 * math.cos(k * 0.4))
            c2_mv = 9000
            c2_ma = 2100 + int(220 * math.sin(k * 0.25))
            c3_mv, c3_ma = 0xFFFF, 0xFFFF
        else:
            # -1h20m..now: Active 20V laptop (~65W) + 9V phone (~22.4W), C3 idle (0xFFFF)
            c1_mv = 20000
            c1_ma = 3150 + int(220 * math.sin(k * 0.5))
            c2_mv = 9000
            c2_ma = 2450 + int(110 * math.cos(k * 0.4))
            c3_mv, c3_ma = 0xFFFF, 0xFFFF
        buf.extend(struct.pack("<6H", c1_mv, c1_ma, c2_mv, c2_ma, c3_mv, c3_ma))
    return bytes(buf)


def build_so():
    c_src = os.path.join(ROOT, "pex/modules/pebble_ui/pui_core.c")
    meter_src = os.path.join(ROOT, "pex/modules/pebble_ui/pui_meter.c")
    anker_src = os.path.join(ROOT, "pex/modules/drivers/anker_pui.c")
    inc1 = os.path.join(ROOT, "pex/modules/pebble_ui")
    inc2 = os.path.join(ROOT, "pex/modules/drivers")
    pid = os.getpid()
    wrapper_c = f"/tmp/btgw_pui_so_wrap_{pid}.c"
    tmp_so = f"{SO_PATH}.{pid}"
    with open(wrapper_c, "w") as f:
        f.write(r"""
#include <stdlib.h>
#include <string.h>
#include "pui_core.h"
#include "pui_meter.h"
#include "anker_pui.h"

typedef int (*sim_py_act_fn)(const char *mod, const char *path, const char *params,
                             char *reply, size_t cap);
typedef int (*sim_anker_hist_req_fn)(uint8_t slot);

static pui_core_t           *g_st;
static anker_pui_t          *g_ap;
static uint32_t              g_sim_tick;
static sim_py_act_fn         g_py_act;
static sim_anker_hist_req_fn g_anker_hist_req;

static int sim_anker_bus(const char *op, const char *params, char *reply, size_t cap, void *ctx) {
    (void)ctx;
    return pui_core_dispatch(g_st, op, params, reply, cap);
}

static int sim_anker_set(const char *field, int32_t val, char *err, size_t cap, void *ctx) {
    (void)field; (void)val; (void)err; (void)cap; (void)ctx;
    return 0;
}

static int sim_anker_set_dev(uint8_t slot, const char *field, int32_t val,
                             char *err, size_t cap, void *ctx) {
    (void)slot; (void)field; (void)val; (void)err; (void)cap; (void)ctx;
    return 0; /* simulated C1000 & Prime 160W accept all setters immediately */
}

static int sim_anker_hist_req(uint8_t slot, void *ctx) {
    (void)ctx;
    if (g_anker_hist_req) {
        return g_anker_hist_req(slot);
    }
    return 0;
}

static int sim_core_act(const char *mod, const char *path, const char *params,
                        char *reply, size_t cap, void *ctx) {
    (void)ctx;
    if (strcmp(mod, "anker") == 0 && g_ap) {
        return anker_pui_handle_act(g_ap, params, reply, cap);
    }
    if (g_py_act) {
        return g_py_act(mod, path, params, reply, cap);
    }
    return -1;
}

void pui_wrap_set_py_act(sim_py_act_fn fn) {
    g_py_act = fn;
}

void pui_wrap_set_anker_hist_req(sim_anker_hist_req_fn fn) {
    g_anker_hist_req = fn;
}

void *pui_wrap_new(pui_emit_fn emit, int mount_anker) {
    g_st = (pui_core_t *)calloc(1, sizeof(pui_core_t));
    g_ap = (anker_pui_t *)calloc(1, sizeof(anker_pui_t));
    g_sim_tick = 0u;
    pui_core_init(g_st, emit, NULL, NULL);
    pui_core_set_act_handler(g_st, sim_core_act, NULL);
    anker_pui_init(g_ap, sim_anker_bus, sim_anker_set, NULL);
    anker_pui_set_dev_callbacks(g_ap, sim_anker_set_dev, sim_anker_hist_req, NULL);

    if (mount_anker) {
        /* Slot 0: SOLIX C1000 (82%, +245W net, standalone hero battery bar) */
        anker_pui_slot_configure(g_ap, 0u, ANKER_PUI_KIND_C1000, "AA:BB:CC:DD:EE:01", "SOLIX C1000");
        anker_pui_seed_demo(g_ap);
        g_ap->st.battery_pct = 82u;
        g_ap->st.ac_input_w = 310u;
        g_ap->st.solar_input_w = 120u;
        g_ap->st.total_input_w = 430u;
        g_ap->st.total_output_w = 185u; /* net +245W */
        g_ap->st.remaining_tenths_h = 23u; /* ~2h18m */
        g_ap->devs[0].c1000 = g_ap->st;
        anker_pui_slot_mount(g_ap, 0u);

        /* Slot 1: Prime 160W (87.4W, C1:65W C2:22W C3:0W, 73-rec 6h history) */
        anker_pui_seed_p160_demo(g_ap, 1u);
        anker_pui_slot_mount(g_ap, 1u);
    }
    return g_st;
}

void pui_wrap_feed_p160_hist(uint8_t slot, const uint8_t *raw12, uint16_t n_recs,
                             int is_first, int is_done) {
    if (g_ap) {
        anker_pui_feed_p160_hist(g_ap, slot, raw12, n_recs, is_first != 0, is_done != 0);
    }
}

int pui_wrap_dispatch(void *h, const char *op, const char *params, char *out, size_t cap) {
    return pui_core_dispatch((pui_core_t *)h, op, params, out, cap);
}

void pui_wrap_tick(void *h, uint32_t up_ms, uint32_t heap_pct, const char *wifi, int emit_p) {
    pui_core_tick((pui_core_t *)h, up_ms, heap_pct, wifi, emit_p != 0);
    if (!g_ap || !g_ap->any_mounted) return;
    g_sim_tick++;
    int d = (int)((g_sim_tick * 7u) % 24u) - 12;

    /* Slot 0: SOLIX C1000 live power ripple */
    if (g_ap->devs[0].mounted && g_ap->devs[0].kind == ANKER_PUI_KIND_C1000) {
        anker_c1000_state_t *s = &g_ap->devs[0].c1000;
        s->ac_input_w = (uint16_t)(310 + d);
        s->solar_input_w = (uint16_t)(120 + (d / 2));
        s->total_input_w = (uint16_t)(s->ac_input_w + s->solar_input_w);
        s->ac_output_w = s->ac_output_enabled ? (uint16_t)(120 - (d / 3)) : 0u;
        s->total_output_w = (uint16_t)(s->ac_output_w + s->pd1_w + s->pd2_w + s->car1_w);
        g_ap->st = *s;
        anker_pui_slot_record_sample(g_ap, 0u);
        anker_pui_slot_push_values(g_ap, 0u);
    }

    /* Slot 1: Prime 160W live wattage ripple (skip pushing while viewing 6h graph so zoom/pan stays intact) */
    if (g_ap->devs[1].mounted && g_ap->devs[1].kind == ANKER_PUI_KIND_P160) {
        anker_p160_state_t *p160 = &g_ap->devs[1].p160;
        p160->c1_ma = p160->c1_on ? (uint16_t)(3250 + d * 4) : 0u;
        p160->c1_mw = p160->c1_on ? (((uint32_t)p160->c1_mv * p160->c1_ma) / 1000u) : 0u;
        p160->c2_ma = p160->c2_on ? (uint16_t)(2490 - d * 3) : 0u;
        p160->c2_mw = p160->c2_on ? (((uint32_t)p160->c2_mv * p160->c2_ma) / 1000u) : 0u;
        p160->c3_mw = 0u;
        p160->total_mw = p160->c1_mw + p160->c2_mw + p160->c3_mw;
        p160->total_w_tenths = (uint16_t)((p160->total_mw + 50u) / 100u);
        if (strncmp(g_st->active_path, "/anker/p160_1/graph", 19) != 0) {
            anker_pui_slot_push_values(g_ap, 1u);
        }
    }
}
""")
    cmd = [
        "gcc", "-O1", "-shared", "-fPIC",
        f"-I{inc1}", f"-I{inc2}",
        c_src, meter_src, anker_src, wrapper_c,
        "-o", tmp_so,
    ]
    try:
        subprocess.check_call(cmd)
        os.replace(tmp_so, SO_PATH)
    finally:
        for p in (wrapper_c, tmp_so):
            if p != SO_PATH and os.path.exists(p):
                try:
                    os.unlink(p)
                except OSError:
                    pass
    return ctypes.CDLL(SO_PATH)


EMIT_CB = ctypes.CFUNCTYPE(None, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p)
PY_ACT_CB = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p, ctypes.c_size_t
)
ANKER_HIST_REQ_CB = ctypes.CFUNCTYPE(ctypes.c_int, ctypes.c_uint8)
HIST_REQ_SLOT_CB = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_uint8, ctypes.c_uint32, ctypes.c_uint16, ctypes.c_uint8, ctypes.c_uint8, ctypes.c_void_p
)
SESS_REQ_SLOT_CB = ctypes.CFUNCTYPE(None, ctypes.c_void_p, ctypes.c_uint8, ctypes.c_void_p)
SESS_SEL_SLOT_CB = ctypes.CFUNCTYPE(
    ctypes.c_int, ctypes.c_void_p, ctypes.c_uint8, ctypes.c_int32, ctypes.c_void_p, ctypes.c_size_t, ctypes.c_void_p
)


class PuiSessRow(ctypes.Structure):
    _fields_ = [
        ("title", ctypes.c_char * 24),
        ("sub", ctypes.c_char * 28),
        ("badge", ctypes.c_char * 10),
        ("badge_col", ctypes.c_uint8),
        ("act_id", ctypes.c_int32),
        ("open_path", ctypes.c_char * 40),
    ]


# ---- Raw RFC 6455 WebSocket helpers (server + client) ----

def ws_send(sock, text: str) -> int:
    data = text.encode("utf-8")
    hdr = bytearray([0x81])
    n = len(data)
    if n < 126:
        hdr.append(n)
    elif n < 65536:
        hdr.append(126)
        hdr.extend(struct.pack("!H", n))
    else:
        hdr.append(127)
        hdr.extend(struct.pack("!Q", n))
    sock.sendall(bytes(hdr) + data)
    return n


def ws_recv(sock):
    def read_exact(n):
        buf = bytearray()
        while len(buf) < n:
            chunk = sock.recv(n - len(buf))
            if not chunk:
                return None
            buf.extend(chunk)
        return bytes(buf)

    h = read_exact(2)
    if not h:
        return None
    op = h[0] & 0x0F
    masked = (h[1] & 0x80) != 0
    ln = h[1] & 0x7F
    if ln == 126:
        b = read_exact(2)
        if not b:
            return None
        ln = struct.unpack("!H", b)[0]
    elif ln == 127:
        b = read_exact(8)
        if not b:
            return None
        ln = struct.unpack("!Q", b)[0]
    mask = read_exact(4) if masked else b""
    pay = read_exact(ln) if ln else b""
    if pay is None:
        return None
    if masked:
        pay = bytes(pay[i] ^ mask[i & 3] for i in range(len(pay)))
    if op == 8:
        return None
    if op == 9:
        sock.sendall(bytes([0x8A, 0]))
        return ""
    if op == 10:
        return ""
    return pay.decode("utf-8", errors="replace")


# ---- Strict-FIFO Ordered Delay Queue (preserves order under jitter!) ----

class OrderedDelayQueue:
    """
    Per-connection FIFO queue simulating BLE link latency + jitter.
    Each enqueued item gets:
        delay_s = max(0.0, base_ms + uniform(-jitter_ms, +jitter_ms)) / 1000.0
        deliver_at = max(self._last_deliver_at, now + delay_s)
    Because deliver_at is monotonically non-decreasing, frames NEVER reorder!
    """

    def __init__(self, base_ms: float, jitter_ms: float, on_deliver, name: str = "q"):
        self.base_ms = max(0.0, float(base_ms))
        self.jitter_ms = max(0.0, float(jitter_ms))
        self._on_deliver = on_deliver
        self._q = queue.Queue()
        self._lock = threading.Lock()
        self._last_deliver_at = 0.0
        self._closed = False
        self._rng = random.Random()
        self._thread = threading.Thread(target=self._run, name=name, daemon=True)
        self._thread.start()

    def put(self, item):
        now = time.monotonic()
        with self._lock:
            if self._closed:
                return
            if self.base_ms <= 0.0 and self.jitter_ms <= 0.0:
                deliver_at = now
            else:
                j = self._rng.uniform(-self.jitter_ms, self.jitter_ms) if self.jitter_ms > 0.0 else 0.0
                delay_s = max(0.0, (self.base_ms + j) / 1000.0)
                deliver_at = max(self._last_deliver_at, now + delay_s)
            self._last_deliver_at = deliver_at
        self._q.put((deliver_at, item))

    def close(self):
        with self._lock:
            if self._closed:
                return
            self._closed = True
        self._q.put(None)

    def _run(self):
        while True:
            entry = self._q.get()
            if entry is None:
                return
            deliver_at, item = entry
            rem = deliver_at - time.monotonic()
            if rem > 0.0005:
                time.sleep(rem)
            if self._closed:
                return
            try:
                self._on_deliver(item)
            except Exception:
                return


# ---- Multi-Hour Realistic USB-PD Recorded-Capture Fixture Store ----

class CaptureSession:
    """One recorded USB meter session at 1 Hz resolution across 5 quantized channels."""

    def __init__(self, session_id: str, label: str, model: str, serial: str,
                 is_live: bool, ch_data: list, latest_mv5: tuple,
                 energy_mwh: int, charge_mah: int, live_profile: str = "pd20v"):
        self.session_id = session_id
        self.label = label
        self.model = model
        self.serial = serial
        self.is_live = is_live
        self.live_profile = live_profile
        # 5 bytearrays (len = duration in seconds): [0]=VBUS, [1]=IBUS, [2]=CC1, [3]=CC2, [4]=PWR
        self.ch = [bytearray(c) for c in ch_data]
        self.vbus_mv, self.ibus_ma, self.cc1_mv, self.cc2_mv, self.pwr_mw = latest_mv5
        self.energy_mwh = int(energy_mwh)
        self.charge_mah = int(charge_mah)
        self.live_seq = 0
        self._proxy_total_s = None

    @property
    def total_s(self) -> int:
        if self._proxy_total_s is not None:
            return int(self._proxy_total_s)
        return len(self.ch[0])

    def append_physical(self, vbus_mv: int, ibus_ma: int, cc1_mv: int, cc2_mv: int, pwr_mw: int):
        self.vbus_mv = int(vbus_mv)
        self.ibus_ma = int(ibus_ma)
        self.cc1_mv = int(cc1_mv)
        self.cc2_mv = int(cc2_mv)
        self.pwr_mw = int(pwr_mw)
        self.ch[0].append(quant_meter_ch(0, self.vbus_mv))
        self.ch[1].append(quant_meter_ch(1, self.ibus_ma))
        self.ch[2].append(quant_meter_ch(2, self.cc1_mv))
        self.ch[3].append(quant_meter_ch(3, self.cc2_mv))
        self.ch[4].append(quant_meter_ch(4, self.pwr_mw))
        self.energy_mwh += self.pwr_mw // 3600
        self.charge_mah += self.ibus_ma // 3600

    def next_live_sample(self) -> tuple:
        """Produce next realistic 1 Hz live sample matching this meter's load profile."""
        self.live_seq += 1
        t = self.total_s
        if self.live_profile == "usb5v":
            # KM001 5V ~0.85A USB peripheral / SBC load with gentle pulses
            pulse = 180 if ((t % 29) < 8) else 0
            ripple = int(75 * math.sin(t * 0.17) + 40 * math.cos(t * 0.06))
            ibus = max(450, min(1400, 820 + pulse + ripple))
            vbus = max(4880, min(5150, 5090 - (ibus * 45) // 1000))
            cc1 = 1240 + int(20 * math.sin(t * 0.05))
            cc2 = 45
            pwr = (vbus * ibus) // 1000
            return (vbus, ibus, cc1, cc2, pwr)

        # KM003C 20V laptop + peripheral load variation around 20V / 1.45..2.35A
        burst = 450 if ((t % 47) < 12) else 0
        ripple = int(180 * math.sin(t * 0.13) + 95 * math.cos(t * 0.041))
        ibus = max(650, min(3200, 1650 + burst + ripple))
        vbus = max(19400, min(20300, 20180 - (ibus * 140) // 1000))
        cc1 = 1780 + int(35 * math.sin(t * 0.07))
        cc2 = 3190 + int(25 * math.cos(t * 0.05))
        pwr = (vbus * ibus) // 1000
        return (vbus, ibus, cc1, cc2, pwr)

    def tail_quant(self, max_n: int = 1024) -> list:
        n = min(max_n, self.total_s)
        if n <= 0:
            return [b""] * 5
        return [bytes(c[-n:]) for c in self.ch]

    def slice_window(self, end_age_s: int, stride_s: int, max_pts: int):
        """
        Slice `n_pts` averaged points ending at `end_age_s` seconds behind the session's
        newest sample with step `stride_s`. Exact 1:1 match with pui_core.c meter_slice_chan!
        Returns (actual_end_age, n_pts, [bytes_ch0..bytes_ch4]).
        """
        n_total = self.total_s
        if n_total == 0 or max_pts <= 0:
            return (0, 0, [b""] * 5)
        stride = max(1, int(stride_s))
        end_age = max(0, int(end_age_s))
        if end_age >= n_total:
            end_age = n_total - 1
        avail = n_total - end_age
        n_pts = avail // stride
        if n_pts == 0 and avail > 0:
            n_pts = 1
        if n_pts > max_pts:
            n_pts = max_pts

        out = [bytearray(n_pts) for _ in range(5)]
        for i in range(n_pts):
            bucket_newest_age = end_age + (n_pts - 1 - i) * stride
            hi = n_total - 1 - bucket_newest_age
            lo = hi - stride + 1
            if lo < 0:
                lo = 0
            cnt = hi - lo + 1
            if cnt <= 1:
                for ch_i in range(5):
                    out[ch_i][i] = self.ch[ch_i][hi]
            else:
                for ch_i in range(5):
                    seg = self.ch[ch_i][lo : hi + 1]
                    out[ch_i][i] = sum(seg) // cnt
        return (end_age, n_pts, [bytes(b) for b in out])


def _gen_live_9000s_session() -> CaptureSession:
    """
    KM003C 2.5-hour (9,000s) realistic USB-PD capture with visually distinct phases:
      0..900s     (-2h30m..-2h15m): 5V idle standby (5.05V, 0.12A, CC1=0.42V, CC2=0.05V)
      900..1200s  (-2h15m..-2h10m): USB-PD negotiation ramp (5V->9V->15V->20V, CC1/CC2 steps)
      1200..3600s (-2h10m..-1h30m): 9V/2.2A phone fast charge (~20W)
      3600..6600s (-1h30m..-40m):   20V/3.1A laptop charge (~62W, bursts to 3.8A, VCONN 3.25V)
      6600..7976s (-40m..-17m04s):  CV taper 20.05V, 3.0A -> 1.45A
      7976..9000s (last 1024s RAM): active laptop + peripheral load bursts (19.7-20.1V, 1.35-2.45A)
    """
    total = 9000
    ch = [bytearray(total) for _ in range(5)]
    energy_mws = 0
    charge_mas = 0
    last_mv5 = (20000, 1500, 1780, 3190, 30000)

    for t in range(total):
        if t < 900:
            vbus = 5050 + int(18 * math.sin(t * 0.05))
            ibus = 120 + int(25 * math.sin(t * 0.09))
            cc1 = 420 + int(15 * math.cos(t * 0.04))
            cc2 = 50
        elif t < 1200:
            dt = t - 900
            if dt < 75:
                vbus, ibus, cc1, cc2 = 5080, 480, 1620, 110
            elif dt < 150:
                vbus, ibus, cc1, cc2 = 9050, 1450, 1680, 180
            elif dt < 225:
                vbus, ibus, cc1, cc2 = 15020, 1900, 1750, 3100
            else:
                vbus, ibus, cc1, cc2 = 19950, 2100, 1820, 3240
            cc1 += 180 if (dt % 17) < 4 else 0
            vbus += int(30 * math.sin(dt * 0.3))
        elif t < 3600:
            dt = t - 1200
            thermal = int(180 * math.sin(dt * 0.008))
            ibus = 2180 + thermal + int(65 * math.cos(dt * 0.07))
            vbus = 9120 - (ibus * 35) // 1000
            cc1 = 1710 + int(25 * math.sin(dt * 0.03))
            cc2 = 120 + int(15 * math.cos(dt * 0.02))
        elif t < 6600:
            dt = t - 3600
            burst = 680 if (dt % 180) < 42 else 0
            ibus = 3080 + burst + int(140 * math.sin(dt * 0.025))
            vbus = 20120 - (ibus * 55) // 1000
            cc1 = 1850 + int(30 * math.sin(dt * 0.04))
            cc2 = 3250 + int(25 * math.cos(dt * 0.03))
        elif t < 7976:
            frac = (t - 6600) / float(7976 - 6600)
            ibus = int(3000 - frac * 1550 + 90 * math.sin(t * 0.06))
            vbus = 20080 - (ibus * 45) // 1000
            cc1 = 1800 + int(20 * math.sin(t * 0.05))
            cc2 = 3210 + int(20 * math.cos(t * 0.04))
        else:
            burst = 520 if ((t % 47) < 12) else 0
            ibus = 1580 + burst + int(210 * math.sin(t * 0.09) + 110 * math.cos(t * 0.037))
            vbus = 20160 - (ibus * 130) // 1000
            cc1 = 1780 + int(30 * math.sin(t * 0.07))
            cc2 = 3185 + int(22 * math.cos(t * 0.05))

        vbus = max(0, min(28000, vbus))
        ibus = max(0, min(5000, ibus))
        cc1 = max(0, min(5000, cc1))
        cc2 = max(0, min(5000, cc2))
        pwr = (vbus * ibus) // 1000

        ch[0][t] = quant_meter_ch(0, vbus)
        ch[1][t] = quant_meter_ch(1, ibus)
        ch[2][t] = quant_meter_ch(2, cc1)
        ch[3][t] = quant_meter_ch(3, cc2)
        ch[4][t] = quant_meter_ch(4, pwr)
        energy_mws += pwr
        charge_mas += ibus
        last_mv5 = (vbus, ibus, cc1, cc2, pwr)

    return CaptureSession(
        session_id="20261229-143000",
        label="Live Capture",
        model="KM003C",
        serial="KM3C-SIM01",
        is_live=True,
        ch_data=ch,
        latest_mv5=last_mv5,
        energy_mwh=energy_mws // 3600,
        charge_mah=charge_mas // 3600,
        live_profile="pd20v",
    )


def _gen_km001_1800s_session() -> CaptureSession:
    """KM001 30-minute (1,800s) live USB-A capture at ~5.05V 0.85A (~4.3W)."""
    total = 1800
    ch = [bytearray(total) for _ in range(5)]
    energy_mws = 0
    charge_mas = 0
    last_mv5 = (5050, 850, 1240, 45, 4292)

    for t in range(total):
        if t < 450:
            ibus = 620 + int(90 * math.sin(t * 0.08))
            vbus = 5080 - (ibus * 35) // 1000
        elif t < 1200:
            pulse = 240 if (t % 35) < 10 else 0
            ibus = 900 + pulse + int(110 * math.sin(t * 0.05))
            vbus = 5090 - (ibus * 42) // 1000
        else:
            pulse = 180 if (t % 29) < 8 else 0
            ibus = 820 + pulse + int(75 * math.sin(t * 0.17) + 40 * math.cos(t * 0.06))
            vbus = 5090 - (ibus * 45) // 1000
        cc1 = 1240 + int(20 * math.sin(t * 0.05))
        cc2 = 45
        vbus = max(0, min(28000, vbus))
        ibus = max(0, min(5000, ibus))
        pwr = (vbus * ibus) // 1000

        ch[0][t] = quant_meter_ch(0, vbus)
        ch[1][t] = quant_meter_ch(1, ibus)
        ch[2][t] = quant_meter_ch(2, cc1)
        ch[3][t] = quant_meter_ch(3, cc2)
        ch[4][t] = quant_meter_ch(4, pwr)
        energy_mws += pwr
        charge_mas += ibus
        last_mv5 = (vbus, ibus, cc1, cc2, pwr)

    return CaptureSession(
        session_id="20261229-151500",
        label="Live Capture",
        model="KM001",
        serial="KM01-SIM02",
        is_live=True,
        ch_data=ch,
        latest_mv5=last_mv5,
        energy_mwh=energy_mws // 3600,
        charge_mah=charge_mas // 3600,
        live_profile="usb5v",
    )


def _gen_archive_45m_session() -> CaptureSession:
    """45-minute (2,700s) archived SD capture: 5V -> 9V -> 15V tablet PD charge + taper."""
    total = 2700
    ch = [bytearray(total) for _ in range(5)]
    energy_mws = 0
    charge_mas = 0
    last_mv5 = (15000, 420, 1690, 90, 6300)

    for t in range(total):
        if t < 300:
            vbus, ibus, cc1, cc2 = 5040, 350, 900, 60
        elif t < 1050:
            ibus = 2480 + int(110 * math.sin(t * 0.05))
            vbus = 9060 - (ibus * 30) // 1000
            cc1, cc2 = 1660, 85
        elif t < 2100:
            ibus = 1980 + int(130 * math.cos(t * 0.04))
            vbus = 15040 - (ibus * 40) // 1000
            cc1, cc2 = 1710, 95
        else:
            frac = (t - 2100) / 600.0
            ibus = int(1950 - frac * 1530 + 40 * math.sin(t * 0.08))
            vbus = 15060
            cc1, cc2 = 1690, 90
        pwr = (vbus * ibus) // 1000
        ch[0][t] = quant_meter_ch(0, vbus)
        ch[1][t] = quant_meter_ch(1, ibus)
        ch[2][t] = quant_meter_ch(2, cc1)
        ch[3][t] = quant_meter_ch(3, cc2)
        ch[4][t] = quant_meter_ch(4, pwr)
        energy_mws += pwr
        charge_mas += ibus
        last_mv5 = (vbus, ibus, cc1, cc2, pwr)

    return CaptureSession(
        session_id="20261229-091500",
        label="20261229-091500",
        model="KM003C",
        serial="KM3C-SIM01",
        is_live=False,
        ch_data=ch,
        latest_mv5=last_mv5,
        energy_mwh=energy_mws // 3600,
        charge_mah=charge_mas // 3600,
    )


def _gen_archive_2h10m_session() -> CaptureSession:
    """2h 10m (7,800s) archived SD capture: overnight 20V -> 12V -> 5V staircase."""
    total = 7800
    ch = [bytearray(total) for _ in range(5)]
    energy_mws = 0
    charge_mas = 0
    last_mv5 = (5020, 480, 450, 40, 2410)

    for t in range(total):
        if t < 3200:
            ibus = 2820 + int(160 * math.sin(t * 0.02))
            vbus = 20020 - (ibus * 50) // 1000
            cc1, cc2 = 1830, 3220
        elif t < 5800:
            ibus = 2020 + int(120 * math.cos(t * 0.03))
            vbus = 12040 - (ibus * 40) // 1000
            cc1, cc2 = 1720, 2980
        else:
            frac = (t - 5800) / 2000.0
            ibus = int(1200 - frac * 720 + 35 * math.sin(t * 0.06))
            vbus = 5030
            cc1, cc2 = 460, 40
        pwr = (vbus * ibus) // 1000
        ch[0][t] = quant_meter_ch(0, vbus)
        ch[1][t] = quant_meter_ch(1, ibus)
        ch[2][t] = quant_meter_ch(2, cc1)
        ch[3][t] = quant_meter_ch(3, cc2)
        ch[4][t] = quant_meter_ch(4, pwr)
        energy_mws += pwr
        charge_mas += ibus
        last_mv5 = (vbus, ibus, cc1, cc2, pwr)

    return CaptureSession(
        session_id="20261228-210000",
        label="20261228-210000",
        model="KM003C",
        serial="KM3C-SIM01",
        is_live=False,
        ch_data=ch,
        latest_mv5=last_mv5,
        energy_mwh=energy_mws // 3600,
        charge_mah=charge_mas // 3600,
    )


# ---- Live Fruit Jam BTGW WebSocket Proxy (--live-host <ip>) ----

class LiveWsClient:
    """Minimal stdlib RFC 6455 client for talking to a real BTGW /ws endpoint."""

    def __init__(self, host: str, port: int = 80, path: str = "/ws", timeout: float = 5.0):
        self.sock = socket.create_connection((host, port), timeout=timeout)
        self.sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
        self.sock.settimeout(timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode())
        hdr = b""
        while b"\r\n\r\n" not in hdr and len(hdr) < 8192:
            c = self.sock.recv(1)
            if not c:
                raise RuntimeError("WS closed during handshake")
            hdr += c
        if b"101" not in hdr.split(b"\r\n")[0]:
            raise RuntimeError(f"WS upgrade refused: {hdr.split(b'\\r\\n')[0]!r}")
        self._buf = b""
        self._next_id = 1
        self._lock = threading.Lock()

    def _need(self, n: int) -> bytes:
        while len(self._buf) < n:
            chunk = self.sock.recv(max(4096, n - len(self._buf)))
            if not chunk:
                raise RuntimeError("WS peer closed")
            self._buf += chunk
        out = self._buf[:n]
        self._buf = self._buf[n:]
        return out

    def send_json(self, obj: dict):
        p = json.dumps(obj, separators=(",", ":")).encode("utf-8")
        m = os.urandom(4)
        n = len(p)
        if n < 126:
            hdr = bytes([0x81, 0x80 | n])
        elif n < 65536:
            hdr = bytes([0x81, 0x80 | 126]) + struct.pack("!H", n)
        else:
            hdr = bytes([0x81, 0x80 | 127]) + struct.pack("!Q", n)
        self.sock.sendall(hdr + m + bytes(b ^ m[i & 3] for i, b in enumerate(p)))

    def recv_text(self, timeout: float = 4.0):
        self.sock.settimeout(timeout)
        while True:
            h = self._need(2)
            op = h[0] & 0x0F
            masked = (h[1] & 0x80) != 0
            ln = h[1] & 0x7F
            if ln == 126:
                ln = struct.unpack("!H", self._need(2))[0]
            elif ln == 127:
                ln = struct.unpack("!Q", self._need(8))[0]
            mask = self._need(4) if masked else b""
            pay = self._need(ln) if ln else b""
            if masked:
                pay = bytes(pay[i] ^ mask[i & 3] for i in range(len(pay)))
            if op == 8:
                raise RuntimeError("WS close frame")
            if op == 9:
                m = os.urandom(4)
                self.sock.sendall(bytes([0x8A, 0x80]) + m)
                continue
            if op == 1:
                return pay.decode("utf-8", errors="replace")

    def call(self, op: str, params: dict = None, timeout: float = 5.0) -> dict:
        with self._lock:
            rid = self._next_id
            self._next_id += 1
            self.send_json({"id": rid, "op": op, "params": params or {}})
            deadline = time.monotonic() + timeout
            while True:
                rem = deadline - time.monotonic()
                if rem <= 0:
                    raise TimeoutError(f"Live RPC {op} timed out")
                txt = self.recv_text(timeout=rem)
                try:
                    msg = json.loads(txt)
                except Exception:
                    continue
                if msg.get("id") == rid:
                    if not msg.get("ok"):
                        raise RuntimeError(f"Live RPC {op} failed: {msg.get('error')}")
                    return msg.get("result") or {}

    def close(self):
        try:
            self.sock.close()
        except OSError:
            pass


class LiveFruitJamProxy:
    """
    Polls real usb_meter.status, usb_meter.log_sessions, and usb_meter.log_query
    from a live BTGW Fruit Jam board and feeds real USB meter data into slot 0 of pui_core!
    """

    def __init__(self, host: str, port: int, server: "PuiSimServer"):
        self.host = host
        self.port = port
        self.server = server
        self.ws = None
        self.serial = ""
        self.model = "KM003C"
        self.ch_idx = {"vbus": 0, "ibus": 1, "cc1": 4, "cc2": 5}
        self.ch_scale = [(1, 1000000)] * 8
        self.sessions = []
        self.active_session_id = ""
        self.active_t_start_us = 0
        self.active_t_end_us = 0
        self._stop = False

    def _connect(self):
        if self.ws:
            self.ws.close()
            self.ws = None
        self.ws = LiveWsClient(self.host, self.port, "/ws", timeout=5.0)
        print(f"[pui_sim] Live proxy connected to ws://{self.host}:{self.port}/ws", flush=True)

    def _raw_to_5ch(self, vals: list) -> tuple:
        def to_milli(idx):
            if idx < 0 or idx >= len(vals):
                return 0
            num, den = self.ch_scale[idx] if idx < len(self.ch_scale) else (1, 1000000)
            if den <= 0:
                den = 1000000
            return abs(int(vals[idx]) * num * 1000 // den)

        vbus_mv = to_milli(self.ch_idx["vbus"])
        ibus_ma = to_milli(self.ch_idx["ibus"])
        cc1_mv = to_milli(self.ch_idx["cc1"])
        cc2_mv = to_milli(self.ch_idx["cc2"])
        pwr_mw = (vbus_mv * ibus_ma) // 1000
        return (vbus_mv, ibus_ma, cc1_mv, cc2_mv, pwr_mw)

    def _decode_log_query_rows(self, res: dict) -> list:
        b64 = res.get("b64") or ""
        n = int(res.get("n") or 0)
        if not b64 or n <= 0:
            return []
        raw = base64.b64decode(b64)
        fmt = int(res.get("fmt") or 1)
        n_ch = int(res.get("n_ch") or 2)
        stride = int(res.get("stride") or 0)
        rows = []

        if fmt == 4:
            ch_mask = int(res.get("ch_mask") or ((1 << n_ch) - 1))
            q_base = res.get("q_base") or [0] * n_ch
            q_step = res.get("q_step") or [1] * n_ch
            sel_ch = [c for c in range(8) if ch_mask & (1 << c)][:n_ch]
            rec_sz = stride if stride > 0 else (3 + 2 * n_ch + 4 * int(res.get("minmax_ch") or 0))
            for i in range(n):
                off = i * rec_sz
                if off + 3 + 2 * n_ch > len(raw):
                    break
                vals = [0] * 8
                p = off + 3
                for s_i, c_i in enumerate(sel_ch):
                    mq = struct.unpack_from("<H", raw, p + 2 * s_i)[0]
                    vals[c_i] = int(q_base[s_i]) + mq * int(q_step[s_i])
                mv5 = self._raw_to_5ch(vals)
                rows.append(tuple(quant_meter_ch(c, mv5[c]) for c in range(5)))
        else:
            hdr_sz = 2 if fmt == 2 else 12
            rec_sz = stride if stride > 0 else (hdr_sz + 4 * n_ch)
            for i in range(n):
                off = i * rec_sz
                if off + hdr_sz + 4 * n_ch > len(raw):
                    break
                vals = list(struct.unpack_from(f"<{n_ch}i", raw, off + hdr_sz))
                mv5 = self._raw_to_5ch(vals)
                rows.append(tuple(quant_meter_ch(c, mv5[c]) for c in range(5)))
        return rows

    def query_window(self, session_id: str, end_age_s: int, stride_s: int, n_pts: int):
        if not self.ws or not self.serial:
            return None
        t_end_us = self.active_t_end_us
        t_start_us = self.active_t_start_us
        for s in self.sessions:
            if s.get("session_id") == session_id:
                t_start_us = int(s.get("t_start_us") or t_start_us)
                t_end_us = int(s.get("t_end_us") or t_end_us)
                break
        if t_end_us <= 0:
            return None
        q_end = max(t_start_us, t_end_us - int(end_age_s) * 1_000_000)
        q_start = max(t_start_us, q_end - int(n_pts) * max(1, int(stride_s)) * 1_000_000)
        tier = "t1m" if stride_s >= 60 else ("t10s" if stride_s >= 10 else "t1s")
        res = self.ws.call("usb_meter.log_query", {
            "serial": self.serial,
            "session_id": session_id or self.active_session_id,
            "t_start_us": q_start,
            "t_end_us": q_end,
            "target_points": max(1, int(n_pts)),
            "tier": tier,
            "ch_mask": 0x3F,
        }, timeout=4.0)
        rows = self._decode_log_query_rows(res)
        if not rows:
            return None
        chs = [bytes(r[c] for r in rows) for c in range(5)]
        return (len(rows), chs)

    def _poll_once(self, initial: bool = False):
        st = self.ws.call("usb_meter.status", {}, timeout=4.0)
        meters = st.get("meters") or []
        if not meters:
            return
        m = meters[0]
        self.serial = m.get("serial") or self.serial
        self.model = m.get("model") or self.model
        chs = m.get("channels") or []
        for idx, c in enumerate(chs[:8]):
            cid = (c.get("id") or "").lower()
            if cid in self.ch_idx:
                self.ch_idx[cid] = idx
            self.ch_scale[idx] = (int(c.get("scale_num") or 1), int(c.get("scale_den") or 1000000))

        latest = m.get("latest") or {}
        vals = latest.get("values") or []
        mv5 = self._raw_to_5ch(vals)
        t_start = int(m.get("log_t_start_us") or 0)
        t_now = int(latest.get("ts_us") or 0)
        if t_now > t_start > 0:
            self.active_t_start_us = t_start
            self.active_t_end_us = t_now
        sid = m.get("log_session_id") or (st.get("log") or {}).get("active_session") or ""
        if sid:
            self.active_session_id = sid
        total_s = max(1, (self.active_t_end_us - self.active_t_start_us) // 1_000_000) if self.active_t_end_us > self.active_t_start_us else 1
        energy_mwh = abs(int(m.get("energy_nwh") or 0)) // 1_000_000
        charge_mah = abs(int(m.get("charge_nah") or 0)) // 1_000_000
        sps = int(m.get("sps") or 1)
        streaming = bool(m.get("streaming", True))

        if initial:
            try:
                sres = self.ws.call("usb_meter.log_sessions", {}, timeout=4.0)
                self.sessions = sres.get("sessions") or []
            except Exception as e:
                print(f"[pui_sim] Live log_sessions err: {e}", flush=True)
            tail = None
            try:
                tail = self.query_window(self.active_session_id, 0, 1, 1024)
            except Exception as e:
                print(f"[pui_sim] Live initial tail query err: {e}", flush=True)
            self.server.apply_live_proxy_init(
                self.model, self.serial, total_s, sps, streaming,
                energy_mwh, charge_mah, mv5, tail, self.sessions,
            )
        else:
            self.server.apply_live_proxy_sample(
                self.model, self.serial, total_s, sps, streaming,
                energy_mwh, charge_mah, mv5,
            )

    def start(self):
        threading.Thread(target=self._loop, name="live-proxy", daemon=True).start()

    def _loop(self):
        initial = True
        backoff = 1.0
        while not self._stop:
            try:
                if self.ws is None:
                    self._connect()
                    initial = True
                    backoff = 1.0
                self._poll_once(initial=initial)
                initial = False
                time.sleep(1.0)
            except Exception as e:
                print(f"[pui_sim] Live proxy error ({self.host}:{self.port}): {e}", flush=True)
                if self.ws:
                    self.ws.close()
                    self.ws = None
                time.sleep(backoff)
                backoff = min(backoff * 2.0, 8.0)


# ---- Per-Client Connection Wrapper ----

class ClientConn:
    def __init__(self, sock, addr, server: "PuiSimServer"):
        self.sock = sock
        self.addr = addr
        self.server = server
        self.sub_pui = False
        self.closed = False
        half_lat = server.latency_ms * 0.5
        half_jit = server.jitter_ms * 0.5
        self.tx_q = OrderedDelayQueue(half_lat, half_jit, self._do_tx, name=f"tx-{addr[1]}")
        self.rx_q = OrderedDelayQueue(half_lat, half_jit, self._do_rx, name=f"rx-{addr[1]}")

    def enqueue_rx(self, txt: str, recv_ts: float):
        if self.closed:
            return
        self.rx_q.put((txt, recv_ts))

    def enqueue_tx(self, frame: str, meta: dict = None):
        if self.closed:
            return
        self.tx_q.put((frame, meta or {}))

    def _do_rx(self, item):
        txt, recv_ts = item
        self.server._process_client_msg(self, txt, recv_ts)

    def _do_tx(self, item):
        frame, meta = item
        if self.closed:
            return
        self.server._inspect_outgoing_frame(frame, meta)
        try:
            n_bytes = ws_send(self.sock, frame)
        except Exception:
            self.close()
            return
        self.server._record_tx_metrics(n_bytes, meta)

    def close(self):
        if self.closed:
            return
        self.closed = True
        self.rx_q.close()
        self.tx_q.close()
        self.server._drop_client(self)
        try:
            self.sock.close()
        except Exception:
            pass


# ---- Graph Path Helpers for Channel-Mask Compliance Monitor ----

def _is_meter_graph_path(path: str) -> bool:
    return (
        isinstance(path, str)
        and len(path) == 10
        and path.startswith("/meter/m_")
        and path[9].isdigit()
    )


def _is_p160_graph_path(path: str) -> bool:
    return (
        isinstance(path, str)
        and path.startswith("/anker/p160_")
        and path.endswith("/graph")
        and len(path) == 19
        and path[12].isdigit()
    )


def _is_c1000_graph_path(path: str) -> bool:
    return (
        isinstance(path, str)
        and path.startswith("/anker/c1000_")
        and path.endswith("/graph")
        and len(path) == 20
        and path[13].isdigit()
    )


def _is_monitored_graph_path(path: str) -> bool:
    return _is_meter_graph_path(path) or _is_p160_graph_path(path) or _is_c1000_graph_path(path)


def _default_gmask_for_path(path: str) -> int:
    if _is_c1000_graph_path(path):
        return 0x07
    return 0x03


# ---- Main PUI Simulator Server ----

class PuiSimServer:
    def __init__(
        self,
        host: str = "127.0.0.1",
        port: int = 8765,
        latency_ms: int = 0,
        jitter_ms: int = 0,
        sd_latency_ms: int = 35,
        live_host: str = None,
        live_port: int = 80,
        capture_fixture: bool = True,
        no_devices: bool = False,
        verbose: bool = False,
    ):
        self.host = host
        self.port = int(port)
        self.latency_ms = max(0, int(latency_ms))
        self.jitter_ms = max(0, int(jitter_ms))
        self.sd_latency_ms = max(0, int(sd_latency_ms))
        self.no_devices = bool(no_devices)
        self.live_host = None if self.no_devices else live_host
        self.live_port = int(live_port)
        self.use_fixture = (not self.no_devices) and bool(capture_fixture) and not bool(self.live_host)
        self.verbose = bool(verbose)

        self.lib = build_so()
        self._bind_ctypes()

        self.lock = threading.Lock()
        self.clients = {}  # sock -> ClientConn
        self.t0 = time.monotonic()
        self.layout_path = "/tmp/pui_sim_layout.json"

        # Telemetry & compliance counters
        self.stats_lock = threading.Lock()
        self.stats = {
            "rx_msgs": 0,
            "tx_msgs": 0,
            "max_frame_bytes": 0,
            "tx_oversize_warnings": 0,
            "tx_pkjs_drop_risk": 0,
            "mask_violations": 0,
            "sd_fetches": 0,
            "p160_hist_fetches": 0,
            "rtt_samples": 0,
            "rtt_sum_ms": 0.0,
            "rtt_min_ms": None,
            "rtt_max_ms": 0.0,
        }
        # Per-graph-path expected channel mask (updated race-free on TX path!)
        self._expected_gmask = {}
        self._gmask_lock = threading.Lock()
        # Separate RX-side mask mirror for deliver_hist_window_slot on session switch
        self._slot_gmask = {0: 0x03, 1: 0x03, 2: 0x03, 3: 0x03}
        self._p160_refresh_seq = 0

        # Async SD / Prime 160W 6h read FIFO worker
        self._sd_q = queue.Queue()
        self._sd_thread = threading.Thread(target=self._sd_worker, name="sd-reader", daemon=True)
        self._sd_thread.start()

        # Keep strong refs to ctypes callbacks so GC never collects them
        self._cb = EMIT_CB(self._on_emit)
        self._py_act_cb = PY_ACT_CB(self._on_py_act)
        self._anker_hist_req_cb = ANKER_HIST_REQ_CB(self._on_anker_hist_req)
        self._hist_req_slot_cb = HIST_REQ_SLOT_CB(self._on_hist_req_slot)
        self._sess_req_slot_cb = SESS_REQ_SLOT_CB(self._on_sessions_req_slot)
        self._sess_sel_slot_cb = SESS_SEL_SLOT_CB(self._on_session_sel_slot)

        self.lib.pui_wrap_set_py_act(self._py_act_cb)
        self.lib.pui_wrap_set_anker_hist_req(self._anker_hist_req_cb)

        mount_anker = 1 if self.use_fixture else 0
        self.core = self.lib.pui_wrap_new(self._cb, mount_anker)

        # Per-slot USB meter sessions: slot -> list[CaptureSession]
        self.meter_sessions = {}
        self.active_session_idx = {}
        self.live_proxy = None

        self.lib.pui_core_set_hist_req_slot_handler(self.core, self._hist_req_slot_cb, None)
        self.lib.pui_core_set_sessions_req_slot_handler(
            self.core, self._sess_req_slot_cb, self._sess_sel_slot_cb, None
        )
        print("[pui_sim] Wired slot-aware hist_req + sessions_req + anker_hist_req callbacks", flush=True)

        if self.use_fixture:
            self._init_capture_fixtures()
        elif self.live_host:
            self.live_proxy = LiveFruitJamProxy(self.live_host, self.live_port, self)
            self.live_proxy.start()
        elif self.no_devices:
            print("[pui_sim] Started in --no-devices mode (0 attached devices)", flush=True)

    def _bind_ctypes(self):
        u8p = ctypes.POINTER(ctypes.c_uint8)

        self.lib.pui_wrap_new.argtypes = [EMIT_CB, ctypes.c_int]
        self.lib.pui_wrap_new.restype = ctypes.c_void_p
        self.lib.pui_wrap_dispatch.argtypes = [
            ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t
        ]
        self.lib.pui_wrap_dispatch.restype = ctypes.c_int
        self.lib.pui_wrap_tick.argtypes = [
            ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_int
        ]
        self.lib.pui_wrap_tick.restype = None
        self.lib.pui_wrap_set_py_act.argtypes = [PY_ACT_CB]
        self.lib.pui_wrap_set_py_act.restype = None
        self.lib.pui_wrap_set_anker_hist_req.argtypes = [ANKER_HIST_REQ_CB]
        self.lib.pui_wrap_set_anker_hist_req.restype = None
        self.lib.pui_wrap_feed_p160_hist.argtypes = [
            ctypes.c_uint8, u8p, ctypes.c_uint16, ctypes.c_int, ctypes.c_int
        ]
        self.lib.pui_wrap_feed_p160_hist.restype = None

        self.lib.pui_core_set_hist_req_slot_handler.argtypes = [
            ctypes.c_void_p, HIST_REQ_SLOT_CB, ctypes.c_void_p
        ]
        self.lib.pui_core_set_hist_req_slot_handler.restype = None

        self.lib.pui_core_set_sessions_req_slot_handler.argtypes = [
            ctypes.c_void_p, SESS_REQ_SLOT_CB, SESS_SEL_SLOT_CB, ctypes.c_void_p
        ]
        self.lib.pui_core_set_sessions_req_slot_handler.restype = None

        self.lib.pui_core_reset_meter_hist_slot.argtypes = [ctypes.c_void_p, ctypes.c_uint8]
        self.lib.pui_core_reset_meter_hist_slot.restype = None

        self.lib.pui_core_prepend_meter_hist_slot.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8, u8p, u8p, u8p, u8p, u8p, ctypes.c_uint16
        ]
        self.lib.pui_core_prepend_meter_hist_slot.restype = None

        self.lib.pui_core_feed_meter_slot.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8,
            ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_uint32,
        ]
        self.lib.pui_core_feed_meter_slot.restype = None

        self.lib.pui_core_set_meter_meta_slot.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8,
            ctypes.c_char_p, ctypes.c_char_p,
            ctypes.c_uint32, ctypes.c_uint16, ctypes.c_bool,
            ctypes.c_uint32, ctypes.c_uint32,
        ]
        self.lib.pui_core_set_meter_meta_slot.restype = None

        self.lib.pui_core_deliver_hist_window_slot.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8,
            ctypes.c_uint32, ctypes.c_uint16, ctypes.c_uint8, ctypes.c_uint8,
            u8p, u8p, u8p, u8p, u8p,
        ]
        self.lib.pui_core_deliver_hist_window_slot.restype = None

        self.lib.pui_core_set_sessions_menu_slot.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8, ctypes.POINTER(PuiSessRow), ctypes.c_uint8
        ]
        self.lib.pui_core_set_sessions_menu_slot.restype = ctypes.c_int

        self.lib.pui_core_set_archive_mode_slot.argtypes = [
            ctypes.c_void_p, ctypes.c_uint8, ctypes.c_bool, ctypes.c_char_p, ctypes.c_uint32
        ]
        self.lib.pui_core_set_archive_mode_slot.restype = None

        self.lib.pui_core_refresh_graph_slot.argtypes = [ctypes.c_void_p, ctypes.c_uint8, ctypes.c_bool]
        self.lib.pui_core_refresh_graph_slot.restype = None

    # ---- Fixture & Sessions Setup ----

    def _as_u8_arr(self, data: bytes):
        n = len(data)
        return (ctypes.c_uint8 * n).from_buffer_copy(data)

    def _init_capture_fixtures(self):
        # Feed realistic 73-record 6h charging history (5V/9V/20V phases + 0xFFFF idle C3) into Prime 160W slot 1
        p160_raw = build_p160_6h_history_bytes(phase_shift=0)
        p160_arr = self._as_u8_arr(p160_raw)

        # Meter slot 0: KM003C (9,000s 2.5h live + 2 archived SD captures)
        self.meter_sessions[0] = [
            _gen_live_9000s_session(),
            _gen_archive_45m_session(),
            _gen_archive_2h10m_session(),
        ]
        self.active_session_idx[0] = 0

        # Meter slot 1: KM001 (1,800s 30m live capture at ~5.05V 0.85A)
        self.meter_sessions[1] = [
            _gen_km001_1800s_session(),
        ]
        self.active_session_idx[1] = 0

        with self.lock:
            self.lib.pui_wrap_feed_p160_hist(1, p160_arr, 73, 1, 1)
            self._load_session_into_core_locked(0, 0, emit_patch=False)
            self._push_sessions_menu_locked(0)
            self._load_session_into_core_locked(1, 0, emit_patch=False)
            self._push_sessions_menu_locked(1)

        print(
            f"[pui_sim] Mounted 4 attached devices: "
            f"SOLIX C1000 (anker/c1000_0), Prime 160W (anker/p160_1, 73x5m=6h), "
            f"KM003C (meter/m_0, {self.meter_sessions[0][0].total_s}s + 2 SD archives), "
            f"KM001 (meter/m_1, {self.meter_sessions[1][0].total_s}s)",
            flush=True,
        )

    def _load_session_into_core_locked(self, slot: int, idx: int, emit_patch: bool = False):
        slist = self.meter_sessions.get(slot)
        if not slist or idx < 0 or idx >= len(slist):
            return
        sess = slist[idx]
        self.active_session_idx[slot] = idx
        tail = sess.tail_quant(1024)
        n_tail = len(tail[0])

        self.lib.pui_core_reset_meter_hist_slot(self.core, slot)
        self.lib.pui_core_feed_meter_slot(
            self.core, slot, sess.vbus_mv, sess.ibus_ma, sess.cc1_mv, sess.cc2_mv, sess.pwr_mw
        )
        hdr_label = sess.model if sess.is_live else sess.session_id[:24]
        self.lib.pui_core_set_archive_mode_slot(
            self.core, slot, not sess.is_live, hdr_label.encode("utf-8"), sess.total_s
        )
        self.lib.pui_core_set_meter_meta_slot(
            self.core,
            slot,
            sess.model.encode("utf-8"),
            sess.serial.encode("utf-8"),
            sess.total_s,
            1,
            sess.is_live,
            sess.energy_mwh,
            sess.charge_mah,
        )
        if n_tail > 0:
            arrs = [self._as_u8_arr(c) for c in tail]
            self.lib.pui_core_prepend_meter_hist_slot(
                self.core, slot, arrs[0], arrs[1], arrs[2], arrs[3], arrs[4], n_tail
            )
        if emit_patch and n_tail > 0:
            mask = self._slot_gmask.get(slot, 0x03)
            _, n_pts, chs = sess.slice_window(0, 1, 48)
            if n_pts > 0:
                arrs = [self._as_u8_arr(c) for c in chs]
                self.lib.pui_core_deliver_hist_window_slot(
                    self.core, slot, 0, 1, mask, n_pts,
                    arrs[0], arrs[1], arrs[2], arrs[3], arrs[4],
                )

    def _push_sessions_menu_locked(self, slot: int):
        slist = self.meter_sessions.get(slot)
        if not slist:
            return
        act_idx = self.active_session_idx.get(slot, 0)
        n = min(len(slist), 8)
        arr = (PuiSessRow * n)()
        for idx in range(n):
            sess = slist[idx]
            is_act = (idx == act_idx)
            kind = "LIVE" if sess.is_live else "SD"
            arr[idx].title = sess.label[:23].encode("utf-8")
            arr[idx].sub = f"{fmt_span_short(sess.total_s)} · {kind}"[:27].encode("utf-8")
            arr[idx].badge = ("ACT" if is_act else kind)[:9].encode("utf-8")
            arr[idx].badge_col = 204 if is_act else (252 if sess.is_live else 207)
            arr[idx].act_id = 30 + idx
        self.lib.pui_core_set_sessions_menu_slot(self.core, slot, arr, n)

    def _handle_sessions_act_locked(self, slot: int, act_id: int) -> str:
        slist = self.meter_sessions.get(slot)
        if not slist:
            return '{"ok":false,"toast":"No captures"}'
        sel_idx = None
        if 30 <= act_id < 30 + len(slist):
            sel_idx = act_id - 30
        elif 0 <= act_id < len(slist):
            sel_idx = act_id
        if sel_idx is None:
            return '{"ok":false,"toast":"Unknown capture"}'

        sess = slist[sel_idx]
        if self.use_fixture:
            self._load_session_into_core_locked(slot, sel_idx, emit_patch=True)
        elif self.live_proxy and slot == 0:
            self.active_session_idx[0] = sel_idx
            self.live_proxy.active_session_id = sess.session_id
            tail = None
            try:
                tail = self.live_proxy.query_window(sess.session_id, 0, 1, 1024)
            except Exception as e:
                print(f"[pui_sim] Live session switch query err: {e}", flush=True)
            self.lib.pui_core_reset_meter_hist_slot(self.core, 0)
            hdr_label = sess.model if sess.is_live else sess.session_id[:24]
            self.lib.pui_core_set_archive_mode_slot(
                self.core, 0, not sess.is_live, hdr_label.encode("utf-8"), sess.total_s
            )
            self.lib.pui_core_set_meter_meta_slot(
                self.core, 0, sess.model.encode("utf-8"), sess.serial.encode("utf-8"),
                sess.total_s, 1, sess.is_live, sess.energy_mwh, sess.charge_mah,
            )
            if tail:
                n_tail, chs = tail
                arrs = [self._as_u8_arr(c) for c in chs]
                self.lib.pui_core_prepend_meter_hist_slot(
                    self.core, 0, arrs[0], arrs[1], arrs[2], arrs[3], arrs[4], n_tail
                )
                if n_tail > 0:
                    take = min(48, n_tail)
                    arrs2 = [self._as_u8_arr(c[-take:]) for c in chs]
                    self.lib.pui_core_deliver_hist_window_slot(
                        self.core, 0, 0, 1, self._slot_gmask.get(0, 0x03), take,
                        arrs2[0], arrs2[1], arrs2[2], arrs2[3], arrs2[4],
                    )

        self._push_sessions_menu_locked(slot)

        toast = "Live Capture" if sess.is_live else f"SD {sess.session_id}"
        print(
            f"[pui_sim] Switched slot {slot} active capture -> [{sel_idx}] {sess.session_id} "
            f"({sess.total_s}s, live={sess.is_live})",
            flush=True,
        )
        return json.dumps({"ok": True, "toast": toast, "vibe": "short"}, separators=(",", ":"))

    # ---- Live Proxy Callbacks ----

    def apply_live_proxy_init(self, model, serial, total_s, sps, streaming,
                              energy_mwh, charge_mah, mv5, tail, raw_sessions):
        with self.lock:
            slist = []
            for idx, s in enumerate(raw_sessions[:8]):
                ts = int(s.get("t_start_us") or 0)
                te = int(s.get("t_end_us") or 0)
                dur = max(1, (te - ts) // 1_000_000) if te > ts else max(1, int(s.get("samples") or 1))
                is_act = bool(s.get("active"))
                sid = s.get("session_id") or f"sess-{idx}"
                cs = CaptureSession(
                    session_id=sid,
                    label="Live Capture" if is_act else sid,
                    model=s.get("model") or model,
                    serial=s.get("serial") or serial,
                    is_live=is_act,
                    ch_data=[b""] * 5,
                    latest_mv5=mv5,
                    energy_mwh=energy_mwh,
                    charge_mah=charge_mah,
                )
                cs._proxy_total_s = dur
                slist.append(cs)
            if not slist:
                cs = CaptureSession("live", "Live Capture", model, serial, True, [b""] * 5, mv5, energy_mwh, charge_mah)
                cs._proxy_total_s = total_s
                slist.append(cs)
            slist.sort(key=lambda x: (0 if x.is_live else 1))
            self.meter_sessions[0] = slist
            self.active_session_idx[0] = 0

            self.lib.pui_core_reset_meter_hist_slot(self.core, 0)
            self.lib.pui_core_feed_meter_slot(self.core, 0, *mv5)
            self.lib.pui_core_set_meter_meta_slot(
                self.core, 0, model.encode(), serial.encode(),
                total_s, sps, streaming, energy_mwh, charge_mah,
            )
            if tail:
                n_tail, chs = tail
                if n_tail > 0:
                    arrs = [self._as_u8_arr(c) for c in chs]
                    self.lib.pui_core_prepend_meter_hist_slot(
                        self.core, 0, arrs[0], arrs[1], arrs[2], arrs[3], arrs[4], n_tail
                    )
            self._push_sessions_menu_locked(0)
        print(f"[pui_sim] Live proxy initialized: {model} {serial} span={total_s}s sessions={len(slist)}", flush=True)

    def apply_live_proxy_sample(self, model, serial, total_s, sps, streaming,
                                energy_mwh, charge_mah, mv5):
        with self.lock:
            slist = self.meter_sessions.get(0)
            if slist and not slist[self.active_session_idx.get(0, 0)].is_live:
                return
            self.lib.pui_core_feed_meter_slot(self.core, 0, *mv5)
            self.lib.pui_core_set_meter_meta_slot(
                self.core, 0, model.encode(), serial.encode(),
                total_s, sps, streaming, energy_mwh, charge_mah,
            )

    # ---- C Callbacks (emit, py_act, hist_req_slot, sessions_slot, anker_hist_req) ----

    def _emit_json(self, topic: str, data_json: str):
        frame = f'{{"evt":"{topic}","data":{data_json}}}'
        meta = {"kind": "evt", "topic": topic, "enqueue_ts": time.monotonic()}
        for conn in list(self.clients.values()):
            if not conn.sub_pui or conn.closed:
                continue
            conn.enqueue_tx(frame, meta)

    def _on_emit(self, topic_b, json_b, _ctx):
        topic = topic_b.decode("utf-8", errors="replace")
        data = json_b.decode("utf-8", errors="replace")
        self._emit_json(topic, data)

    def _on_sessions_req_slot(self, _st, slot, _ctx):
        self._push_sessions_menu_locked(int(slot))

    def _on_session_sel_slot(self, _st, slot, act_id, reply_buf, cap, _ctx):
        out = self._handle_sessions_act_locked(int(slot), int(act_id)).encode("utf-8")
        n = min(len(out), max(0, cap - 1))
        if reply_buf and cap > 0:
            if n > 0:
                ctypes.memmove(reply_buf, out, n)
            ctypes.memset(reply_buf + n, 0, 1)
        return n

    def _on_py_act(self, _mod_b, _path_b, _params_b, _reply_buf, _cap):
        return -1

    def _on_anker_hist_req(self, slot: int) -> int:
        if not self.use_fixture:
            return -1
        deliver_at = time.monotonic() + (self.sd_latency_ms / 1000.0)
        self._sd_q.put(("p160_hist", deliver_at, int(slot), time.monotonic()))
        return 0

    def _on_hist_req_slot(self, slot: int, end_age_s: int, stride_s: int, n_pts: int, mask: int, _ctx) -> int:
        if not (self.use_fixture or self.live_proxy):
            return 0
        slot_i = int(slot)
        if slot_i not in self.meter_sessions:
            return 0
        deliver_at = time.monotonic() + (self.sd_latency_ms / 1000.0)
        self._sd_q.put((
            "meter_hist",
            deliver_at,
            slot_i,
            self.active_session_idx.get(slot_i, 0),
            int(end_age_s),
            int(stride_s),
            int(n_pts),
            int(mask),
            time.monotonic(),
        ))
        return 1  # Tell pui_core_dispatch to reply {"ok":true,"loading":true}

    def _sd_worker(self):
        """Dedicated FIFO async reader thread simulating --sd-latency-ms for SD MROL & Prime 160W 6h."""
        while True:
            job = self._sd_q.get()
            kind = job[0]

            if kind == "p160_hist":
                _, deliver_at, slot, req_ts = job
                rem = deliver_at - time.monotonic()
                if rem > 0.0005:
                    time.sleep(rem)
                sd_ms = (time.monotonic() - req_ts) * 1000.0
                self._p160_refresh_seq += 1
                raw12 = build_p160_6h_history_bytes(phase_shift=self._p160_refresh_seq)
                arr = self._as_u8_arr(raw12)
                with self.lock:
                    self.lib.pui_wrap_feed_p160_hist(slot, arr, 73, 1, 1)
                with self.stats_lock:
                    self.stats["p160_hist_fetches"] += 1
                print(
                    f"[pui_sim] Prime 160W slot={slot} async 6h history refresh delivered "
                    f"(73 recs, lat={sd_ms:.1f}ms)",
                    flush=True,
                )
                continue

            _, deliver_at, slot, sess_idx, end_age_s, stride_s, n_pts, mask, req_ts = job
            rem = deliver_at - time.monotonic()
            if rem > 0.0005:
                time.sleep(rem)
            sd_ms = (time.monotonic() - req_ts) * 1000.0

            if self.use_fixture:
                sess = None
                actual_age = 0
                got_pts = 0
                with self.lock:
                    slist = self.meter_sessions.get(slot)
                    if not slist or sess_idx != self.active_session_idx.get(slot, 0) or sess_idx >= len(slist):
                        continue
                    sess = slist[sess_idx]
                    actual_age, got_pts, chs = sess.slice_window(end_age_s, stride_s, n_pts)
                    if got_pts > 0:
                        arrs = [self._as_u8_arr(c) for c in chs]
                        self.lib.pui_core_deliver_hist_window_slot(
                            self.core, slot, actual_age, stride_s, mask, got_pts,
                            arrs[0], arrs[1], arrs[2], arrs[3], arrs[4],
                        )
                with self.stats_lock:
                    self.stats["sd_fetches"] += 1
                print(
                    f"[pui_sim] SD async deliver slot={slot} sess={sess.session_id} age={actual_age}s "
                    f"stride={stride_s}s mask=0x{mask:02x} pts={got_pts} sd_lat={sd_ms:.1f}ms",
                    flush=True,
                )
            elif self.live_proxy and slot == 0:
                try:
                    slist = self.meter_sessions.get(0) or []
                    sid = slist[sess_idx].session_id if sess_idx < len(slist) else self.live_proxy.active_session_id
                    res = self.live_proxy.query_window(sid, end_age_s, stride_s, n_pts)
                    if res:
                        got_pts, chs = res
                        with self.lock:
                            if sess_idx == self.active_session_idx.get(0, 0) and got_pts > 0:
                                arrs = [self._as_u8_arr(c) for c in chs]
                                self.lib.pui_core_deliver_hist_window_slot(
                                    self.core, 0, end_age_s, stride_s, mask, got_pts,
                                    arrs[0], arrs[1], arrs[2], arrs[3], arrs[4],
                                )
                        with self.stats_lock:
                            self.stats["sd_fetches"] += 1
                except Exception as e:
                    print(f"[pui_sim] Live SD query err: {e}", flush=True)

    # ---- Compliance & Telemetry Inspection ----

    def _inspect_graph_obj(self, path: str, obj: dict, source: str):
        if not isinstance(obj, dict) or not _is_monitored_graph_path(path):
            return
        with self._gmask_lock:
            if "gm" in obj and isinstance(obj["gm"], int):
                self._expected_gmask[path] = obj["gm"]
            mask = obj.get("gm", self._expected_gmask.get(path, _default_gmask_for_path(path)))
        g = obj.get("g")
        if not isinstance(g, list):
            return
        for item in g:
            if isinstance(item, list) and len(item) >= 3 and item[0] == 2:
                ch = item[1]
                if isinstance(ch, int) and not (mask & (1 << ch)):
                    with self.stats_lock:
                        self.stats["mask_violations"] += 1
                    print(
                        f"[pui_sim] [ERROR] CHANNEL-MASK VIOLATION in {source} ({path}): "
                        f"ch={ch} sent while mask=0x{mask:02x}!",
                        flush=True,
                    )

    def _inspect_outgoing_frame(self, frame: str, meta: dict):
        n = len(frame.encode("utf-8"))
        if n > BLE_FRAME_WARN_BYTES:
            with self.stats_lock:
                self.stats["tx_oversize_warnings"] += 1
                if n > PKJS_DROP_BYTES:
                    self.stats["tx_pkjs_drop_risk"] += 1
            print(
                f"[pui_sim] [WARN] TX frame > {BLE_FRAME_WARN_BYTES} B ({n} B) "
                f"meta={meta.get('op') or meta.get('topic')}",
                flush=True,
            )
        try:
            obj = json.loads(frame)
        except Exception:
            return
        # Update TX-ordered expected mask on mask-toggle pui.act replies (race-free with FIFO tx_q!)
        if meta.get("kind") == "rpc" and meta.get("toggle_graph_path") and obj.get("ok") is True:
            tpath = meta["toggle_graph_path"]
            tbit = meta["toggle_bit"]
            with self._gmask_lock:
                cur = self._expected_gmask.get(tpath, _default_gmask_for_path(tpath))
                nxt = cur ^ (1 << tbit)
                self._expected_gmask[tpath] = (1 << tbit) if nxt == 0 else nxt

        if obj.get("evt") == "pui.patch":
            d = obj.get("data") or {}
            p = d.get("p")
            if p and _is_monitored_graph_path(p):
                self._inspect_graph_obj(p, d, "pui.patch")
        elif "result" in obj and isinstance(obj["result"], dict):
            res = obj["result"]
            rpath = res.get("path")
            if rpath and _is_monitored_graph_path(rpath) and isinstance(res.get("v"), dict):
                self._inspect_graph_obj(rpath, res["v"], "pui.open")
            patch = res.get("patch")
            if isinstance(patch, dict):
                pp = patch.get("p")
                if pp and _is_monitored_graph_path(pp):
                    self._inspect_graph_obj(pp, patch, "pui.act.patch")

    def _record_tx_metrics(self, n_bytes: int, meta: dict):
        now = time.monotonic()
        rtt_ms = None
        if "recv_ts" in meta:
            rtt_ms = (now - meta["recv_ts"]) * 1000.0
        with self.stats_lock:
            self.stats["tx_msgs"] += 1
            if n_bytes > self.stats["max_frame_bytes"]:
                self.stats["max_frame_bytes"] = n_bytes
            if rtt_ms is not None:
                self.stats["rtt_samples"] += 1
                self.stats["rtt_sum_ms"] += rtt_ms
                if self.stats["rtt_min_ms"] is None or rtt_ms < self.stats["rtt_min_ms"]:
                    self.stats["rtt_min_ms"] = rtt_ms
                if rtt_ms > self.stats["rtt_max_ms"]:
                    self.stats["rtt_max_ms"] = rtt_ms

        if meta.get("kind") == "rpc":
            print(
                f"[pui_sim] TX RPC id={meta.get('id')} op={meta.get('op')} "
                f"len={n_bytes} B rtt={rtt_ms:.1f} ms",
                flush=True,
            )
        elif self.verbose:
            print(f"[pui_sim] TX EVT {meta.get('topic')} len={n_bytes} B", flush=True)

    def _get_stats_snapshot(self) -> dict:
        with self.stats_lock:
            s = dict(self.stats)
        cnt = s.pop("rtt_samples", 0)
        rsum = s.pop("rtt_sum_ms", 0.0)
        s["rtt_avg_ms"] = round(rsum / cnt, 2) if cnt > 0 else 0.0
        s["rtt_min_ms"] = round(s["rtt_min_ms"], 2) if s["rtt_min_ms"] is not None else 0.0
        s["rtt_max_ms"] = round(s["rtt_max_ms"], 2)
        s["latency_ms"] = self.latency_ms
        s["jitter_ms"] = self.jitter_ms
        s["sd_latency_ms"] = self.sd_latency_ms
        s["no_devices"] = self.no_devices
        slist0 = self.meter_sessions.get(0)
        act0 = self.active_session_idx.get(0, 0)
        if slist0 and act0 < len(slist0):
            sess = slist0[act0]
            s["active_session"] = sess.session_id
            s["total_hist_s"] = sess.total_s
        return s

    # ---- WebSocket Message Processing ----

    def _drop_client(self, conn: ClientConn):
        with self.lock:
            self.clients.pop(conn.sock, None)

    def _process_client_msg(self, conn: ClientConn, txt: str, recv_ts: float):
        try:
            msg = json.loads(txt)
        except Exception:
            return
        with self.stats_lock:
            self.stats["rx_msgs"] += 1

        rid = msg.get("id", 0)
        op = msg.get("op", "")
        params = msg.get("params") or {}
        meta = {"kind": "rpc", "id": rid, "op": op, "recv_ts": recv_ts}

        if op == "sys.services":
            res = {
                "proto": 2,
                "rev": 2,
                "core": [
                    {"id": 0, "name": "sys", "rate": "state"},
                    {"id": 1, "name": "tel", "rate": "high"},
                    {"id": 7, "name": "pex_meta", "rate": "state"},
                ],
                "pex": [
                    {
                        "slot": 0,
                        "name": "pebble_ui",
                        "events": [
                            {"id": 0, "topic": "pui.patch", "rate": "high"},
                            {"id": 1, "topic": "pui.tree", "rate": "state"},
                            {"id": 2, "topic": "pui.replace", "rate": "state"},
                            {"id": 3, "topic": "pui.modal", "rate": "state"},
                            {"id": 4, "topic": "pui.toast", "rate": "state"},
                            {"id": 5, "topic": "pui.vibe", "rate": "state"},
                            {"id": 6, "topic": "pui.status", "rate": "state"},
                        ],
                    },
                    {
                        "slot": 1,
                        "name": "usb_meter",
                        "events": [
                            {"id": 0, "topic": "usb_meter.readout", "rate": "high"},
                        ],
                    },
                    {
                        "slot": 2,
                        "name": "anker",
                        "events": [],
                    },
                ],
            }
            conn.enqueue_tx(json.dumps({"id": rid, "ok": True, "result": res}, separators=(",", ":")), meta)
            return

        if op == "sys.sub":
            conn.sub_pui = True
            conn.enqueue_tx(
                json.dumps({"id": rid, "ok": True, "result": {"proto": 2, "mask": 129, "pex": {"pebble_ui": "*"}}}, separators=(",", ":")),
                meta,
            )
            return

        if op == "sys.ping":
            conn.enqueue_tx(
                json.dumps({"id": rid, "ok": True, "result": {"uptime_ms": int((time.monotonic() - self.t0) * 1000), "rev": 2}}, separators=(",", ":")),
                meta,
            )
            return

        if op == "sim.stats":
            conn.enqueue_tx(
                json.dumps({"id": rid, "ok": True, "result": self._get_stats_snapshot()}, separators=(",", ":")),
                meta,
            )
            return

        if op == "fs.read" and params.get("path") == "cfg/pui_layout.json":
            if os.path.exists(self.layout_path):
                raw = open(self.layout_path, "rb").read()
                conn.enqueue_tx(
                    json.dumps({"id": rid, "ok": True, "result": {"data": base64.b64encode(raw).decode(), "eof": True}}, separators=(",", ":")),
                    meta,
                )
            else:
                conn.enqueue_tx(json.dumps({"id": rid, "ok": False, "error": {"code": "not_found"}}, separators=(",", ":")), meta)
            return

        if op == "fs.write" and params.get("path") == "cfg/pui_layout.json":
            raw = base64.b64decode(params.get("data", ""))
            open(self.layout_path, "wb").write(raw)
            conn.enqueue_tx(json.dumps({"id": rid, "ok": True, "result": {"bytes": len(raw)}}, separators=(",", ":")), meta)
            return

        if op.startswith("pui."):
            buf = ctypes.create_string_buffer(4096)
            with self.lock:
                rc = self.lib.pui_wrap_dispatch(
                    self.core,
                    op.encode("utf-8"),
                    json.dumps(params, separators=(",", ":")).encode("utf-8"),
                    buf,
                    len(buf),
                )
                # Annotate channel-mask toggles for TX-ordered compliance monitor & session-switch mirror
                if rc >= 0 and op == "pui.act":
                    path = params.get("path") or ""
                    aid = params.get("id")
                    if isinstance(aid, int):
                        if path.startswith("/meter/m_") and len(path) >= 10 and path[9].isdigit():
                            if 20 <= aid <= 24:
                                slot_i = int(path[9])
                                bit = aid - 20
                                gpath = f"/meter/m_{slot_i}"
                                nxt = self._slot_gmask.get(slot_i, 0x03) ^ (1 << bit)
                                self._slot_gmask[slot_i] = (1 << bit) if nxt == 0 else nxt
                                meta["toggle_graph_path"] = gpath
                                meta["toggle_bit"] = bit
                        elif path.startswith("/anker/p160_") and len(path) >= 13 and path[12].isdigit():
                            if 520 <= aid <= 523:
                                slot_i = int(path[12])
                                meta["toggle_graph_path"] = f"/anker/p160_{slot_i}/graph"
                                meta["toggle_bit"] = aid - 520
                        elif path.startswith("/anker/c1000_") and len(path) >= 14 and path[13].isdigit():
                            if 401 <= aid <= 403:
                                slot_i = int(path[13])
                                meta["toggle_graph_path"] = f"/anker/c1000_{slot_i}/graph"
                                meta["toggle_bit"] = aid - 401
            if rc >= 0:
                out_frame = f'{{"id":{rid},"ok":true,"result":{buf.value.decode("utf-8", errors="replace")}}}'
                conn.enqueue_tx(out_frame, meta)
            else:
                err_code = "not_found" if rc == -11 else "bad_request"
                print(f"[pui_sim] RPC {op} -> ERR {rc} ({err_code})", flush=True)
                conn.enqueue_tx(
                    json.dumps({"id": rid, "ok": False, "error": {"code": err_code}}, separators=(",", ":")),
                    meta,
                )
            return

        conn.enqueue_tx(json.dumps({"id": rid, "ok": False, "error": {"code": "unknown_op"}}, separators=(",", ":")), meta)

    def _handle_client(self, sock, addr):
        conn = None
        try:
            sock.setsockopt(socket.IPPROTO_TCP, socket.TCP_NODELAY, 1)
            req = b""
            while b"\r\n\r\n" not in req and len(req) < 8192:
                chunk = sock.recv(2048)
                if not chunk:
                    return
                req += chunk
            hdrs = req.decode("latin1", errors="ignore")
            key = None
            for line in hdrs.splitlines():
                if line.lower().startswith("sec-websocket-key:"):
                    key = line.split(":", 1)[1].strip()
            if not key:
                sock.sendall(b"HTTP/1.1 200 OK\r\nContent-Type: text/plain\r\n\r\nBTGW PUI Sim WS\n")
                return
            accept = base64.b64encode(hashlib.sha1((key + WS_GUID).encode()).digest()).decode()
            sock.sendall((
                "HTTP/1.1 101 Switching Protocols\r\n"
                "Upgrade: websocket\r\n"
                "Connection: Upgrade\r\n"
                f"Sec-WebSocket-Accept: {accept}\r\n\r\n"
            ).encode())

            conn = ClientConn(sock, addr, self)
            with self.lock:
                self.clients[sock] = conn
            print(f"[pui_sim] WS client connected: {addr}", flush=True)

            while not conn.closed:
                txt = ws_recv(sock)
                if txt is None:
                    break
                if not txt.strip():
                    continue
                conn.enqueue_rx(txt, time.monotonic())
        except Exception as e:
            print(f"[pui_sim] client err ({addr}): {e}", flush=True)
        finally:
            if conn:
                conn.close()
            else:
                try:
                    sock.close()
                except Exception:
                    pass

    def _ticker(self):
        while True:
            time.sleep(1.0)
            up_ms = int((time.monotonic() - self.t0) * 1000)
            heap_pct = 38 + ((up_ms // 1000) % 24)
            with self.lock:
                any_sub = any(c.sub_pui and not c.closed for c in self.clients.values())
                if self.use_fixture:
                    for slot, slist in self.meter_sessions.items():
                        if not slist:
                            continue
                        live_sess = slist[0]
                        mv5 = live_sess.next_live_sample()
                        live_sess.append_physical(*mv5)
                        if self.active_session_idx.get(slot, 0) == 0:
                            self.lib.pui_core_feed_meter_slot(self.core, slot, *mv5)
                lbl = b"LIVE" if self.live_host else b"SIM"
                self.lib.pui_wrap_tick(self.core, up_ms, heap_pct, lbl, 1 if any_sub else 0)

    def serve(self):
        threading.Thread(target=self._ticker, name="pui-ticker", daemon=True).start()
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((self.host, self.port))
        srv.listen(16)
        if self.no_devices:
            mode = "no-devices(0-attached)"
        elif self.live_host:
            mode = f"live-proxy({self.live_host}:{self.live_port})"
        elif self.use_fixture:
            mode = "capture-fixture(C1000+P160_6h+KM003C_2.5h+KM001_30m)"
        else:
            mode = "core-default"
        print(
            f"[pui_sim] Listening on ws://{self.host}:{self.port}/ws | mode={mode} | "
            f"ble_rtt={self.latency_ms}±{self.jitter_ms}ms | sd_lat={self.sd_latency_ms}ms",
            flush=True,
        )
        while True:
            c, addr = srv.accept()
            threading.Thread(target=self._handle_client, args=(c, addr), daemon=True).start()


def main():
    ap = argparse.ArgumentParser(description="BTGW Pebble UI PC Simulator with BLE & SD latency simulation")
    ap.add_argument("--host", default="127.0.0.1", help="Bind host (default 127.0.0.1)")
    ap.add_argument("--port", type=int, default=8765, help="Bind port (default 8765)")
    ap.add_argument("--latency-ms", type=int, default=0, help="Simulated BLE RTT latency in ms (default 0; e.g. 220)")
    ap.add_argument("--jitter-ms", type=int, default=0, help="Simulated BLE +/- jitter in ms (default 0; e.g. 60)")
    ap.add_argument("--sd-latency-ms", type=int, default=35, help="Simulated async SD/6h read latency in ms (default 35)")
    ap.add_argument("--live-host", default=None, help="Optional real BTGW Fruit Jam IP to proxy live usb_meter data from")
    ap.add_argument("--live-port", type=int, default=80, help="Port for --live-host WebSocket (default 80)")
    ap.add_argument(
        "--capture-fixture",
        action=argparse.BooleanOptionalAction,
        default=None,
        help="Mount 4 realistic devices (C1000, Prime 160W 6h, KM003C 2.5h+2SD, KM001 30m) (default ON)",
    )
    ap.add_argument(
        "--no-devices",
        action="store_true",
        help="Boot with 0 attached devices for testing the empty attached-only state",
    )
    ap.add_argument("-v", "--verbose", action="store_true", help="Log every emitted event frame")
    a = ap.parse_args()

    use_fixture = False if a.no_devices else ((not bool(a.live_host)) if a.capture_fixture is None else bool(a.capture_fixture))
    PuiSimServer(
        host=a.host,
        port=a.port,
        latency_ms=a.latency_ms,
        jitter_ms=a.jitter_ms,
        sd_latency_ms=a.sd_latency_ms,
        live_host=a.live_host,
        live_port=a.live_port,
        capture_fixture=use_fixture,
        no_devices=a.no_devices,
        verbose=a.verbose,
    ).serve()


if __name__ == "__main__":
    main()
