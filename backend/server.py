"""SaveHub API server. Python stdlib only.

Run: python backend/server.py --host 0.0.0.0 --port 8787 --data backend/data
"""
from __future__ import annotations

import argparse
import datetime
import hashlib
import hmac
import io
import json
import os
import re
import secrets
import shutil
import sqlite3
import sys
import threading
import time
import urllib.error
import urllib.request
import zipfile
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from urllib.parse import parse_qs, quote, urlparse

API_VERSION = "v1"
MAX_ARCHIVE_BYTES = 256 * 1024 * 1024         # compressed archive cap
MAX_UNPACKED_BYTES = 1024 * 1024 * 1024       # extracted size cap
MAX_ZIP_ENTRIES = 4000
MAX_ICON_BYTES = 512 * 1024
MAX_METADATA_BYTES = 64 * 1024

# ---------------------------------------------------------------------------
# database
# ---------------------------------------------------------------------------

SCHEMA = """
CREATE TABLE IF NOT EXISTS users (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    username TEXT NOT NULL UNIQUE COLLATE NOCASE,
    display_name TEXT NOT NULL,
    password_hash TEXT NOT NULL,
    salt TEXT NOT NULL,
    role TEXT NOT NULL DEFAULT 'user',
    created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS tokens (
    token_hash TEXT PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    created_at INTEGER NOT NULL,
    expires_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS devices (
    device_key_hash TEXT PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    created_at INTEGER NOT NULL,
    last_seen_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS games (
    title_id TEXT PRIMARY KEY,
    name TEXT NOT NULL,
    platform TEXT NOT NULL DEFAULT 'switch',
    icon_path TEXT,
    created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS saves (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    game_title_id TEXT NOT NULL,
    owner_id INTEGER REFERENCES users(id) ON DELETE SET NULL,
    uploader_name TEXT NOT NULL,
    title TEXT NOT NULL,
    description TEXT NOT NULL DEFAULT '',
    tags TEXT NOT NULL DEFAULT '[]',
    game_version TEXT NOT NULL DEFAULT '',
    required_dlc TEXT NOT NULL DEFAULT '',
    compatibility TEXT NOT NULL DEFAULT '',
    archive_path TEXT NOT NULL,
    archive_size INTEGER NOT NULL,
    archive_sha256 TEXT NOT NULL UNIQUE,
    unpacked_size INTEGER NOT NULL DEFAULT 0,
    file_count INTEGER NOT NULL DEFAULT 0,
    status TEXT NOT NULL DEFAULT 'approved',
    download_count INTEGER NOT NULL DEFAULT 0,
    created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS ratings (
    save_id INTEGER NOT NULL REFERENCES saves(id) ON DELETE CASCADE,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    rating INTEGER NOT NULL CHECK(rating BETWEEN 1 AND 5),
    created_at INTEGER NOT NULL,
    PRIMARY KEY (save_id, user_id)
);
CREATE TABLE IF NOT EXISTS reports (
    id INTEGER PRIMARY KEY AUTOINCREMENT,
    save_id INTEGER NOT NULL REFERENCES saves(id) ON DELETE CASCADE,
    reporter_id INTEGER REFERENCES users(id) ON DELETE SET NULL,
    reason TEXT NOT NULL,
    details TEXT NOT NULL DEFAULT '',
    status TEXT NOT NULL DEFAULT 'open',
    created_at INTEGER NOT NULL
);
CREATE TABLE IF NOT EXISTS uploads (
    upload_id TEXT PRIMARY KEY,
    user_id INTEGER NOT NULL REFERENCES users(id) ON DELETE CASCADE,
    meta TEXT NOT NULL,
    staging_path TEXT NOT NULL,
    sha256 TEXT,
    archive_size INTEGER NOT NULL DEFAULT 0,
    unpacked_size INTEGER NOT NULL DEFAULT 0,
    file_count INTEGER NOT NULL DEFAULT 0,
    state TEXT NOT NULL DEFAULT 'pending',
    created_at INTEGER NOT NULL
);
CREATE INDEX IF NOT EXISTS idx_saves_game ON saves(game_title_id, status);
CREATE INDEX IF NOT EXISTS idx_saves_owner ON saves(owner_id);
"""


class DB:
    def __init__(self, path: str):
        self.path = path
        self.lock = threading.RLock()
        self.conn = sqlite3.connect(path, check_same_thread=False)
        self.conn.row_factory = sqlite3.Row
        self.conn.execute("PRAGMA foreign_keys=ON")
        self.conn.execute("PRAGMA journal_mode=WAL")
        with self.lock:
            self.conn.executescript(SCHEMA)
            self.conn.commit()

    def query(self, sql, args=()):
        with self.lock:
            return self.conn.execute(sql, args).fetchall()

    def one(self, sql, args=()):
        with self.lock:
            return self.conn.execute(sql, args).fetchone()

    def run(self, sql, args=()):
        with self.lock:
            cur = self.conn.execute(sql, args)
            self.conn.commit()
            return cur


# ---------------------------------------------------------------------------
# helpers
# ---------------------------------------------------------------------------

USERNAME_RE = re.compile(r"^[A-Za-z0-9_.-]{3,32}$")


def now() -> int:
    return int(time.time())


def hash_password(password: str, salt: str) -> str:
    return hashlib.pbkdf2_hmac("sha256", password.encode(), bytes.fromhex(salt), 120000).hex()


def hash_token(token: str) -> str:
    return hashlib.sha256(token.encode()).hexdigest()


def compat_for_title_id(tid: str) -> str:
    """Switch 2 native titles use 04-prefixed title IDs; others are Switch 1 games
    whose saves work on both Switch 1 and Switch 2."""
    return "Switch 2 only" if (tid or "").lower().startswith("04") else "Switch 1 & Switch 2"


def safe_title_id(tid: str) -> str | None:
    if not tid:
        return None
    tid = tid.lower().replace("0x", "")
    if re.fullmatch(r"[0-9a-f]{16}", tid):
        return tid
    return None


def normalize_tags(tags) -> list[str]:
    if tags is None:
        return []
    if isinstance(tags, str):
        tags = [t.strip() for t in tags.split(",")]
    out = []
    for t in tags if isinstance(tags, list) else []:
        if not isinstance(t, str):
            continue
        t = t.strip()[:32]
        if t and t not in out:
            out.append(t)
    return out[:12]


# Executable / archive file types that should never be inside a save archive.
BLOCKED_EXTS = {
    ".exe", ".dll", ".com", ".sys", ".drv", ".ocx", ".cpl", ".scr", ".msi", ".msp",
    ".bat", ".cmd", ".ps1", ".psm1", ".vbs", ".vbe", ".js", ".jse", ".wsf", ".wsh", ".hta", ".lnk", ".reg",
    ".elf", ".so", ".dylib", ".jar", ".apk", ".appimage", ".deb", ".rpm", ".dmg",
    ".nro", ".nso", ".nsp", ".xci", ".nca", ".ncz", ".nsz", ".kip", ".npdm", ".pfs0",
    ".sh", ".bash", ".py", ".pl", ".rb",
    ".zip", ".rar", ".7z", ".tar", ".gz", ".tgz", ".bz2", ".xz",
}
# Signatures of known executables / nested archives.
BLOCKED_MAGICS = (b"NRO0", b"NSO0", b"PFS0", b"HFS0", b"HEAD", b"PK\x03\x04", b"\x7fELF", b"MZ")


