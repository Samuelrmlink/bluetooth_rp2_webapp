"""python3 -m host — serve the BTGW web UI and talk to boards."""

import argparse
import os
import sys

from .server import (
    ConfigError,
    default_web,
    parse_board,
    parse_mount,
    run_server,
)


def main(argv=None):
    parser = argparse.ArgumentParser(
        description="Serve the BTGW web UI and proxy one board or the LAN",
    )
    parser.add_argument("--web", default=None, help="directory that contains index.html")
    parser.add_argument("--addr", default="127.0.0.1", help="bind address (default 127.0.0.1)")
    parser.add_argument("--port", type=int, default=8080)
    parser.add_argument(
        "--board", default=None,
        help="direct mode: HOST or HOST:PORT (port defaults to 80)",
    )
    parser.add_argument(
        "--mount", action="append", default=[], metavar="PREFIX=DIR",
        help="extra static tree, repeatable: /printer=/path/to/web",
    )
    parser.add_argument(
        "--apps", default=None,
        help="directory of embedded web apps, one child folder per id",
    )
    parser.add_argument(
        "--imports", default=None,
        help="writable directory for imported web apps (default ~/.config/btgw/web-imports)",
    )
    parser.add_argument(
        "--packs", default=None,
        help="directory of versioned web packs served at /packs/",
    )
    parser.add_argument(
        "--https-port", type=int, default=0, metavar="PORT",
        help="optional HTTPS port running alongside HTTP (0 to disable)",
    )
    parser.add_argument(
        "--allow-targets", action="store_true",
        help="allow non-private hosts in /api/target/ and /ws/target/ dynamic proxy",
    )
    parser.add_argument(
        "--allow-remote-anker-login", action="store_true", default=False,
        help="allow non-loopback clients to call POST /api/host/anker/login (off by default)",
    )
    parser.add_argument(
        "--lan-mdns", action="store_true", default=False,
        help="enable local LAN mDNS browsing on UDP 5353 (off by default)",
    )
    parser.add_argument("--self-test", action="store_true")
    args = parser.parse_args(argv)
    if args.self_test:
        from .selftest import self_test
        self_test()
        return 0
    web = os.path.abspath(args.web) if args.web else default_web()
    try:
        mounts = [parse_mount(item) for item in args.mount]
        board = parse_board(args.board) if args.board else None
        run_server(
            web, args.addr, args.port, mounts, board, quiet=False,
            apps=args.apps, imports=args.imports,
            packs=args.packs, https_port=args.https_port,
            allow_targets=args.allow_targets,
            lan_mdns=args.lan_mdns,
            allow_remote_anker_login=args.allow_remote_anker_login,
        )
    except ConfigError as exc:
        sys.exit(str(exc))
    except FileNotFoundError as exc:
        sys.exit(str(exc))
    except OSError as exc:
        sys.exit(f"could not bind {args.addr}:{args.port} ({exc})")
    except KeyboardInterrupt:
        return 0
    return 0


if __name__ == "__main__":
    sys.exit(main())
