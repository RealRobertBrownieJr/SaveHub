# Architecture

## Console client (`app/`)

- C, libounce (kaiHEN NRO), software RGBA8888 framebuffer 1280x720, own UI (no Checkpoint UI code).
- `savefs.c`: title listing via `nsListApplicationRecord`/`nsGetApplicationControlData`; save enumeration via `fsOpenSaveDataInfoReader(FsSaveDataSpaceId_All)`; mount via `fsOpenSaveDataFileSystem` (+ `BySystemSaveDataId` for system types), `fsdevMountDevice("save", fs)`; commit via `fsdevCommitDevice`.
- `ziputil.c`: minizip pack/extract/validate; rejects absolute/drive/traversal/encrypted/too-large/too-many entries.
- `http.c`: raw socket HTTP/1.1 client (HTTP only in current build; HTTPS planned via system SSL service or reverse proxy).
- `api.c`: minimal JSON extraction + API calls (catalogue, feed, save detail, auth, upload, rate, report, icon, download).
- `gfx.c`: stb_truetype atlases from `romfs:/SpaceMono-Regular.ttf`, stb_image (JPEG/PNG), rounded rects, clipping.
- Local backups: `sdmc:/switch/SaveHub/backups/<title_id>/<timestamp>/`; also scans `sdmc:/switch/Checkpoint/saves/<game>/<backup>/` read-only.
- Downloads: `sdmc:/switch/SaveHub/downloads/save-<id>-<title>.zip`; staging/extract: `sdmc:/switch/SaveHub/staging/<title_id>/`.
- Restore flow: download -> SHA-256 check -> safe extract -> backup current save (`pre-restore-<timestamp>`) -> restore -> `fsdevCommitDevice` -> per-file SHA-256 verify. On any failure original backup preserved and reported.
- Upload flow: pick installed game -> profile -> local backup -> optional private/public -> metadata prompts (swkbd) -> package+validate -> review -> 3-step upload -> icon upload.

## Backend (`backend/`)

- Python 3 stdlib only: `ThreadingHTTPServer`, `sqlite3`, `zipfile`, `hashlib`, manual AWS SigV4 for R2.
- API versioned under `/api/v1`. See `backend/README.md`.
- Metadata in SQLite (`savehub.db`); archive blobs in object storage:
  - `LocalStorage` (filesystem, dev/small VPS)
  - `R2Storage` (S3-compatible, Cloudflare R2 free tier; downloads proxied through API).
- Upload protocol: `POST /uploads` metadata -> `PUT /uploads/{id}` raw zip (optional `X-Archive-Sha256`) -> `POST /uploads/{id}/commit`. Server validates zip structure/paths/sizes, computes SHA-256, rejects duplicates by hash.
- Safety: PBKDF2-HMAC-SHA256 passwords, hashed bearer tokens, token-bucket rate limits (register/login/upload/download/report/icon), archive size 64 MB compressed / 256 MB unpacked / 4000 entries cap.

## Data flow

Console <-> HTTP(S) <-> Caddy (TLS) <-> SaveHub API <-> SQLite + object storage.

No console identifiers/personal info uploaded: only username/display name, game title ID/name, save files, optional title/desc/tags/version. Note: save files themselves may contain in-game personal data (player names etc.) - surfaced in UI text.
