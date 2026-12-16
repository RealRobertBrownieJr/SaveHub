"""End-to-end backend tests using only stdlib. Run: python backend/test_api.py"""
from __future__ import annotations

import io
import json
import os
import shutil
import socket
import subprocess
import sys
import tempfile
import time
import unittest
import urllib.error
import urllib.request
import zipfile

HERE = os.path.dirname(os.path.abspath(__file__))
SERVER = os.path.join(HERE, "server.py")


def free_port() -> int:
    s = socket.socket()
    s.bind(("127.0.0.1", 0))
    port = s.getsockname()[1]
    s.close()
    return port


def make_zip(entries: dict[str, bytes]) -> bytes:
    buf = io.BytesIO()
    with zipfile.ZipFile(buf, "w", zipfile.ZIP_DEFLATED) as zf:
        for name, data in entries.items():
            zf.writestr(name, data)
    return buf.getvalue()


class Client:
    def __init__(self, base: str):
        self.base = base.rstrip("/")
        self.token = None

    def req(self, method, path, body=None, headers=None, raw=False):
        h = dict(headers or {})
        if self.token:
            h.setdefault("Authorization", "Bearer " + self.token)
        data = None
        if body is not None and not isinstance(body, (bytes, bytearray)):
            data = json.dumps(body).encode()
            h.setdefault("Content-Type", "application/json")
        elif body is not None:
            data = bytes(body)
        r = urllib.request.Request(self.base + path, data=data, headers=h, method=method)
        try:
            with urllib.request.urlopen(r, timeout=15) as resp:
                payload = resp.read()
                if raw:
                    return resp.status, payload, dict(resp.headers)
                return resp.status, json.loads(payload) if payload else None
        except urllib.error.HTTPError as e:
            payload = e.read()
            if raw:
                return e.code, payload, dict(e.headers)
            try:
                return e.code, json.loads(payload)
            except Exception:
                return e.code, {"raw": payload.decode(errors="replace")}


class SaveHubTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.data = tempfile.mkdtemp(prefix="savehub-test-")
        cls.port = free_port()
        cls.proc = subprocess.Popen(
            [sys.executable, SERVER, "--host", "127.0.0.1", "--port", str(cls.port), "--data", cls.data],
            stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL,
        )
        cls.base = f"http://127.0.0.1:{cls.port}/api/v1"
        for _ in range(100):
            try:
                c = Client(cls.base)
                if c.req("GET", "/health")[0] == 200:
                    break
            except Exception:
                time.sleep(0.05)
        else:
            raise RuntimeError("server did not start")

    @classmethod
    def tearDownClass(cls):
        cls.proc.terminate()
        try:
            cls.proc.wait(timeout=5)
        except Exception:
            cls.proc.kill()
        shutil.rmtree(cls.data, ignore_errors=True)

    def new_user(self, name="alice"):
        c = Client(self.base)
        st, r = c.req("POST", "/auth/register", {"username": name, "password": "password123"})
        self.assertEqual(st, 201, r)
        c.token = r["token"]
        return c

    def upload(self, c, entries=None, meta=None, expect=201, raw=None):
        m = {"game_title_id": "0100000000010000", "game_name": "Super Mario Odyssey",
             "title": "100% Completion", "description": "All moons", "tags": ["100% completion", "Legitimate save"],
             "game_version": "1.3.0", "required_dlc": "None", "compatibility": "Switch 1/2"}
        if meta:
            m.update(meta)
        st, r = c.req("POST", "/uploads", m)
        self.assertEqual(st, 201, r)
        uid = r["upload_id"]
        data = raw if raw is not None else make_zip(entries or {"0/slot1.bin": b"SAVEDATA" * 100, "0/meta": b"v1"})
        st, r2 = c.req("PUT", f"/uploads/{uid}", data, headers={"Content-Type": "application/zip"})
        self.assertEqual(st, 200, r2)
        self.assertEqual(r2["sha256"], __import__("hashlib").sha256(data).hexdigest())
        st, r3 = c.req("POST", f"/uploads/{uid}/commit")
        self.assertEqual(st, expect, r3)
        return r3, data

    def test_health(self):
        c = Client(self.base)
        st, r = c.req("GET", "/health")
        self.assertEqual(st, 200)
        self.assertTrue(r["ok"])

    def test_register_login_me(self):
        c = self.new_user("user1")
        st, me = c.req("GET", "/users/me")
        self.assertEqual(st, 200)
        self.assertEqual(me["username"], "user1")
        st, r = c.req("POST", "/auth/login", {"username": "user1", "password": "wrongpass"})
        self.assertEqual(st, 401)
        st, r = c.req("POST", "/auth/login", {"username": "user1", "password": "password123"})
        self.assertEqual(st, 200)
        self.assertTrue(r["token"])
        st, r = c.req("GET", "/users/me")
        self.assertEqual(st, 200)

    def test_auth_required_for_upload(self):
        c = Client(self.base)
        st, r = c.req("POST", "/uploads", {"game_title_id": "0100000000010000", "title": "x"})
        self.assertEqual(st, 401)

    def test_upload_discover_download_cycle(self):
        c = self.new_user("uploader1")
        save, data = self.upload(c)
        self.assertEqual(save["title"], "100% Completion")
        self.assertEqual(save["rating"]["count"], 0)
        st, g = c.req("GET", "/games/0100000000010000/saves?sort=newest")
        self.assertEqual(st, 200)
        self.assertIn(save["id"], [s["id"] for s in g["saves"]])
        st, raw, hdr = c.req("GET", f"/saves/{save['id']}/download", raw=True)
        self.assertEqual(st, 200)
        self.assertEqual(raw, data)
        self.assertEqual(hdr.get("X-Archive-Sha256"), save["sha256"])
        st, s2 = c.req("GET", f"/saves/{save['id']}")
        self.assertEqual(s2["download_count"], 1)
        # duplicate archive rejected (identical bytes)
        r, _ = self.upload(c, raw=data, expect=409)
        self.assertEqual(r["error"]["code"], "duplicate")
        self.assertEqual(r["existing_save_id"], save["id"])

    def test_sorting_and_search(self):
        c = self.new_user("uploader2")
        a, _ = self.upload(c, entries={"a.bin": b"aaa"}, meta={"title": "Zelda endgame", "tags": ["Endgame"], "game_title_id": "0100aaaa00000001"})
        b, _ = self.upload(c, entries={"b.bin": b"bbb"}, meta={"title": "Alpha new game", "tags": ["New Game+"], "game_title_id": "0100aaaa00000001"})
        st, r = c.req("GET", "/games/0100aaaa00000001/saves?sort=newest")
        self.assertEqual([s["id"] for s in r["saves"]][0], b["id"])
        st, r = c.req("GET", "/games/0100aaaa00000001/saves?q=zelda")
        self.assertEqual([s["id"] for s in r["saves"]], [a["id"]])
        st, r = c.req("GET", "/games/0100aaaa00000001/saves?tag=Endgame")
        self.assertEqual([s["id"] for s in r["saves"]], [a["id"]])
        st, r = c.req("GET", "/games/0100aaaa00000001/saves?sort=downloads")
        self.assertEqual(len(r["saves"]), 2)

    def test_ratings(self):
        owner = self.new_user("owner1")
        save, _ = self.upload(owner, entries={"r.bin": b"rating-test"})
        for i, (name, val) in enumerate([("rater1", 5), ("rater2", 3)]):
            c = self.new_user(name)
            st, r = c.req("POST", f"/saves/{save['id']}/rate", {"rating": val})
            self.assertEqual(st, 200, r)
        st, s = c.req("GET", f"/saves/{save['id']}")
        self.assertEqual(s["rating"]["count"], 2)
        self.assertEqual(s["rating"]["average"], 4.0)
        st, r = c.req("POST", f"/saves/{save['id']}/rate", {"rating": 9})
        self.assertEqual(st, 400)

    def test_report_and_moderation(self):
        owner = self.new_user("owner2")
        save, _ = self.upload(owner, entries={"m.bin": b"moderation"})
        rep = self.new_user("reporter1")
        st, r = rep.req("POST", f"/saves/{save['id']}/report", {"reason": "malicious", "details": "test"})
        self.assertEqual(st, 201)
        rid = r["report_id"]
        # non-admin cannot view
        st, _ = rep.req("GET", "/admin/reports")
        self.assertEqual(st, 403)
        # promote owner2 to admin via direct sqlite
        import sqlite3
        conn = sqlite3.connect(os.path.join(self.data, "savehub.db"))
        conn.execute("UPDATE users SET role='admin' WHERE username='owner2'")
        conn.commit()
        conn.close()
        st, r = owner.req("GET", "/admin/reports")
        self.assertEqual(st, 200)
        self.assertTrue(any(x["id"] == rid for x in r["reports"]))
        st, r = owner.req("POST", f"/admin/reports/{rid}/resolve", {"action": "remove"})
        self.assertEqual(st, 200)
        st, s = owner.req("GET", f"/saves/{save['id']}")
        self.assertEqual(s["status"], "rejected")
        st, _ = owner.req("GET", f"/saves/{save['id']}/download")
        self.assertEqual(st, 404)

    def test_invalid_archives_rejected(self):
        c = self.new_user("badzip")
        # not a zip
        st, r = c.req("POST", "/uploads", {"game_title_id": "0100000000010000", "title": "bad"})
        uid = r["upload_id"]
        st, r = c.req("PUT", f"/uploads/{uid}", b"not a zip")
        self.assertEqual(st, 400)
        self.assertEqual(r["error"]["code"], "invalid_archive")
        # path traversal zip crafted manually
        buf = io.BytesIO()
        with zipfile.ZipFile(buf, "w") as zf:
            zf.writestr("../evil.txt", b"x")
        st, r = c.req("POST", "/uploads", {"game_title_id": "0100000000010000", "title": "trav"})
        uid = r["upload_id"]
        st, r = c.req("PUT", f"/uploads/{uid}", buf.getvalue())
        self.assertEqual(st, 400)
        self.assertIn("traversal", r["error"]["message"])

    def test_checksum_mismatch(self):
        c = self.new_user("sha1")
        st, r = c.req("POST", "/uploads", {"game_title_id": "0100000000010000", "title": "sha"})
        uid = r["upload_id"]
        data = make_zip({"f.bin": b"hello"})
        st, r = c.req("PUT", f"/uploads/{uid}", data, headers={"X-Archive-Sha256": "0" * 64})
        self.assertEqual(st, 400)
        self.assertEqual(r["error"]["code"], "checksum_mismatch")

    def test_icon_upload(self):
        c = self.new_user("iconuser")
        st, r = self.upload(c, entries={"i.bin": b"icon"}, meta={"game_title_id": "0100bbbb00000002", "game_name": "Icon Game"})
        jpeg = b"\xff\xd8\xff\xe0" + b"0" * 100
        st, r = c.req("PUT", "/games/0100bbbb00000002/icon", jpeg, headers={"Content-Type": "image/jpeg"})
        self.assertEqual(st, 200, r)
        st, raw, _ = c.req("GET", "/games/0100bbbb00000002/icon", raw=True)
        self.assertEqual(st, 200)
        self.assertEqual(raw, jpeg)

    def test_feed(self):
        c = self.new_user("feeduser")
        self.upload(c, entries={"feed.bin": b"feed"}, meta={"title": "Feed Save"})
        st, r = c.req("GET", "/feed?type=recent")
        self.assertEqual(st, 200)
        self.assertTrue(any(s["title"] == "Feed Save" for s in r["saves"]))
        st, r = c.req("GET", "/feed?type=trending")
        self.assertEqual(st, 200)

    def test_device_auth_and_rename(self):
        c = Client(self.base)
        key = "a" * 64
        st, r = c.req("POST", "/auth/device", {"device_key": key, "display_name": "Tester"})
        self.assertEqual(st, 201, r)
        self.assertTrue(r["created"])
        self.assertEqual(r["user"]["display_name"], "Tester")
        self.assertTrue(r["user"]["username"].startswith("tester_") or r["user"]["username"].startswith("player_"))
        c.token = r["token"]
        first_username = r["user"]["username"]
        # same key -> same account, no duplicate
        c2 = Client(self.base)
        st, r2 = c2.req("POST", "/auth/device", {"device_key": key, "display_name": "Tester"})
        self.assertIn(st, (200, 201), r2)
        self.assertFalse(r2["created"])
        self.assertEqual(r2["user"]["id"], r["user"]["id"])
        self.assertEqual(r2["user"]["username"], first_username)
        # rename username in-app
        st, r3 = c.req("PATCH", "/users/me", {"username": "tester_custom"})
        self.assertEqual(st, 200, r3)
        self.assertEqual(r3["username"], "tester_custom")
        # another user cannot take the same username
        other = self.new_user("taken1")
        st, r4 = other.req("PATCH", "/users/me", {"username": "tester_custom"})
        self.assertEqual(st, 409, r4)
        # device key persisted account rename; auth still returns renamed account
        st, r5 = c2.req("POST", "/auth/device", {"device_key": key, "display_name": "Tester"})
        self.assertEqual(r5["user"]["username"], "tester_custom")
        # invalid device key rejected
        st, r6 = c.req("POST", "/auth/device", {"device_key": "short"})
        self.assertEqual(st, 400, r6)


if __name__ == "__main__":
    unittest.main(verbosity=2)
