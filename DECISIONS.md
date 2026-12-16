# Decisions

- **Backend: Python 3 stdlib only.** No pip deps; ThreadingHTTPServer + sqlite3 + zipfile + hashlib. Easy to deploy, no supply chain.
- **Upload protocol: 3-step raw PUT.** `POST /uploads` -> `PUT /uploads/{id}` raw zip -> `POST /uploads/{id}/commit`. Avoids multipart parsing in the C client and allows server-side size-limited streaming.
- **Object storage abstraction.** `LocalStorage` (disk) or `R2Storage` (Cloudflare R2 via SigV4, stdlib only). Metadata SQLite; archive blobs keyed by SHA-256. Downloads proxied through API so console needs one endpoint, no presigned redirect support.
- **Not P2P.** Central API + object storage; P2P needs signalling/relay and uploaders staying online.
- **Console app: C + libounce + software framebuffer.** No deko3d/Vulkan UI, own visual identity. C avoids C++ runtime on Switch 2 homebrew.
- **Fonts via stb_truetype baked at startup** from romfs UTF-8 TTF (Space Mono, OFL) with 1024x1024 atlases per size.
- **Backups layout** `backups/<title_id>/<YYYYMMDD-HHMMSS>/`; pre-restore backups `pre-restore-<ts>`; Checkpoint dirs scanned read-only.
- **Restore safety.** Never overwrite silently: download -> SHA-256 verify -> safe extract -> backup existing -> restore -> commit -> per-file verify -> report. Backup retained on failure.
- **Checkpoint reference only.** Reimplemented mount/backup logic in C; no GPL code linked. Attribution in README.
- **HTTPS.** Terminated at Caddy in production. Console HTTPS via system ssl service planned.
- **Dev vs prod hosting.** Dev on PC LAN (127.0.0.1:8787); prod target: VPS/Oracle free tier + Caddy + R2.
