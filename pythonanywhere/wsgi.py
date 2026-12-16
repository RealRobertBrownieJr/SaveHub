"""PythonAnywhere WSGI adapter for the SaveHub stdlib API server.

The backend in backend/server.py is a BaseHTTPRequestHandler; this module
translates WSGI requests into Handler invocations so the same code can be
served from PythonAnywhere's WSGI web app.
"""
from __future__ import annotations

import io
import json
import os
import sys
import traceback
from email.message import Message
from urllib.parse import unquote

BASE_DIR = os.path.dirname(os.path.abspath(__file__))
if BASE_DIR not in sys.path:
    sys.path.insert(0, BASE_DIR)

try:
    import server  # noqa: E402
except ImportError:
    sys.path.insert(0, os.path.join(BASE_DIR, "..", "backend"))
    import server  # noqa: E402

DATA_DIR = os.environ.get("SAVEHUB_DATA_DIR") or os.path.join(BASE_DIR, "data")


class HybridStorage(server.LocalStorage):
    """Local disk storage with fallback to the catbox URL map."""

    MAP_NAME = "_catbox_map.json"

    def __init__(self, root: str):
        super().__init__(root)
        self.map_path = os.path.join(root, self.MAP_NAME)

    def _catbox_url(self, key: str):
        try:
            with open(self.map_path, "r", encoding="utf-8") as f:
                return json.load(f).get(key)
        except Exception:
            return None

    def put_archive(self, key: str, src_path: str):
        # Large archives go to catbox when possible, otherwise local disk.
        try:
            size = os.path.getsize(src_path)
        except OSError:
            size = 0
        if size > 80 * 1024 * 1024:
            try:
                server.CatboxStorage(self.root).put_archive(key, src_path)
                return
            except Exception:
                if not os.path.exists(src_path):
                    raise
        super().put_archive(key, src_path)

    def open_archive(self, key: str):
        try:
            return super().open_archive(key)
        except FileNotFoundError:
            url = self._catbox_url(key)
            if not url:
                raise
            import urllib.request

            req = urllib.request.Request(url, headers={"User-Agent": "SaveHub/1.0"})
            resp = urllib.request.urlopen(req, timeout=60)
            size = int(resp.headers.get("Content-Length") or -1)
            return resp, size


_app = None


def get_app():
    global _app
    if _app is None:
        app = server.App(DATA_DIR)
        app.storage = HybridStorage(app.archives)
        _app = app
    return _app


def _make_headers(environ) -> Message:
    msg = Message()
    for k, v in environ.items():
        if k.startswith("HTTP_"):
            name = k[5:].replace("_", "-").title()
            msg[name] = v
        elif k == "CONTENT_TYPE" and v:
            msg["Content-Type"] = v
        elif k == "CONTENT_LENGTH" and v:
            msg["Content-Length"] = v
    return msg


def _parse_response(raw: bytes):
    head, _, body = raw.partition(b"\r\n\r\n")
    lines = head.split(b"\r\n")
    status_line = lines[0].decode("latin-1", "replace") if lines else "HTTP/1.1 500 Internal Server Error"
    parts = status_line.split(" ", 2)
    status = int(parts[1]) if len(parts) > 1 and parts[1].isdigit() else 500
    headers = []
    for line in lines[1:]:
        if b":" not in line:
            continue
        k, v = line.split(b":", 1)
        name = k.decode("latin-1").strip()
        value = v.decode("latin-1").strip()
        if name.lower() in ("content-length", "connection", "transfer-encoding"):
            continue
        headers.append((name, value))
    return status, headers, body


def application(environ, start_response):
    try:
        app = get_app()
        method = environ.get("REQUEST_METHOD", "GET").upper()
        path = environ.get("PATH_INFO", "/") or "/"
        qs = environ.get("QUERY_STRING", "")
        if qs:
            path = path + "?" + qs

        try:
            length = int(environ.get("CONTENT_LENGTH") or 0)
        except ValueError:
            length = 0
        # Stream the request body instead of buffering it whole in memory
        # so large save archives (100 MB+) do not exhaust the web worker.
        handler = server.Handler.__new__(server.Handler)
        handler.app = app
        handler.path = path
        handler.command = method
        handler.headers = _make_headers(environ)
        handler.rfile = environ["wsgi.input"] if length > 0 else io.BytesIO(b"")
        handler.wfile = io.BytesIO()
        handler.client_address = (environ.get("REMOTE_ADDR", "127.0.0.1"), 0)
        handler.request_version = "HTTP/1.1"
        handler.requestline = f"{method} {path} HTTP/1.1"
        handler.protocol_version = "HTTP/1.1"
        handler._headers_buffer = []
        handler.close_connection = True

        handler.dispatch(method)
        raw = handler.wfile.getvalue()
        status, headers, payload = _parse_response(raw)
    except Exception:
        traceback.print_exc()
        payload = b'{"error":{"code":"internal","message":"internal server error"}}'
        headers = [("Content-Type", "application/json; charset=utf-8")]
        status = 500

    if status == 204 or status == 304:
        payload = b""
    headers = [(k, v) for k, v in headers if k.lower() not in ("content-length", "connection")]
    headers.append(("Content-Length", str(len(payload))))
    start_response(f"{status} {_STATUS.get(status, 'OK')}", headers)
    return [payload]


_STATUS = {
    200: "OK", 201: "Created", 204: "No Content", 400: "Bad Request",
    401: "Unauthorized", 403: "Forbidden", 404: "Not Found", 405: "Method Not Allowed",
    409: "Conflict", 410: "Gone", 413: "Payload Too Large", 429: "Too Many Requests",
    500: "Internal Server Error",
}
