# Progress log

## 2026-12-16
- Cloudflare Workers abandoned: new accounts hit `10034` even after email verification (Cloudflare API returns success but `email_verified` stays `false`). Railway OTP login also failed (`400 code incorrect or has expired`).
- PythonAnywhere free Beginner account created (`savehub-user`), email confirmed.
- Added `pythonanywhere/wsgi.py` (WSGI adapter around `server.Handler` + `HybridStorage` local disk with catbox fallback).
- Migrated SQLite DB (checkpointed), icons and archives to `/home/savehub-user/savehub/data`.
- Live backend deployed at `https://savehub.example.com`; smoke tested health, feed, icons, existing archive download, device auth, new upload/commit/download, delete.
- Console `/switch/SaveHub/config.json` server URL switched to the PythonAnywhere HTTPS URL. Device key matches user `demo_eeb8e9` in migrated DB.
- Added `tools/deploy_pythonanywhere.py` and `docs/PYTHONANYWHERE_DEPLOY.md`.
- Discovery: console at 127.0.0.1:9021 (ns2mcp 0.4.0, firmware 23.0.1, 180 GB free SD). 77 installed titles, 209 saves. Checkpoint-hen.nro + Checkpoint data + hbmenu on SD.
- Cloned Checkpoint reference; confirmed GPLv3 + additional terms 7.b/7.c; no code linked.
- Backend `backend/server.py` written, tests `backend/test_api.py`: 11/11 pass (auth, upload/discover/download, duplicate rejection with identical bytes, sorting/search/tags, ratings, report+moderation, invalid/unsafe archives, checksum mismatch, icon, feed).
- Added storage abstraction: LocalStorage + R2Storage (SigV4), Dockerfile, docker-compose, Caddyfile, .env.example, docs/DEPLOY.md. Tests still 11/11.
- Console app written and built: `app/savehub.nro` (~805 KB).
- Deployed to `sdmc:/switch/savehub.nro`, config `sdmc:/switch/SaveHub/config.json` -> `http://127.0.0.1:8787`.
- Dev backend running on PC 127.0.0.1:8787; seeded user `savehub`/`demo1234` + demo save for Super Mario Odyssey (0100000000010000).
- Hardware observations (user screenshots): UI renders with no text. Diagnosis: romfs was not embedded in NRO (Makefile fix: `--romfsdir`); font atlas also enlarged 512 -> 1024 pending verification. First relabel: after romfs fix still no text -> rebuilt with 1024 atlas, deployed, awaiting relaunch test. Font packing verified offline with host gcc (all sizes pack OK at 1024).
- Text now renders after fixing stb_truetype normalized-UV sampler (multiplied by atlas size). User feedback: text slightly rough, home cards clipped; profile asked for manual sign-in; installed titles = 0.
- Installed titles fix: `nsInitialize()`/`nsExit()` added in main.c (nsListApplicationRecord requires ns service; proven by ns2mcp core.c).
- Text quality: 2x2 oversampling + bilinear alpha sampling; home cards/sidebar use ellipsis and redesigned card layout.
- Device identity: backend `POST /auth/device` + `PATCH /users/me`, `devices` table; tests 12/12. Console auto-provisions per Switch profile with a random 64-hex key stored in `profile_keys` config; display name = Switch nickname; Profile screen edits SaveHub username only.
- Design notes (next batch): Installed Games page -> two sections: Local saves and Community saves; rename Browse Games to Community Saves.
- HTTPS fix: console `http.c` now uses `socketSslConnectionSetSocketDescriptor()` wrapper and closes the returned dup fd before `sslConnectionClose` (fixed repeated `0xe87b` / "cannot reach server" after first request). Verified live upload from console (Gal*Gun Returns).
- Default server URL in `common.c` changed from old LAN address to `https://savehub.example.com` so a fresh NRO with no config works out of the box.
- Self-delete: Recently Uploaded tab supports X to delete your own upload (confirm modal, client checks uploader username, backend enforces owner/admin via `DELETE /api/v1/saves/{id}` and now also removes the stored archive). Live-tested wrong-user 403 and owner delete 200.
