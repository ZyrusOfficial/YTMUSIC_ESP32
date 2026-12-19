"""Tiny local helper server: /config.json + /stream/<name> for firmware 'helper' items.

Files in --library are exposed as /stream/<filename-without-extension>. A helper item in the
firmware config points at http://<your-pc>:8000/stream/<name>; the ESP32 plays the raw bytes
(m4a or mp3 — the firmware sniffs the container). Stdlib only.
"""
import http.server
import json
import os
import pathlib
import re
import sys
import urllib.parse


class Handler(http.server.BaseHTTPRequestHandler):
    library = "."
    config_path = "config.json"

    def log_message(self, fmt, *args):  # quiet
        sys.stderr.write("[serve] " + fmt % args + "\n")

    def _send(self, code: int, body: bytes, ctype: str = "application/json"):
        self.send_response(code)
        self.send_header("Content-Type", ctype)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Connection", "close")
        self.end_headers()
        self.wfile.write(body)

    def do_GET(self):
        path = urllib.parse.unquote(urllib.parse.urlparse(self.path).path)
        if path in ("/", "/config.json"):
            try:
                with open(self.config_path, "rb") as f:
                    self._send(200, f.read())
            except OSError:
                self._send(404, b'{"error":"config.json not found"}')
            return
        m = re.match(r"^/stream/([\w.\- ]+)$", path)
        if m:
            name = m.group(1)
            base = os.path.basename(name)  # no traversal
            stem = os.path.splitext(base)[0]
            for ext in (".m4a", ".mp4", ".mp3", ".aac", ".ogg", ".flac"):
                candidate = pathlib.Path(self.library) / (stem + ext)
                if candidate.is_file():
                    data = candidate.read_bytes()
                    self._send(200, data, "application/octet-stream")
                    return
            self._send(404, b'{"error":"no such stream"}')
            return
        self._send(404, b'{"error":"not found"}')


def serve(port: int, config_path: str, library: str) -> int:
    Handler.config_path = config_path
    Handler.library = library
    srv = http.server.ThreadingHTTPServer(("0.0.0.0", port), Handler)
    print(f"[serve] http://0.0.0.0:{port}  config={config_path}  library={library}")
    print("[serve] firmware config URL example: "
          f"http://<your-pc-ip>:{port}/stream/<name>")
    try:
        srv.serve_forever()
    except KeyboardInterrupt:
        print("\n[serve] bye")
    return 0