def validate_zip(path: str) -> dict:
    """Validate untrusted zip. Returns stats or raises ValueError.

    Only save-like archives are accepted: zip-slip/symlink/encryption checks,
    size/entry caps, blocked executable/archive extensions and magic headers.
    """
    try:
        zf = zipfile.ZipFile(path)
    except (zipfile.BadZipFile, OSError) as exc:
        raise ValueError(f"not a valid zip archive: {exc}") from exc

    with zf:
        infos = zf.infolist()
        if not infos:
            raise ValueError("archive is empty")
        if len(infos) > MAX_ZIP_ENTRIES:
            raise ValueError(f"too many entries ({len(infos)} > {MAX_ZIP_ENTRIES})")
        total = 0
        files = 0
        for info in infos:
            name = info.filename
            if "\x00" in name:
                raise ValueError("archive entry contains NUL byte")
            if len(name) > 240:
                raise ValueError("archive entry name too long")
            # normalize separators; reject Windows drive/UNC and absolute paths
            norm = name.replace("\\", "/")
            if norm.startswith("/"):
                raise ValueError(f"absolute path in archive: {name}")
            parts = [p for p in norm.split("/") if p not in ("", ".")]
            if any(p == ".." for p in parts):
                raise ValueError(f"path traversal in archive: {name}")
            if parts and ":" in parts[0]:
                raise ValueError(f"drive-qualified path in archive: {name}")
            # symlink check (unix mode high bits)
            mode = (info.external_attr >> 16) & 0o170000
            if mode == 0o120000:
                raise ValueError(f"symlink entry rejected: {name}")
            if info.flag_bits & 0x1:
                raise ValueError("encrypted zip entries are not supported")
            total += info.file_size
            if total > MAX_UNPACKED_BYTES:
                raise ValueError("archive expands beyond size limit")
            if not name.endswith("/"):
                files += 1
                ext = os.path.splitext(parts[-1])[1].lower() if parts else ""
                if ext in BLOCKED_EXTS:
                    raise ValueError(f"executable/archive entry rejected: {name}")
                try:
                    with zf.open(info) as fh:
                        head = fh.read(8)
                except Exception as exc:
                    raise ValueError(f"cannot read archive entry {name}: {exc}") from exc
                if any(head.startswith(m) for m in BLOCKED_MAGICS):
                    raise ValueError(f"malicious file signature rejected: {name}")
        if files == 0:
            raise ValueError("archive contains no files")
        return {"unpacked_size": total, "file_count": files}


def archive_sha256(path: str) -> str:
    h = hashlib.sha256()
    with open(path, "rb") as f:
        while True:
            b = f.read(1024 * 1024)
            if not b:
                break
            h.update(b)
    return h.hexdigest()


def copy_limited(src, dst, limit: int, length: int | None = None) -> int:
    """Copy raw body from src to dst, bounded by limit and optional expected length."""
    n = 0
    reader = getattr(src, "read1", src.read)
    with open(dst, "wb") as out:
        while True:
            want = 256 * 1024
            if length is not None:
                if n >= length:
                    break
                want = min(want, length - n)
            chunk = reader(want)
            if not chunk:
                break
            n += len(chunk)
            if n > limit:
                raise ValueError("body exceeds size limit")
            out.write(chunk)
    if length is not None and n < length:
        raise ValueError("incomplete request body")
    return n


# ---------------------------------------------------------------------------
# rate limiting (in memory token bucket per key)
# ---------------------------------------------------------------------------

class RateLimiter:
    def __init__(self):
        self.lock = threading.Lock()
        self.buckets: dict[str, tuple[float, float]] = {}

    def allow(self, key: str, rate: float, burst: float) -> bool:
        now_t = time.monotonic()
        with self.lock:
            tokens, last = self.buckets.get(key, (burst, now_t))
            tokens = min(burst, tokens + (now_t - last) * rate)
            if tokens < 1:
                self.buckets[key] = (tokens, now_t)
                return False
            self.buckets[key] = (tokens - 1, now_t)
            return True


# ---------------------------------------------------------------------------
# archive object storage (local disk or S3-compatible / Cloudflare R2)
# ---------------------------------------------------------------------------

class LocalStorage:
    def __init__(self, root: str):
        self.root = root
        os.makedirs(root, exist_ok=True)

    def put_archive(self, key: str, src_path: str):
        os.replace(src_path, os.path.join(self.root, os.path.basename(key)))

    def open_archive(self, key: str):
        p = os.path.join(self.root, os.path.basename(key))
        if not os.path.isfile(p):
            raise FileNotFoundError(key)
        return open(p, "rb"), os.path.getsize(p)

    def delete_archive(self, key: str):
        try:
            os.remove(os.path.join(self.root, os.path.basename(key)))
        except OSError:
            pass


