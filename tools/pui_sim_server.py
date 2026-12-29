#!/usr/bin/env python3
"""
PC Simulator BTGW WebSocket Server for testing the Generic Pebble Thin Client
(in QEMU Pebble emulator) and the PEX UI Builder against the REAL C pui_core.c!

Compiles pex/modules/pebble_ui/pui_core.c into a host shared library and serves
RFC 6455 WebSocket on ws://127.0.0.1:8765/ws (plus optional HTTP static files),
implementing Pipe Protocol v2 (sys.services, sys.sub, sys.ping) + all pui.* ops
and live 1 Hz telemetry ticks.
"""
import argparse, base64, ctypes, hashlib, json, os, select, socket, struct, subprocess, sys, threading, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SO_PATH = "/tmp/libbtgw_pui_core.so"

def build_so():
    c_src = os.path.join(ROOT, "pex/modules/pebble_ui/pui_core.c")
    anker_src = os.path.join(ROOT, "pex/modules/drivers/anker_pui.c")
    inc1 = os.path.join(ROOT, "pex/modules/pebble_ui")
    inc2 = os.path.join(ROOT, "pex/modules/drivers")
    wrapper_c = "/tmp/btgw_pui_so_wrap.c"
    with open(wrapper_c, "w") as f:
        f.write("""
#include <stdlib.h>
#include <string.h>
#include "pui_core.h"
#include "anker_pui.h"

static pui_core_t  *g_st;
static anker_pui_t *g_ap;
static uint32_t     g_sim_tick;

static int sim_anker_bus(const char *op, const char *params, char *reply, size_t cap, void *ctx) {
    (void)ctx;
    return pui_core_dispatch(g_st, op, params, reply, cap);
}

static int sim_anker_set(const char *field, int32_t val, char *err, size_t cap, void *ctx) {
    (void)field; (void)val; (void)err; (void)cap; (void)ctx;
    return 0; /* simulated C1000 accepts all setters immediately */
}

static int sim_core_act(const char *mod, const char *path, const char *params,
                        char *reply, size_t cap, void *ctx) {
    (void)path; (void)ctx;
    if (strcmp(mod, "anker") == 0 && g_ap) {
        return anker_pui_handle_act(g_ap, params, reply, cap);
    }
    return -1;
}

void *pui_wrap_new(pui_emit_fn emit) {
    g_st = (pui_core_t *)calloc(1, sizeof(pui_core_t));
    g_ap = (anker_pui_t *)calloc(1, sizeof(anker_pui_t));
    pui_core_init(g_st, emit, NULL, NULL);
    pui_core_set_act_handler(g_st, sim_core_act, NULL);
    anker_pui_init(g_ap, sim_anker_bus, sim_anker_set, NULL);
    anker_pui_seed_demo(g_ap);
    anker_pui_mount_all(g_ap);
    return g_st;
}
int pui_wrap_dispatch(void *h, const char *op, const char *params, char *out, size_t cap) {
    return pui_core_dispatch((pui_core_t *)h, op, params, out, cap);
}
void pui_wrap_tick(void *h, uint32_t up_ms, uint32_t heap_pct, const char *wifi, int emit_p) {
    pui_core_tick((pui_core_t *)h, up_ms, heap_pct, wifi, emit_p != 0);
    if (g_ap && g_ap->mounted) {
        g_sim_tick++;
        int d = (int)((g_sim_tick * 7u) % 40u) - 20;
        g_ap->st.ac_input_w = (uint16_t)(300 + d);
        g_ap->st.solar_input_w = (uint16_t)(120 + (d / 2));
        g_ap->st.total_input_w = (uint16_t)(g_ap->st.ac_input_w + g_ap->st.solar_input_w);
        g_ap->st.ac_output_w = g_ap->st.ac_output_enabled ? (uint16_t)(120 - (d / 3)) : 0u;
        g_ap->st.total_output_w = (uint16_t)(g_ap->st.ac_output_w + g_ap->st.pd1_w + g_ap->st.pd2_w + g_ap->st.car1_w);
        anker_pui_record_sample(g_ap);
        anker_pui_push_values(g_ap);
    }
}
""")
    cmd = ["gcc", "-O1", "-shared", "-fPIC", f"-I{inc1}", f"-I{inc2}", c_src, anker_src, wrapper_c, "-o", SO_PATH]
    subprocess.check_call(cmd)
    return ctypes.CDLL(SO_PATH)

EMIT_CB = ctypes.CFUNCTYPE(None, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_void_p)

WS_GUID = "258EAFA5-E914-47DA-95CA-C5AB0DC85B11"

def ws_send(sock, text):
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
        if not b: return None
        ln = struct.unpack("!H", b)[0]
    elif ln == 127:
        b = read_exact(8)
        if not b: return None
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
        # ping -> pong
        sock.sendall(bytes([0x8A, 0]))
        return ""
    return pay.decode("utf-8", errors="replace")

