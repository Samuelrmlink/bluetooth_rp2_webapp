#!/usr/bin/env python3
"""Serve the BTGW Web Bluetooth Console on HTTP and HTTPS across all interfaces.

Web Bluetooth requires a Secure Context:
  - On this PC:           http://localhost:8765/  (or https://localhost:8443/)
  - On phones / remote:   https://<LAN|Tailscale|WireGuard-IP>:8443/
    (Accept the self-signed certificate prompt once, or use Bluefy on iOS /
    Chrome on Android.)
"""
import argparse
import functools
import http.server
import os
import pathlib
import re
import socket
import ssl
import subprocess
import threading
import webbrowser


def discover_ipv4_addrs():
    """Return list of (iface, ip) for all non-loopback IPv4 interfaces."""
    out = []
    try:
        txt = subprocess.check_output(["ip", "-4", "-o", "addr", "show"], text=True)
        for line in txt.splitlines():
            m = re.match(r"\d+:\s+(\S+)\s+inet\s+(\d+\.\d+\.\d+\.\d+)/", line)
            if m and not m.group(2).startswith("127."):
                out.append((m.group(1), m.group(2)))
    except Exception:
        pass
    return out


def ensure_tls_cert(ips):
    """Create (or refresh) a self-signed TLS cert with SANs for localhost + all local IPs."""
    cache = pathlib.Path(os.environ.get("BTGW_CACHE_DIR", pathlib.Path.home() / ".cache" / "btgw")) / "ble_gui_tls"
    cache.mkdir(parents=True, exist_ok=True)
    cert = cache / "cert.pem"
    key = cache / "key.pem"
    san_file = cache / "san.txt"

    hostname = socket.gethostname()
    sans = ["DNS:localhost", f"DNS:{hostname}", f"DNS:{hostname}.local", "IP:127.0.0.1"]
    for _iface, ip in ips:
        sans.append(f"IP:{ip}")
    san_str = ",".join(dict.fromkeys(sans))
    stamp = f"v2:{san_str}"

    if cert.exists() and key.exists() and san_file.exists() and san_file.read_text().strip() == stamp:
        return cert, key

    subprocess.run(
        [
            "openssl", "req", "-x509", "-newkey", "ec",
            "-pkeyopt", "ec_paramgen_curve:prime256v1",
            "-keyout", str(key), "-out", str(cert),
            "-days", "365", "-nodes",
            "-subj", "/CN=BTGW BLE Console",
            "-addext", "basicConstraints=CA:FALSE",
            "-addext", "keyUsage=digitalSignature",
            "-addext", "extendedKeyUsage=serverAuth",
            "-addext", f"subjectAltName={san_str}",
        ],
        check=True,
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )
    san_file.write_text(stamp + "\n")
    return cert, key


class LoggingHandler(http.server.SimpleHTTPRequestHandler):
    protocol_label = "HTTP"

    def end_headers(self):
        self.send_header("Cache-Control", "no-store")
        super().end_headers()

    def log_message(self, fmt, *args):
        print(
            f"[{self.protocol_label}] {self.address_string()} - - [{self.log_date_time_string()}] {fmt % args}",
            flush=True,
        )


class ThreadingHTTPSServer(http.server.ThreadingHTTPServer):
    """Per-connection TLS handshake on worker threads so one stalled client never blocks accept()."""

    def __init__(self, server_address, RequestHandlerClass, ssl_context):
        super().__init__(server_address, RequestHandlerClass)
        self.ssl_context = ssl_context

    def finish_request(self, request, client_address):
        try:
            request.settimeout(15.0)
            tls_sock = self.ssl_context.wrap_socket(request, server_side=True)
            tls_sock.settimeout(None)
        except (ssl.SSLError, OSError) as e:
            print(f"[HTTPS] {client_address[0]}:{client_address[1]} TLS handshake failed: {e}", flush=True)
            return
        try:
            super().finish_request(tls_sock, client_address)
        finally:
            try:
                tls_sock.close()
            except OSError:
                pass


def main():
    ap = argparse.ArgumentParser(description="Serve the BTGW Web Bluetooth Console locally and over LAN/VPN")
    ap.add_argument("--bind", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    ap.add_argument("--port", type=int, default=8765, help="HTTP port (default: 8765)")
    ap.add_argument("--https-port", type=int, default=8443, help="HTTPS port for mobile/LAN Web Bluetooth (default: 8443, 0 to disable)")
    ap.add_argument("--no-open", action="store_true", help="Do not launch browser automatically")
    args = ap.parse_args()

    root = pathlib.Path(__file__).resolve().parent

    class HttpHandler(LoggingHandler):
        protocol_label = "HTTP"

    class HttpsHandler(LoggingHandler):
        protocol_label = "HTTPS"

    http_handler = functools.partial(HttpHandler, directory=str(root))
    https_handler = functools.partial(HttpsHandler, directory=str(root))
    http_srv = http.server.ThreadingHTTPServer((args.bind, args.port), http_handler)
    ips = discover_ipv4_addrs()

    https_srv = None
    if args.https_port > 0:
        try:
            cert, key = ensure_tls_cert(ips)
            ctx = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
            ctx.load_cert_chain(certfile=str(cert), keyfile=str(key))
            https_srv = ThreadingHTTPSServer((args.bind, args.https_port), https_handler, ctx)
            t = threading.Thread(target=https_srv.serve_forever, daemon=True)
            t.start()
        except Exception as e:
            print(f"Warning: HTTPS listener disabled ({e})", flush=True)

    print("BTGW Web Bluetooth Console listening:", flush=True)
    print(f"  This PC (HTTP):   http://localhost:{args.port}/", flush=True)
    if https_srv:
        print(f"  This PC (HTTPS):  https://localhost:{args.https_port}/", flush=True)
    for iface, ip in ips:
        if https_srv:
            print(f"  {iface:14s}  https://{ip}:{args.https_port}/  (HTTP: http://{ip}:{args.port}/)", flush=True)
        else:
            print(f"  {iface:14s}  http://{ip}:{args.port}/", flush=True)
    print("Note: Mobile/remote browsers require HTTPS (port "
          f"{args.https_port}) for Web Bluetooth (accept the self-signed cert once).", flush=True)

    if not args.no_open:
        webbrowser.open(f"http://localhost:{args.port}/")
    try:
        http_srv.serve_forever()
    except KeyboardInterrupt:
        print("\nStopped.", flush=True)
    finally:
        if https_srv:
            https_srv.shutdown()


if __name__ == "__main__":
    main()
