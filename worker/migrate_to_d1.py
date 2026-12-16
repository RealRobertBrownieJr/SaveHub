"""Export the local SaveHub SQLite database + catbox map + icons to SQL for Cloudflare D1.

Usage:
  python worker/migrate_to_d1.py > worker/migration.sql
  cd worker && npx wrangler d1 execute savehub-db --remote --file=migration.sql
"""
import base64
import json
import os
import sqlite3
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
DATA = os.path.join(ROOT, "backend", "data")
DB = os.path.join(DATA, "savehub.db")
ARCHIVES = os.path.join(DATA, "objects", "archives")
ICONS = os.path.join(DATA, "objects", "icons")
CATBOX_MAP = os.path.join(ARCHIVES, "_catbox_map.json")


def q(v):
    if v is None:
        return "NULL"
    if isinstance(v, (int, float)):
        return str(v)
    s = str(v).replace("'", "''")
    return "'" + s + "'"


def ins(table, cols, row):
    vals = ", ".join(q(row[c]) for c in cols)
    return f"INSERT OR REPLACE INTO {table}({','.join(cols)}) VALUES({vals});"


def main():
    out = sys.stdout
    out.write("-- SaveHub D1 migration generated from backend/data\n")
    con = sqlite3.connect(DB)
    con.row_factory = sqlite3.Row
    catbox = {}
    if os.path.exists(CATBOX_MAP):
        catbox = json.load(open(CATBOX_MAP, encoding="utf-8"))

    for table, cols in [
        ("users", ["id", "username", "display_name", "password_hash", "salt", "role", "created_at"]),
        ("devices", ["device_key_hash", "user_id", "created_at", "last_seen_at"]),
        ("games", ["title_id", "name", "platform", "icon_path", "created_at"]),
        ("ratings", ["save_id", "user_id", "rating", "created_at"]),
        ("reports", ["id", "save_id", "reporter_id", "reason", "details", "status", "created_at"]),
    ]:
        for r in con.execute(f"SELECT * FROM {table}"):
            out.write(ins(table, cols, r) + "\n")

    save_cols = [
        "id", "game_title_id", "owner_id", "uploader_name", "title", "description", "tags",
        "game_version", "required_dlc", "compatibility", "archive_path", "archive_size",
        "archive_sha256", "unpacked_size", "file_count", "status", "download_count", "created_at",
    ]
    for r in con.execute("SELECT * FROM saves"):
        d = dict(r)
        d["archive_path"] = catbox.get(d["archive_path"], d["archive_path"])
        out.write(ins("saves", save_cols, d) + "\n")

    for r in con.execute("SELECT title_id, icon_path FROM games WHERE icon_path IS NOT NULL"):
        p = os.path.join(ICONS, os.path.basename(r["icon_path"]))
        if not os.path.isfile(p):
            continue
        mime = "image/png" if r["icon_path"].lower().endswith(".png") else "image/jpeg"
        data = base64.b64encode(open(p, "rb").read()).decode()
        out.write(f"INSERT OR REPLACE INTO icons(title_id,mime,data) VALUES({q(r['title_id'])},{q(mime)},{q(data)});\n")

    out.write("-- done\n")


if __name__ == "__main__":
    main()