class PuiSimServer:
    def __init__(self, host="127.0.0.1", port=8765):
        self.lib = build_so()
        self.lib.pui_wrap_new.argtypes = [EMIT_CB]
        self.lib.pui_wrap_new.restype = ctypes.c_void_p
        self.lib.pui_wrap_dispatch.argtypes = [ctypes.c_void_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_char_p, ctypes.c_size_t]
        self.lib.pui_wrap_dispatch.restype = ctypes.c_int
        self.lib.pui_wrap_tick.argtypes = [ctypes.c_void_p, ctypes.c_uint32, ctypes.c_uint32, ctypes.c_char_p, ctypes.c_int]
        self.lock = threading.Lock()
        self.clients = {}  # sock -> {"sub_pui": False}
        self._cb = EMIT_CB(self._on_emit)
        self.core = self.lib.pui_wrap_new(self._cb)
        self.t0 = time.monotonic()
        self.host = host
        self.port = port
        self.layout_path = "/tmp/pui_sim_layout.json"

    def _on_emit(self, topic_b, json_b, _ctx):
        topic = topic_b.decode("utf-8")
        data = json_b.decode("utf-8")
        frame = f'{{"evt":"{topic}","data":{data}}}'
        dead = []
        for s, st in list(self.clients.items()):
            if not st.get("sub_pui"):
                continue
            try:
                ws_send(s, frame)
            except Exception:
                dead.append(s)
        for s in dead:
            self.clients.pop(s, None)

    def _handle_client(self, sock, addr):
        try:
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
            with self.lock:
                self.clients[sock] = {"sub_pui": False}
            print(f"[pui_sim] WS client connected: {addr}", flush=True)
            while True:
                txt = ws_recv(sock)
                if txt is None:
                    break
                if not txt.strip():
                    continue
                try:
                    msg = json.loads(txt)
                except Exception:
                    continue
                rid = msg.get("id", 0)
                op = msg.get("op", "")
                params = msg.get("params") or {}
                if op == "sys.services":
                    res = {
                        "proto": 2, "rev": 2,
                        "core": [{"id": 0, "name": "sys", "rate": "state"}, {"id": 1, "name": "tel", "rate": "high"}, {"id": 7, "name": "pex_meta", "rate": "state"}],
                        "pex": [
                            {"slot": 0, "name": "pebble_ui", "events": [
                                {"id": 0, "topic": "pui.patch", "rate": "high"},
                                {"id": 1, "topic": "pui.tree", "rate": "state"},
                                {"id": 2, "topic": "pui.replace", "rate": "state"},
                                {"id": 3, "topic": "pui.modal", "rate": "state"},
                                {"id": 4, "topic": "pui.toast", "rate": "state"},
                                {"id": 5, "topic": "pui.vibe", "rate": "state"},
                                {"id": 6, "topic": "pui.status", "rate": "state"},
                            ]},
                            {"slot": 1, "name": "usb_meter", "events": [
                                {"id": 0, "topic": "usb_meter.readout", "rate": "high"},
                            ]},
                        ],
                    }
                    ws_send(sock, json.dumps({"id": rid, "ok": True, "result": res}))
                elif op == "sys.sub":
                    with self.lock:
                        if sock in self.clients:
                            self.clients[sock]["sub_pui"] = True
                    ws_send(sock, json.dumps({"id": rid, "ok": True, "result": {"proto": 2, "mask": 129, "pex": {"pebble_ui": "*"}}}))
                elif op == "sys.ping":
                    ws_send(sock, json.dumps({"id": rid, "ok": True, "result": {"uptime_ms": int((time.monotonic() - self.t0) * 1000), "rev": 2}}))
                elif op == "fs.read" and params.get("path") == "cfg/pui_layout.json":
                    if os.path.exists(self.layout_path):
                        raw = open(self.layout_path, "rb").read()
                        ws_send(sock, json.dumps({"id": rid, "ok": True, "result": {"data": base64.b64encode(raw).decode(), "eof": True}}))
                    else:
                        ws_send(sock, json.dumps({"id": rid, "ok": False, "error": {"code": "not_found"}}))
                elif op == "fs.write" and params.get("path") == "cfg/pui_layout.json":
                    raw = base64.b64decode(params.get("data", ""))
                    open(self.layout_path, "wb").write(raw)
                    ws_send(sock, json.dumps({"id": rid, "ok": True, "result": {"bytes": len(raw)}}))
                elif op.startswith("pui."):
                    buf = ctypes.create_string_buffer(4096)
                    with self.lock:
                        rc = self.lib.pui_wrap_dispatch(self.core, op.encode(), json.dumps(params).encode(), buf, len(buf))
                    if rc >= 0:
                        out_frame = f'{{"id":{rid},"ok":true,"result":{buf.value.decode()}}}'
                        print(f"[pui_sim] RPC {op} -> {len(out_frame)} B", flush=True)
                        ws_send(sock, out_frame)
                    else:
                        print(f"[pui_sim] RPC {op} -> ERR {rc}", flush=True)
                        ws_send(sock, json.dumps({"id": rid, "ok": False, "error": {"code": "not_found" if rc == -11 else "bad_request"}}))
                else:
                    ws_send(sock, json.dumps({"id": rid, "ok": False, "error": {"code": "unknown_op"}}))
        except Exception as e:
            print(f"[pui_sim] client err: {e}", flush=True)
        finally:
            with self.lock:
                self.clients.pop(sock, None)
            try: sock.close()
            except Exception: pass

    def _ticker(self):
        while True:
            time.sleep(1.0)
            up_ms = int((time.monotonic() - self.t0) * 1000)
            heap_pct = 38 + ((up_ms // 1000) % 24)
            with self.lock:
                any_sub = any(st.get("sub_pui") for st in self.clients.values())
                self.lib.pui_wrap_tick(self.core, up_ms, heap_pct, b"SIM", 1 if any_sub else 0)

    def serve(self):
        threading.Thread(target=self._ticker, daemon=True).start()
        srv = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
        srv.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
        srv.bind((self.host, self.port))
        srv.listen(8)
        print(f"[pui_sim] Listening on ws://{self.host}:{self.port}/ws (C pui_core.c)", flush=True)
        while True:
            c, addr = srv.accept()
            threading.Thread(target=self._handle_client, args=(c, addr), daemon=True).start()

if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8765)
    a = ap.parse_args()
    PuiSimServer(a.host, a.port).serve()
