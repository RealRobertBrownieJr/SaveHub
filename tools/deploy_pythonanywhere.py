"""Deploy SaveHub backend to PythonAnywhere via the PythonAnywhere API.

Usage (PowerShell):
  $env:PYTHONANYWHERE_TOKEN = "<api token>"
  python tools\\deploy_pythonanywhere.py

Optional env vars:
  PYTHONANYWHERE_USER  (required)
  PYTHONANYWHERE_HOST  (default: www.pythonanywhere.com)

Uploads backend/server.py and pythonanywhere/wsgi.py, rewrites the web app WSGI
file and reloads the web app.

Set SAVEHUB_PA_SYNC_DATA=1 to also upload a checkpointed copy of
backend/data/savehub.db, icons and local archives. Only do that when the local
data folder is the source of truth, because it overwrites the live DB.
"""
from __future__ import annotations

import os
import sqlite3
import tempfile
import urllib.parse
import urllib.request
import uuid

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.dirname(HERE)
USER = os.environ.get("PYTHONANYWHERE_USER", "").strip()
HOST = os.environ.get("PYTHONANYWHERE_HOST", "www.pythonanywhere.com")
TOKEN = os.environ.get("PYTHONANYWHERE_TOKEN", "").strip()
DOMAIN = f"{USER}.pythonanywhere.com"
REMOTE_ROOT = f"/home/{USER}/savehub/"

if not TOKEN:
    raise SystemExit("Set PYTHONANYWHERE_TOKEN first (Account -> API Token).")
if not USER:
    raise SystemExit("Set PYTHONANYWHERE_USER to your PythonAnywhere username.")


def api_request(method: str, path: str, data: bytes | None = None, content_type: str | None = None):
    req = urllib.request.Request(
        f"https://{HOST}/api/v0/user/{USER}/" + path,
        data=data,
        method=method,
        headers={"Authorization": "Token " + TOKEN},
    )
    if content_type:
        req.add_header("Content-Type", content_type)
    with urllib.request.urlopen(req, timeout=120) as resp:
        return resp.status, resp.read()


def upload_file(local_path: str, remote_path: str):
    data = open(local_path, "rb").read()
    boundary = "----savehub" + uuid.uuid4().hex
    body = (
        f'--{boundary}\r\nContent-Disposition: form-data; name="content"; filename="savehub.bin"\r\n'
        f"Content-Type: application/octet-stream\r\n\r\n"
    ).encode() + data + f"\r\n--{boundary}--\r\n".encode()
    url = f"https://{HOST}/api/v0/user/{USER}/files/path{urllib.parse.quote(remote_path)}"
    req = urllib.request.Request(
        url,
        data=body,
        method="POST",
        headers={
            "Authorization": "Token " + TOKEN,
            "Content-Type": "multipart/form-data; boundary=" + boundary,
        },
    )
    with urllib.request.urlopen(req, timeout=180) as resp:
        print("upload", resp.status, remote_path)
        resp.read()


def snapshot_db(src: str, dst: str):
    s = sqlite3.connect(src)
    d = sqlite3.connect(dst)
    try:
        s.backup(d)
    finally:
        d.close()
        s.close()


def main():
    sys_sync = os.environ.get("SAVEHUB_PA_SYNC_DATA", "").strip() in ("1", "true", "yes")
    tmpdir = tempfile.mkdtemp(prefix="savehub-pa-")
    uploads = [
        (os.path.join(ROOT, "backend", "server.py"), REMOTE_ROOT + "server.py"),
        (os.path.join(ROOT, "pythonanywhere", "wsgi.py"), REMOTE_ROOT + "wsgi.py"),
    ]
    if sys_sync:
        db_copy = os.path.join(tmpdir, "savehub.db")
        snapshot_db(os.path.join(ROOT, "backend", "data", "savehub.db"), db_copy)
        uploads.append((db_copy, REMOTE_ROOT + "data/savehub.db"))
        objects = os.path.join(ROOT, "backend", "data", "objects")
        for sub in ("icons", "archives"):
            folder = os.path.join(objects, sub)
            if not os.path.isdir(folder):
                continue
            for name in sorted(os.listdir(folder)):
                uploads.append((os.path.join(folder, name), REMOTE_ROOT + f"data/objects/{sub}/{name}"))

    for local, remote in uploads:
        upload_file(local, remote)

    # Ensure web app points at the uploaded source directory and HTTPS is forced.
    form = urllib.parse.urlencode(
        {"source_directory": f"/home/{USER}/savehub", "force_https": "true"}
    ).encode()
    api_request("PUT", f"webapps/{DOMAIN}/", form, "application/x-www-form-urlencoded")

    # Replace the generated WSGI file so PythonAnywhere imports our adapter.
    wsgi_content = (
        "import sys\n"
        f"path = '/home/{USER}/savehub'\n"
        "if path not in sys.path:\n"
        "    sys.path.insert(0, path)\n"
        "from wsgi import application\n"
    ).encode()
    boundary = "----savehub" + uuid.uuid4().hex
    body = (
        f'--{boundary}\r\nContent-Disposition: form-data; name="content"; filename="wsgi.py"\r\n'
        f"Content-Type: application/octet-stream\r\n\r\n"
    ).encode() + wsgi_content + f"\r\n--{boundary}--\r\n".encode()
    url = f"https://{HOST}/api/v0/user/{USER}/files/path/var/www/{USER}_pythonanywhere_com_wsgi.py"
    req = urllib.request.Request(
        url,
        data=body,
        method="POST",
        headers={
            "Authorization": "Token " + TOKEN,
            "Content-Type": "multipart/form-data; boundary=" + boundary,
        },
    )
    with urllib.request.urlopen(req, timeout=60) as resp:
        print("wsgi", resp.status)
        resp.read()

    api_request("POST", f"webapps/{DOMAIN}/reload/", b"")
    print("reloaded https://" + DOMAIN)


if __name__ == "__main__":
    main()