class R2Storage:
    """Minimal S3-compatible client using AWS SigV4 (stdlib only)."""

    def __init__(self):
        self.endpoint = os.environ["SAVEHUB_R2_ENDPOINT"].rstrip("/")
        self.bucket = os.environ["SAVEHUB_R2_BUCKET"]
        self.access = os.environ["SAVEHUB_R2_ACCESS_KEY_ID"]
        self.secret = os.environ["SAVEHUB_R2_SECRET_ACCESS_KEY"]
        self.region = os.environ.get("SAVEHUB_R2_REGION", "auto")

    def _signed(self, method: str, key: str, payload_hash: str):
        host = urlparse(self.endpoint).netloc
        canonical_uri = "/" + self.bucket + "/" + quote(key, safe="/")
        now = datetime.datetime.now(datetime.timezone.utc)
        amz_date = now.strftime("%Y%m%dT%H%M%SZ")
        datestamp = now.strftime("%Y%m%d")
        headers = {
            "host": host,
            "x-amz-content-sha256": payload_hash,
            "x-amz-date": amz_date,
        }
        signed_headers = ";".join(sorted(headers))
        canonical_headers = "".join(f"{k}:{headers[k]}\n" for k in sorted(headers))
        canonical_request = "\n".join(
            [method, canonical_uri, "", canonical_headers, signed_headers, payload_hash]
        )
        scope = f"{datestamp}/{self.region}/s3/aws4_request"
        string_to_sign = "\n".join(
            [
                "AWS4-HMAC-SHA256",
                amz_date,
                scope,
                hashlib.sha256(canonical_request.encode()).hexdigest(),
            ]
        )

        def _hm(key_bytes: bytes, msg: str) -> bytes:
            return hmac.new(key_bytes, msg.encode(), hashlib.sha256).digest()

        k_date = _hm(("AWS4" + self.secret).encode(), datestamp)
        k_region = _hm(k_date, self.region)
        k_service = _hm(k_region, "s3")
        k_signing = _hm(k_service, "aws4_request")
        signature = hmac.new(k_signing, string_to_sign.encode(), hashlib.sha256).hexdigest()
        auth = (
            f"AWS4-HMAC-SHA256 Credential={self.access}/{scope}, "
            f"SignedHeaders={signed_headers}, Signature={signature}"
        )
        request_headers = {
            "Host": host,
            "x-amz-content-sha256": payload_hash,
            "x-amz-date": amz_date,
            "Authorization": auth,
        }
        return self.endpoint + canonical_uri, request_headers

    def put_archive(self, key: str, src_path: str):
        with open(src_path, "rb") as f:
            data = f.read()
        payload_hash = hashlib.sha256(data).hexdigest()
        url, headers = self._signed("PUT", key, payload_hash)
        req = urllib.request.Request(url, data=data, headers=headers, method="PUT")
        with urllib.request.urlopen(req, timeout=60) as resp:
            if resp.status not in (200, 201):
                raise RuntimeError(f"R2 PUT failed: HTTP {resp.status}")

    def open_archive(self, key: str):
        empty_hash = hashlib.sha256(b"").hexdigest()
        url, headers = self._signed("GET", key, empty_hash)
        req = urllib.request.Request(url, headers=headers, method="GET")
        try:
            resp = urllib.request.urlopen(req, timeout=60)
        except urllib.error.HTTPError as e:
            if e.code == 404:
                raise FileNotFoundError(key) from e
            raise
        size = int(resp.headers.get("Content-Length") or -1)
        return resp, size

    def delete_archive(self, key: str):
        empty_hash = hashlib.sha256(b"").hexdigest()
        url, headers = self._signed("DELETE", key, empty_hash)
        req = urllib.request.Request(url, headers=headers, method="DELETE")
        try:
            urllib.request.urlopen(req, timeout=30).close()
        except Exception:
            pass


class CatboxStorage:
    """Anonymous catbox.moe storage (no account). Key -> URL map is kept in a JSON file."""

    API = "https://catbox.moe/user/api.php"
    MAP_NAME = "_catbox_map.json"

    def __init__(self, root: str):
        self.root = root
        os.makedirs(root, exist_ok=True)
        self.map_path = os.path.join(root, self.MAP_NAME)
        self.lock = threading.Lock()

    def _load_map(self) -> dict:
        try:
            with open(self.map_path, "r", encoding="utf-8") as f:
                return json.load(f)
        except Exception:
            return {}

    def _save_map(self, m: dict):
        tmp = self.map_path + ".tmp"
        with open(tmp, "w", encoding="utf-8") as f:
            json.dump(m, f)
        os.replace(tmp, self.map_path)

    def put_archive(self, key: str, src_path: str):
        with self.lock:
            m = self._load_map()
            if key in m:
                try:
                    os.remove(src_path)
                except OSError:
                    pass
                return
        boundary = "----SaveHub" + secrets.token_hex(8)
        filename = os.path.basename(key)
        with open(src_path, "rb") as f:
            data = f.read()
        parts = [
            f"--{boundary}\r\nContent-Disposition: form-data; name=\"reqtype\"\r\n\r\nfileupload\r\n".encode(),
            (f"--{boundary}\r\nContent-Disposition: form-data; name=\"fileToUpload\"; filename=\"{filename}\"\r\n"
             f"Content-Type: application/zip\r\n\r\n").encode() + data + b"\r\n",
            f"--{boundary}--\r\n".encode(),
        ]
        body = b"".join(parts)
        req = urllib.request.Request(
            self.API, data=body, method="POST",
            headers={
                "Content-Type": f"multipart/form-data; boundary={boundary}",
                "User-Agent": "SaveHub/1.0",
            },
        )
        with urllib.request.urlopen(req, timeout=120) as resp:
            url = resp.read().decode("utf-8", "replace").strip()
        if not url.startswith("https://files.catbox.moe/"):
            raise RuntimeError(f"catbox upload failed: {url[:200]}")
        with self.lock:
            m = self._load_map()
            m[key] = url
            self._save_map(m)
        try:
            os.remove(src_path)
        except OSError:
            pass

    def open_archive(self, key: str):
        with self.lock:
            url = self._load_map().get(key)
        if not url:
            raise FileNotFoundError(key)
        req = urllib.request.Request(url, headers={"User-Agent": "SaveHub/1.0"})
        try:
            resp = urllib.request.urlopen(req, timeout=60)
        except urllib.error.HTTPError as e:
            if e.code == 404:
                raise FileNotFoundError(key) from e
            raise
        size = int(resp.headers.get("Content-Length") or -1)
        return resp, size

    def delete_archive(self, key: str):
        # Anonymous catbox uploads cannot be deleted remotely; drop the mapping so it is no longer served.
        with self.lock:
            m = self._load_map()
            if key in m:
                m.pop(key, None)
                self._save_map(m)


def make_storage(archives_dir: str):
    mode = os.environ.get("SAVEHUB_STORAGE", "local").strip().lower()
    if mode == "r2":
        return R2Storage()
    if mode == "catbox":
        return CatboxStorage(archives_dir)
    return LocalStorage(archives_dir)


# ---------------------------------------------------------------------------
# application
# ---------------------------------------------------------------------------

