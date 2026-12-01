"""Called from the Android app. The desktop CLI remains python3 -m host."""


def serve(web, port, apps="", imports=""):
    """Serve the UI on loopback until the process stops.

    apps is a directory of embedded web apps (one child folder per id), or "".
    imports is the writable directory a zip upload is unpacked into, or "".
    """
    from .server import run_server

    run_server(
        str(web),
        "127.0.0.1",
        int(port),
        [],
        board=None,
        quiet=True,
        apps=str(apps) or None,
        imports=str(imports) or None,
    )
