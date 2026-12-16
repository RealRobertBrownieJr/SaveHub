# Progress log

## 2026-12-16
- Discovery: console at 127.0.0.1:9021 (ns2mcp 0.4.0, firmware 23.0.1, 180 GB free SD). 77 installed titles, 209 saves. Checkpoint-hen.nro + Checkpoint data + hbmenu on SD.
- Cloned Checkpoint reference; confirmed GPLv3 + additional terms 7.b/7.c; no code linked.
- Backend `backend/server.py` written, tests `backend/test_api.py`: 11/11 pass (auth, upload/discover/download, duplicate rejection with identical bytes, sorting/search/tags, ratings, report+moderation, invalid/unsafe archives, checksum mismatch, icon, feed).
- Added storage abstraction: LocalStorage + R2Storage (SigV4), Dockerfile, docker-compose, Caddyfile, .env.example, docs/DEPLOY.md. Tests still 11/11.
- Console app written and built: `app/savehub.nro` (~805 KB).
- Deployed to `sdmc:/switch/savehub.nro`, config `sdmc:/switch/SaveHub/config.json` -> `http://127.0.0.1:8787`.
- Dev backend running on PC 127.0.0.1:8787; seeded user `savehub`/`demo1234` + demo save for Super Mario Odyssey (0100000000010000).
- Hardware observations (user screenshots): UI renders with no text. Diagnosis: romfs was not embedded in NRO (Makefile fix: `--romfsdir`); font atlas also enlarged 512 -> 1024 pending verification. First relabel: after romfs fix still no text -> rebuilt with 1024 atlas, deployed, awaiting relaunch test. Font packing verified offline with host gcc (all sizes pack OK at 1024).