class App:
    def __init__(self, data_dir: str, storage=None):
        self.data_dir = os.path.abspath(data_dir)
        self.objects = os.path.join(self.data_dir, "objects")
        self.archives = os.path.join(self.objects, "archives")
        self.icons = os.path.join(self.objects, "icons")
        self.staging = os.path.join(self.data_dir, "staging")
        for d in (self.objects, self.archives, self.icons, self.staging):
            os.makedirs(d, exist_ok=True)
        self.db = DB(os.path.join(self.data_dir, "savehub.db"))
        self.limiter = RateLimiter()
        self.token_ttl = 60 * 60 * 24 * 365 * 10
        self.storage = storage or make_storage(self.archives)
        # Normalize compatibility labels (older uploads were all tagged Switch 2).
        try:
            for r in self.db.query("SELECT id, game_title_id, compatibility FROM saves"):
                c = compat_for_title_id(r["game_title_id"])
                if r["compatibility"] != c:
                    self.db.run("UPDATE saves SET compatibility=? WHERE id=?", (c, r["id"]))
        except Exception:
            pass

    # ---- auth ----
    def issue_token(self, user_id: int) -> str:
        token = secrets.token_urlsafe(32)
        t = now()
        self.db.run(
            "INSERT INTO tokens(token_hash,user_id,created_at,expires_at) VALUES(?,?,?,?)",
            (hash_token(token), user_id, t, t + self.token_ttl),
        )
        return token

    def auth_user(self, headers) -> sqlite3.Row | None:
        auth = headers.get("Authorization", "")
        if not auth.startswith("Bearer "):
            return None
        tok = auth[7:].strip()
        if not tok:
            return None
        row = self.db.one("SELECT * FROM tokens WHERE token_hash=?", (hash_token(tok),))
        if not row or row["expires_at"] < now():
            return None
        return self.db.one("SELECT * FROM users WHERE id=?", (row["user_id"],))

    # ---- serialization ----
    def user_json(self, u: sqlite3.Row, include_private=False) -> dict:
        d = {
            "id": u["id"],
            "username": u["username"],
            "display_name": u["display_name"],
            "role": u["role"],
            "created_at": u["created_at"],
        }
        cnt = self.db.one("SELECT COUNT(*) AS c FROM saves WHERE owner_id=? AND status='approved'", (u["id"],))
        d["upload_count"] = cnt["c"] if cnt else 0
        if include_private:
            d["email"] = None
        return d

    def game_json(self, g: sqlite3.Row, base: str = "") -> dict:
        tid = g["title_id"]
        save_count = self.db.one(
            "SELECT COUNT(*) AS c FROM saves WHERE game_title_id=? AND status='approved'", (tid,)
        )["c"]
        downloads = self.db.one(
            "SELECT COALESCE(SUM(download_count),0) AS d FROM saves WHERE game_title_id=? AND status='approved'",
            (tid,),
        )["d"]
        return {
            "title_id": tid,
            "name": g["name"],
            "platform": g["platform"],
            "icon_url": f"/api/{API_VERSION}/games/{tid}/icon" if g["icon_path"] else None,
            "save_count": save_count,
            "download_count": downloads,
        }

    def save_json(self, s: sqlite3.Row) -> dict:
        r = self.db.one(
            "SELECT COALESCE(AVG(rating),0) AS avg, COUNT(*) AS c FROM ratings WHERE save_id=?", (s["id"],)
        )
        try:
            tags = json.loads(s["tags"])
        except Exception:
            tags = []
        g = self.db.one("SELECT name FROM games WHERE title_id=?", (s["game_title_id"],))
        return {
            "id": s["id"],
            "game_title_id": s["game_title_id"],
            "game_name": g["name"] if g else s["game_title_id"],
            "uploader": {"id": s["owner_id"], "username": s["uploader_name"]},
            "title": s["title"],
            "description": s["description"],
            "tags": tags,
            "game_version": s["game_version"],
            "required_dlc": s["required_dlc"],
            "compatibility": s["compatibility"],
            "file_size": s["archive_size"],
            "unpacked_size": s["unpacked_size"],
            "file_count": s["file_count"],
            "sha256": s["archive_sha256"],
            "status": s["status"],
            "download_count": s["download_count"],
            "rating": {"average": round(r["avg"], 2), "count": r["c"]},
            "created_at": s["created_at"],
            "download_url": f"/api/{API_VERSION}/saves/{s['id']}/download",
            "screenshots": [],
        }

    # ---- feed / listing ----
    def list_saves(self, where: str, args: list, sort: str, limit: int, offset: int):
        order = {
            "newest": "s.created_at DESC, s.id DESC",
            "downloads": "s.download_count DESC, s.created_at DESC, s.id DESC",
            "rating": "avg_rating DESC, rating_count DESC, s.created_at DESC, s.id DESC",
            "popular": "(s.download_count + avg_rating * rating_count * 5 + rating_count * 10) DESC, s.created_at DESC, s.id DESC",
        }.get(sort, "s.created_at DESC, s.id DESC")
        base = (
            "SELECT s.*, COALESCE((SELECT AVG(rating) FROM ratings r WHERE r.save_id=s.id),0) AS avg_rating, "
            "(SELECT COUNT(*) FROM ratings r WHERE r.save_id=s.id) AS rating_count FROM saves s WHERE "
            "s.status='approved' " + where + " ORDER BY " + order + " LIMIT ? OFFSET ?"
        )
        rows = self.db.query(base, (*args, limit, offset))
        return [self.save_json(r) for r in rows]

    def ensure_game(self, title_id: str, name: str | None):
        existing = self.db.one("SELECT * FROM games WHERE title_id=?", (title_id,))
        if existing:
            if name and existing["name"] in ("", title_id) and name != existing["name"]:
                self.db.run("UPDATE games SET name=? WHERE title_id=?", (name, title_id))
                return self.db.one("SELECT * FROM games WHERE title_id=?", (title_id,))
            return existing
        self.db.run(
            "INSERT INTO games(title_id,name,created_at) VALUES(?,?,?)",
            (title_id, (name or title_id)[:120], now()),
        )
        return self.db.one("SELECT * FROM games WHERE title_id=?", (title_id,))


# ---------------------------------------------------------------------------
# HTTP handler
# ---------------------------------------------------------------------------

