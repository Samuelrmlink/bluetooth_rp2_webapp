"""Host-side server for the BTGW web UI.

The board keeps /ws and /api. This process serves the HTML, JS, and CSS
because a board has little flash and few HTTP connections.
"""

__version__ = "0.1.0"