class Handler(BaseHTTPRequestHandler):
    app: App = None  # type: ignore
    protocol_version = "HTTP/1.1"
    server_version = "SaveHub/0.1"

    # --- low level ---
    def log_message(self, fmt, *args):
        sys.stderr.write("[%s] %s\n" % (self.log_date_time_string(), fmt % args))

    def client_ip(self) -> str:
        fwd = self.headers.get("X-Forwarded-For")
        if fwd:
            return fwd.split(",")[0].strip()
        return self.client_address[0]

    def send_json(self, status: int, obj, extra_headers: dict | None = None):
        body = json.dumps(obj, separators=(",", ":")).encode()
        self.send_response(status)
        self.send_header("Content-Type", "application/json; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        if extra_headers:
            for k, v in extra_headers.items():
                self.send_header(k, v)
        self.end_headers()
        self.wfile.write(body)

    def error(self, status: int, message: str, code: str = "error"):
        self.send_json(status, {"error": {"code": code, "message": message}})

    def read_json(self) -> dict:
        length = int(self.headers.get("Content-Length") or 0)
        if length < 0 or length > MAX_METADATA_BYTES:
            raise ValueError("request body too large")
        raw = self.rfile.read(length) if length else b""
        if not raw:
            return {}
        try:
            obj = json.loads(raw.decode("utf-8"))
        except Exception as exc:
            raise ValueError(f"invalid JSON: {exc}") from exc
        if not isinstance(obj, dict):
            raise ValueError("JSON object expected")
        return obj

    def require_auth(self) -> sqlite3.Row | None:
        user = self.app.auth_user(self.headers)
        if not user:
            self.error(401, "authentication required", "unauthorized")
        return user

    def require_admin(self) -> sqlite3.Row | None:
        user = self.require_auth()
        if user and user["role"] != "admin":
            self.error(403, "admin role required", "forbidden")
            return None
        return user

    def rate(self, bucket: str, rate: float, burst: float) -> bool:
        key = f"{bucket}:{self.client_ip()}"
        if not self.app.limiter.allow(key, rate, burst):
            self.error(429, "rate limit exceeded", "rate_limited")
            return False
        return True

    def route(self, method: str):
        parsed = urlparse(self.path)
        path = parsed.path.rstrip("/") or "/"
        qs = parse_qs(parsed.query)
        parts = [p for p in path.split("/") if p]
        app = self.app

        def q(name, default=None):
            v = qs.get(name)
            return v[0] if v else default

        # ---- health / meta ----
        if method == "GET" and path == "/api/v1/health":
            self.send_json(200, {"ok": True, "service": "savehub", "version": API_VERSION, "time": now()})
            return
        if method == "GET" and path == "/api/v1/stats":
            saves = app.db.one("SELECT COUNT(*) AS c FROM saves WHERE status='approved'")["c"]
            games = app.db.one(
                "SELECT COUNT(*) AS c FROM games WHERE EXISTS "
                "(SELECT 1 FROM saves s WHERE s.game_title_id=games.title_id AND s.status='approved')"
            )["c"]
            downloads = app.db.one(
                "SELECT COALESCE(SUM(download_count),0) AS d FROM saves WHERE status='approved'"
            )["d"]
            self.send_json(200, {"saves": saves, "games": games, "downloads": downloads})
            return
        if method == "GET" and path == "/api/v1/meta":
            self.send_json(200, {
                "api_versions": [API_VERSION],
                "max_archive_bytes": MAX_ARCHIVE_BYTES,
                "max_unpacked_bytes": MAX_UNPACKED_BYTES,
                "max_zip_entries": MAX_ZIP_ENTRIES,
                "max_icon_bytes": MAX_ICON_BYTES,
            })
            return

        # ---- auth ----
        if method == "POST" and path == "/api/v1/auth/register":
            if not self.rate("register", 10 / 60.0, 50):
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            username = str(body.get("username", "")).strip()
            password = str(body.get("password", ""))
            display = str(body.get("display_name", "")).strip() or username
            if not USERNAME_RE.match(username):
                return self.error(400, "username must be 3-32 chars: letters, digits, _ . -", "invalid_username")
            if len(password) < 8 or len(password) > 128:
                return self.error(400, "password must be 8-128 characters", "weak_password")
            if app.db.one("SELECT id FROM users WHERE username=?", (username,)):
                return self.error(409, "username already taken", "username_taken")
            salt = secrets.token_hex(16)
            cur = app.db.run(
                "INSERT INTO users(username,display_name,password_hash,salt,created_at) VALUES(?,?,?,?,?)",
                (username, display[:64], hash_password(password, salt), salt, now()),
            )
            uid = cur.lastrowid
            token = app.issue_token(uid)
            user = app.db.one("SELECT * FROM users WHERE id=?", (uid,))
            return self.send_json(201, {"token": token, "user": app.user_json(user)})

        if method == "POST" and path == "/api/v1/auth/device":
            if not self.rate("device_auth", 30 / 60.0, 30):
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            device_key = str(body.get("device_key", "")).strip()
            if len(device_key) < 16 or len(device_key) > 128:
                return self.error(400, "device_key must be 16-128 characters", "invalid_device_key")
            display = str(body.get("display_name", "")).strip()[:64]
            key_hash = hash_token(device_key)
            dev = app.db.one("SELECT * FROM devices WHERE device_key_hash=?", (key_hash,))
            created = False
            if dev:
                user = app.db.one("SELECT * FROM users WHERE id=?", (dev["user_id"],))
                app.db.run("UPDATE devices SET last_seen_at=? WHERE device_key_hash=?", (now(), key_hash))
                if display and user and display != user["display_name"]:
                    app.db.run("UPDATE users SET display_name=? WHERE id=?", (display, user["id"]))
                    user = app.db.one("SELECT * FROM users WHERE id=?", (user["id"],))
            else:
                base = re.sub(r"[^A-Za-z0-9]", "", display).lower()[:16] or "player"
                if len(base) < 3:
                    base = "player"
                username = None
                for _ in range(20):
                    cand = f"{base}_{secrets.token_hex(3)}"
                    if not app.db.one("SELECT id FROM users WHERE username=?", (cand,)):
                        username = cand
                        break
                if not username:
                    return self.error(500, "could not allocate username", "server_error")
                salt = secrets.token_hex(16)
                # device accounts have no user-chosen password; store an unguessable random one
                pw = secrets.token_hex(24)
                cur = app.db.run(
                    "INSERT INTO users(username,display_name,password_hash,salt,created_at) VALUES(?,?,?,?,?)",
                    (username, display or username, hash_password(pw, salt), salt, now()),
                )
                uid = cur.lastrowid
                app.db.run(
                    "INSERT INTO devices(device_key_hash,user_id,created_at,last_seen_at) VALUES(?,?,?,?)",
                    (key_hash, uid, now(), now()),
                )
                user = app.db.one("SELECT * FROM users WHERE id=?", (uid,))
                created = True
            token = app.issue_token(user["id"])
            return self.send_json(201 if created else 200, {"token": token, "user": app.user_json(user), "created": created})

        if method == "POST" and path == "/api/v1/auth/login":
            if not self.rate("login", 30 / 60.0, 20):
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            username = str(body.get("username", "")).strip()
            password = str(body.get("password", ""))
            u = app.db.one("SELECT * FROM users WHERE username=?", (username,))
            if not u or not hmac.compare_digest(u["password_hash"], hash_password(password, u["salt"])):
                return self.error(401, "invalid username or password", "bad_credentials")
            token = app.issue_token(u["id"])
            return self.send_json(200, {"token": token, "user": app.user_json(u)})

        if method == "POST" and path == "/api/v1/auth/logout":
            user = self.require_auth()
            if not user:
                return
            auth = self.headers.get("Authorization", "")[7:].strip()
            app.db.run("DELETE FROM tokens WHERE token_hash=?", (hash_token(auth),))
            return self.send_json(200, {"ok": True})

        # ---- users ----
        if method == "GET" and path == "/api/v1/users/me":
            user = self.require_auth()
            if not user:
                return
            d = app.user_json(user, include_private=True)
            saves = app.db.query(
                "SELECT * FROM saves WHERE owner_id=? ORDER BY created_at DESC LIMIT 50", (user["id"],)
            )
            d["saves"] = [app.save_json(s) for s in saves]
            d["rating_count"] = app.db.one("SELECT COUNT(*) AS c FROM ratings WHERE user_id=?", (user["id"],))["c"]
            return self.send_json(200, d)

        if method == "PATCH" and path == "/api/v1/users/me":
            user = self.require_auth()
            if not user:
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            new_username = user["username"]
            new_display = user["display_name"]
            if "username" in body:
                cand = str(body.get("username", "")).strip()
                if not USERNAME_RE.match(cand):
                    return self.error(400, "username must be 3-32 chars: letters, digits, _ . -", "invalid_username")
                clash = app.db.one("SELECT id FROM users WHERE username=? AND id<>?", (cand, user["id"]))
                if clash:
                    return self.error(409, "username already taken", "username_taken")
                new_username = cand
            if "display_name" in body:
                cand = str(body.get("display_name", "")).strip()[:64]
                if cand:
                    new_display = cand
            if new_username != user["username"]:
                with app.db.lock:
                    app.db.run("UPDATE users SET username=?, display_name=? WHERE id=?", (new_username, new_display, user["id"]))
                    app.db.run("UPDATE saves SET uploader_name=? WHERE owner_id=?", (new_username, user["id"]))
            elif new_display != user["display_name"]:
                app.db.run("UPDATE users SET display_name=? WHERE id=?", (new_display, user["id"]))
            u = app.db.one("SELECT * FROM users WHERE id=?", (user["id"],))
            return self.send_json(200, app.user_json(u))

        m = re.fullmatch(r"/api/v1/users/([A-Za-z0-9_.-]{3,32})", path)
        if method == "GET" and m:
            u = app.db.one("SELECT * FROM users WHERE username=?", (m.group(1),))
            if not u:
                return self.error(404, "user not found", "not_found")
            d = app.user_json(u)
            saves = app.db.query(
                "SELECT * FROM saves WHERE owner_id=? AND status='approved' ORDER BY created_at DESC LIMIT 50",
                (u["id"],),
            )
            d["saves"] = [app.save_json(s) for s in saves]
            return self.send_json(200, d)

        # ---- games ----
        if method == "GET" and path == "/api/v1/games":
            query = (q("q") or "").strip()
            limit = min(200, max(1, int(q("limit") or 100)))
            if query:
                like = f"%{query}%"
                rows = app.db.query(
                    "SELECT * FROM games g WHERE (g.name LIKE ? OR g.title_id LIKE ?) AND EXISTS "
                    "(SELECT 1 FROM saves s WHERE s.game_title_id=g.title_id AND s.status='approved') "
                    "ORDER BY g.name COLLATE NOCASE LIMIT ?",
                    (like, like, limit),
                )
            else:
                rows = app.db.query(
                    "SELECT * FROM games g WHERE EXISTS "
                    "(SELECT 1 FROM saves s WHERE s.game_title_id=g.title_id AND s.status='approved') "
                    "ORDER BY g.name COLLATE NOCASE LIMIT ?",
                    (limit,),
                )
            return self.send_json(200, {"games": [app.game_json(g) for g in rows], "count": len(rows)})

        m = re.fullmatch(r"/api/v1/games/([0-9a-fA-F]{16})", path)
        if method == "GET" and m:
            tid = m.group(1).lower()
            g = app.db.one("SELECT * FROM games WHERE title_id=?", (tid,))
            if not g:
                return self.error(404, "game not found", "not_found")
            d = app.game_json(g)
            d["saves"] = app.list_saves("AND s.game_title_id=?", [tid], q("sort") or "newest", 50, 0)
            return self.send_json(200, d)

        m = re.fullmatch(r"/api/v1/games/([0-9a-fA-F]{16})/icon", path)
        if m and method == "GET":
            tid = m.group(1).lower()
            g = app.db.one("SELECT * FROM games WHERE title_id=?", (tid,))
            if not g or not g["icon_path"]:
                return self.error(404, "no icon", "not_found")
            p = os.path.join(app.icons, os.path.basename(g["icon_path"]))
            if not os.path.isfile(p):
                return self.error(404, "no icon", "not_found")
            with open(p, "rb") as f:
                data = f.read()
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Content-Length", str(len(data)))
            self.send_header("Cache-Control", "public, max-age=86400")
            self.end_headers()
            self.wfile.write(data)
            return
        if m and method == "PUT":
            user = self.require_auth()
            if not user:
                return
            if not self.rate("icon", 20 / 60.0, 20):
                return
            tid = m.group(1).lower()
            length = int(self.headers.get("Content-Length") or 0)
            if length <= 0 or length > MAX_ICON_BYTES:
                return self.error(413, "icon must be 1..512 KiB", "too_large")
            data = self.rfile.read(length)
            if not (data[:3] == b"\xff\xd8\xff" or data[:8] == b"\x89PNG\r\n\x1a\n"):
                return self.error(400, "icon must be JPEG or PNG", "bad_icon")
            g = app.db.one("SELECT * FROM games WHERE title_id=?", (tid,))
            if not g:
                return self.error(404, "game not found", "not_found")
            ext = ".jpg" if data[:2] == b"\xff\xd8" else ".png"
            name = f"{tid}{ext}"
            with open(os.path.join(app.icons, name), "wb") as f:
                f.write(data)
            app.db.run("UPDATE games SET icon_path=? WHERE title_id=?", (name, tid))
            return self.send_json(200, {"ok": True, "icon_url": f"/api/{API_VERSION}/games/{tid}/icon"})

        m = re.fullmatch(r"/api/v1/games/([0-9a-fA-F]{16})/saves", path)
        if method == "GET" and m:
            tid = m.group(1).lower()
            sort = q("sort") or "newest"
            query = (q("q") or "").strip()
            tag = (q("tag") or "").strip()
            limit = min(100, max(1, int(q("limit") or 50)))
            offset = max(0, int(q("offset") or 0))
            where = "AND s.game_title_id=?"
            args = [tid]
            if query:
                like = f"%{query}%"
                where += " AND (s.title LIKE ? OR s.description LIKE ? OR s.uploader_name LIKE ?)"
                args += [like, like, like]
            saves = app.list_saves(where, args, sort, limit, offset)
            if tag:
                saves = [s for s in saves if tag.lower() in [t.lower() for t in s["tags"]]]
            return self.send_json(200, {"saves": saves, "count": len(saves), "sort": sort})

        # ---- feed ----
        if method == "GET" and path == "/api/v1/feed":
            kind = q("type") or "recent"
            limit = min(100, max(1, int(q("limit") or 30)))
            if kind == "trending":
                since = now() - 7 * 86400
                rows = app.db.query(
                    "SELECT s.*, COALESCE((SELECT AVG(rating) FROM ratings r WHERE r.save_id=s.id),0) AS avg_rating, "
                    "(SELECT COUNT(*) FROM ratings r WHERE r.save_id=s.id) AS rating_count FROM saves s "
                    "WHERE s.status='approved' ORDER BY (s.download_count * 1.0 + rating_count * 25 + "
                    "CASE WHEN s.created_at>? THEN 20 ELSE 0 END) DESC, s.created_at DESC LIMIT ?",
                    (since, limit),
                )
                saves = [app.save_json(r) for r in rows]
            elif q("uploader"):
                saves = app.list_saves(
                    "AND s.owner_id=(SELECT id FROM users WHERE username=? COLLATE NOCASE) ",
                    [q("uploader")], "newest", limit, 0)
            else:
                saves = app.list_saves("", [], "newest", limit, 0)
            return self.send_json(200, {"saves": saves, "count": len(saves), "type": kind})

        # ---- uploads ----
        if method == "POST" and path == "/api/v1/uploads":
            user = self.require_auth()
            if not user:
                return
            if not self.rate("upload", 20 / 600.0, 60):
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            tid = safe_title_id(str(body.get("game_title_id", "")))
            if not tid:
                return self.error(400, "game_title_id must be 16 hex digits", "invalid_title_id")
            title = str(body.get("title", "")).strip()
            if not (1 <= len(title) <= 80):
                return self.error(400, "title required (1-80 chars)", "invalid_title")
            desc = str(body.get("description", "")).strip()[:2000]
            meta = {
                "game_title_id": tid,
                "game_name": str(body.get("game_name", "")).strip()[:120],
                "title": title,
                "description": desc,
                "tags": normalize_tags(body.get("tags")),
                "game_version": str(body.get("game_version", "")).strip()[:40],
                "required_dlc": str(body.get("required_dlc", "")).strip()[:120],
                "compatibility": str(body.get("compatibility", "")).strip()[:240],
            }
            upload_id = secrets.token_hex(12)
            staging = os.path.join(app.staging, upload_id + ".zip")
            open(staging, "wb").close()
            app.db.run(
                "INSERT INTO uploads(upload_id,user_id,meta,staging_path,created_at) VALUES(?,?,?,?,?)",
                (upload_id, user["id"], json.dumps(meta), staging, now()),
            )
            return self.send_json(201, {
                "upload_id": upload_id,
                "put_url": f"/api/{API_VERSION}/uploads/{upload_id}",
                "max_archive_bytes": MAX_ARCHIVE_BYTES,
            })

        m = re.fullmatch(r"/api/v1/uploads/([0-9a-f]{24})", path)
        if m and method == "PUT":
            user = self.require_auth()
            if not user:
                return
            row = app.db.one("SELECT * FROM uploads WHERE upload_id=?", (m.group(1),))
            if not row or row["user_id"] != user["id"]:
                return self.error(404, "upload not found", "not_found")
            if row["state"] not in ("pending", "uploaded"):
                return self.error(409, "upload already committed", "conflict")
            length = int(self.headers.get("Content-Length") or 0)
            if length <= 0:
                return self.error(400, "empty archive body", "bad_request")
            if length > MAX_ARCHIVE_BYTES:
                return self.error(413, "archive exceeds size limit", "too_large")
            staging = row["staging_path"]
            tmp = staging + ".part"
            try:
                n = copy_limited(self.rfile, tmp, MAX_ARCHIVE_BYTES, length)
            except ValueError as e:
                try:
                    os.remove(tmp)
                except OSError:
                    pass
                return self.error(413, str(e), "too_large")
            if n == 0:
                os.remove(tmp)
                return self.error(400, "empty archive body", "bad_request")
            sha = archive_sha256(tmp)
            claimed = (self.headers.get("X-Archive-Sha256") or "").lower().strip()
            if claimed and claimed != sha:
                os.remove(tmp)
                return self.error(400, "archive checksum mismatch", "checksum_mismatch")
            try:
                stats = validate_zip(tmp)
            except ValueError as e:
                os.remove(tmp)
                return self.error(400, str(e), "invalid_archive")
            os.replace(tmp, staging)
            app.db.run(
                "UPDATE uploads SET sha256=?, archive_size=?, unpacked_size=?, file_count=?, state='uploaded' WHERE upload_id=?",
                (sha, n, stats["unpacked_size"], stats["file_count"], row["upload_id"]),
            )
            return self.send_json(200, {
                "ok": True, "sha256": sha, "archive_size": n,
                "unpacked_size": stats["unpacked_size"], "file_count": stats["file_count"],
            })

        m = re.fullmatch(r"/api/v1/uploads/([0-9a-f]{24})/commit", path)
        if m and method == "POST":
            user = self.require_auth()
            if not user:
                return
            row = app.db.one("SELECT * FROM uploads WHERE upload_id=?", (m.group(1),))
            if not row or row["user_id"] != user["id"]:
                return self.error(404, "upload not found", "not_found")
            if row["state"] == "committed":
                return self.error(409, "already committed", "conflict")
            if row["state"] != "uploaded" or not row["sha256"]:
                return self.error(409, "archive not uploaded yet", "not_ready")
            meta = json.loads(row["meta"])
            dup = app.db.one("SELECT * FROM saves WHERE archive_sha256=?", (row["sha256"],))
            if dup:
                return self.send_json(409, {
                    "error": {"code": "duplicate", "message": "an identical archive already exists"},
                    "existing_save_id": dup["id"],
                    "existing_save": app.save_json(dup),
                })
            app.ensure_game(meta["game_title_id"], meta.get("game_name"))
            final_name = row["sha256"] + ".zip"
            try:
                app.storage.put_archive(final_name, row["staging_path"])
            except Exception as exc:
                sys.stderr.write(f"archive storage upload failed: {exc}\n")
                return self.error(500, "archive storage upload failed", "storage_error")
            try:
                os.remove(row["staging_path"])
            except OSError:
                pass
            with app.db.lock:
                cur = app.db.run(
                    "INSERT INTO saves(game_title_id,owner_id,uploader_name,title,description,tags,game_version,"
                    "required_dlc,compatibility,archive_path,archive_size,archive_sha256,unpacked_size,file_count,"
                    "status,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
                    (
                        meta["game_title_id"], user["id"], user["username"], meta["title"], meta["description"],
                        json.dumps(meta["tags"]), meta["game_version"], meta["required_dlc"],
                        compat_for_title_id(meta["game_title_id"]), final_name, row["archive_size"], row["sha256"],
                        row["unpacked_size"], row["file_count"], "approved", now(),
                    ),
                )
                app.db.run("UPDATE uploads SET state='committed' WHERE upload_id=?", (row["upload_id"],))
            save = app.db.one("SELECT * FROM saves WHERE id=?", (cur.lastrowid,))
            return self.send_json(201, app.save_json(save))

        # ---- saves ----
        if method == "GET" and path == "/api/v1/saves":
            sort = q("sort") or "newest"
            query = (q("q") or "").strip()
            limit = min(100, max(1, int(q("limit") or 50)))
            offset = max(0, int(q("offset") or 0))
            where, args = "", []
            if query:
                like = f"%{query}%"
                where = "AND (s.title LIKE ? OR s.description LIKE ? OR s.uploader_name LIKE ?)"
                args = [like, like, like]
            return self.send_json(200, {"saves": app.list_saves(where, args, sort, limit, offset)})

        m = re.fullmatch(r"/api/v1/saves/(\d+)", path)
        if m and method == "GET":
            s = app.db.one("SELECT * FROM saves WHERE id=?", (int(m.group(1)),))
            if not s:
                return self.error(404, "save not found", "not_found")
            d = app.save_json(s)
            d["ratings_count"] = d["rating"]["count"]
            return self.send_json(200, d)

        m = re.fullmatch(r"/api/v1/saves/(\d+)", path)
        if m and method == "DELETE":
            user = self.require_auth()
            if not user:
                return
            s = app.db.one("SELECT * FROM saves WHERE id=?", (int(m.group(1)),))
            if not s:
                return self.error(404, "save not found", "not_found")
            if s["owner_id"] != user["id"] and user["role"] != "admin":
                return self.error(403, "not your save", "forbidden")
            app.db.run("DELETE FROM saves WHERE id=?", (s["id"],))
            app.storage.delete_archive(s["archive_path"])
            return self.send_json(200, {"ok": True, "deleted": s["id"]})

        m = re.fullmatch(r"/api/v1/saves/(\d+)/download", path)
        if m and method == "GET":
            if not self.rate("download", 2.0, 60):
                return
            s = app.db.one("SELECT * FROM saves WHERE id=?", (int(m.group(1)),))
            if not s or s["status"] != "approved":
                return self.error(404, "save not found", "not_found")
            try:
                reader, size = app.storage.open_archive(s["archive_path"])
            except FileNotFoundError:
                return self.error(410, "archive missing from storage", "gone")
            self.send_response(200)
            self.send_header("Content-Type", "application/zip")
            if size >= 0:
                self.send_header("Content-Length", str(size))
            self.send_header("Content-Disposition", f'attachment; filename="save-{s["id"]}.zip"')
            self.send_header("X-Archive-Sha256", s["archive_sha256"])
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                while True:
                    chunk = reader.read(256 * 1024)
                    if not chunk:
                        break
                    self.wfile.write(chunk)
            finally:
                reader.close()
            app.db.run("UPDATE saves SET download_count=download_count+1 WHERE id=?", (s["id"],))
            return

        m = re.fullmatch(r"/api/v1/saves/(\d+)/rate", path)
        if m and method == "POST":
            user = self.require_auth()
            if not user:
                return
            s = app.db.one("SELECT * FROM saves WHERE id=?", (int(m.group(1)),))
            if not s or s["status"] != "approved":
                return self.error(404, "save not found", "not_found")
            try:
                body = self.read_json()
                rating = int(body.get("rating"))
            except Exception:
                return self.error(400, "rating 1..5 required", "bad_request")
            if not 1 <= rating <= 5:
                return self.error(400, "rating 1..5 required", "bad_request")
            app.db.run(
                "INSERT INTO ratings(save_id,user_id,rating,created_at) VALUES(?,?,?,?) "
                "ON CONFLICT(save_id,user_id) DO UPDATE SET rating=excluded.rating, created_at=excluded.created_at",
                (s["id"], user["id"], rating, now()),
            )
            j = app.save_json(app.db.one("SELECT * FROM saves WHERE id=?", (s["id"],)))
            return self.send_json(200, {"ok": True, "rating": j["rating"]})

        m = re.fullmatch(r"/api/v1/saves/(\d+)/report", path)
        if m and method == "POST":
            user = self.require_auth()
            if not user:
                return
            if not self.rate("report", 10 / 60.0, 10):
                return
            s = app.db.one("SELECT * FROM saves WHERE id=?", (int(m.group(1)),))
            if not s:
                return self.error(404, "save not found", "not_found")
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            reason = str(body.get("reason", "")).strip()[:64]
            details = str(body.get("details", "")).strip()[:1000]
            if not reason:
                return self.error(400, "reason required", "bad_request")
            cur = app.db.run(
                "INSERT INTO reports(save_id,reporter_id,reason,details,created_at) VALUES(?,?,?,?,?)",
                (s["id"], user["id"], reason, details, now()),
            )
            return self.send_json(201, {"ok": True, "report_id": cur.lastrowid})

        # ---- moderation ----
        if method == "GET" and path == "/api/v1/admin/reports":
            if not self.require_admin():
                return
            rows = app.db.query(
                "SELECT r.*, s.title AS save_title, u.username AS reporter FROM reports r "
                "LEFT JOIN saves s ON s.id=r.save_id LEFT JOIN users u ON u.id=r.reporter_id "
                "ORDER BY r.created_at DESC LIMIT 200"
            )
            return self.send_json(200, {"reports": [dict(r) for r in rows]})

        m = re.fullmatch(r"/api/v1/admin/reports/(\d+)/resolve", path)
        if m and method == "POST":
            if not self.require_admin():
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            rep = app.db.one("SELECT * FROM reports WHERE id=?", (int(m.group(1)),))
            if not rep:
                return self.error(404, "report not found", "not_found")
            action = str(body.get("action", "none"))
            app.db.run("UPDATE reports SET status='resolved' WHERE id=?", (rep["id"],))
            if action == "remove":
                app.db.run("UPDATE saves SET status='rejected' WHERE id=?", (rep["save_id"],))
            return self.send_json(200, {"ok": True, "action": action})

        m = re.fullmatch(r"/api/v1/admin/saves/(\d+)/status", path)
        if m and method == "POST":
            if not self.require_admin():
                return
            try:
                body = self.read_json()
            except ValueError as e:
                return self.error(400, str(e), "bad_request")
            status = str(body.get("status", ""))
            if status not in ("approved", "pending", "rejected"):
                return self.error(400, "invalid status", "bad_request")
            s = app.db.one("SELECT * FROM saves WHERE id=?", (int(m.group(1)),))
            if not s:
                return self.error(404, "save not found", "not_found")
            app.db.run("UPDATE saves SET status=? WHERE id=?", (status, s["id"]))
            return self.send_json(200, {"ok": True, "status": status})

        self.error(404, "not found", "not_found")

    def dispatch(self, method: str):
        try:
            self.route(method)
        except BrokenPipeError:
            pass
        except ValueError as e:
            self.error(400, str(e), "bad_request")
        except Exception as exc:  # pragma: no cover
            import traceback
            traceback.print_exc()
            try:
                self.error(500, "internal server error", "internal")
            except Exception:
                pass

    def do_GET(self):
        self.dispatch("GET")

    def do_POST(self):
        self.dispatch("POST")

    def do_PATCH(self):
        self.dispatch("PATCH")

    def do_PUT(self):
        self.dispatch("PUT")

    def do_DELETE(self):
        self.dispatch("DELETE")


def make_app(data_dir: str) -> App:
    return App(data_dir)


def serve(args):
    app = make_app(args.data)
    Handler.app = app
    httpd = ThreadingHTTPServer((args.host, args.port), Handler)
    httpd.daemon_threads = True
    print(f"SaveHub API {API_VERSION} on http://{args.host}:{args.port} data={app.data_dir}", flush=True)
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        httpd.server_close()


if __name__ == "__main__":
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=8787)
    ap.add_argument("--data", default=os.path.join(os.path.dirname(__file__), "data"))
    ap.add_argument("--make-admin", metavar="USERNAME", help="promote an existing user to admin and exit")
    args = ap.parse_args()
    if args.make_admin:
        app = make_app(args.data)
        app.db.run("UPDATE users SET role='admin' WHERE username=?", (args.make_admin,))
        print("admin:", args.make_admin)
    else:
        serve(args)
