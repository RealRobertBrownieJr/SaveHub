# SaveHub backend

Zero-dependency Python 3 (stdlib only) community save repository API.

## Run

```powershell
python backend/server.py --host 0.0.0.0 --port 8787 --data backend/data
```

Data directory holds `savehub.db` (SQLite) and `objects/` (icons; archives when local storage).

Archive storage is selected with env vars:

- `SAVEHUB_STORAGE=local` (default) - archives in `data/objects/archives`.
- `SAVEHUB_STORAGE=r2` - Cloudflare R2 / S3-compatible:
  - `SAVEHUB_R2_ENDPOINT` (e.g. `https://<account-id>.r2.cloudflarestorage.com`)
  - `SAVEHUB_R2_BUCKET`
  - `SAVEHUB_R2_ACCESS_KEY_ID`
  - `SAVEHUB_R2_SECRET_ACCESS_KEY`
  - `SAVEHUB_R2_REGION` (default `auto`)

Deploy with Docker + Caddy: see `docs/DEPLOY.md`.

## API (v1)

All endpoints under `/api/v1`. JSON except archive download.

### Auth (optional for browsing)
- `POST /auth/register` `{username, password, display_name?}` -> `{token, user}`
- `POST /auth/login` `{username, password}` -> `{token, user}`
- `POST /auth/device` `{device_key, display_name?}` -> `{token, user, created}`. Auto-provisions one account per device key (console uses a random key stored per Switch profile; no password/sign-in). Repeat calls return the same account.
- `GET /users/me` (Bearer token)
- `PATCH /users/me` (Bearer token) `{username?, display_name?}` -> updated user
- `GET /users/{username}`

### Games
- `GET /games?q=`
- `GET /games/{title_id}`
- `GET /games/{title_id}/icon` (JPEG)
- `PUT /games/{title_id}/icon` (auth, raw JPEG body, <=512 KiB)
- `GET /games/{title_id}/saves?sort=popular|rating|newest|downloads&q=&tag=&limit=&offset=`

### Saves
- `GET /saves/{id}`
- `GET /saves/{id}/download` (zip, increments download count)
- `POST /saves/{id}/rate` (auth) `{rating:1..5}`
- `POST /saves/{id}/report` (auth) `{reason, details?}`
- `DELETE /saves/{id}` (owner or admin)
- `GET /feed?type=trending|recent&limit=`

### Upload (two-step, console friendly)
1. `POST /uploads` (auth) JSON metadata:
   `{game_title_id, game_name?, title, description?, tags?, game_version?, required_dlc?, compatibility?}` -> `{upload_id}`
2. `PUT /uploads/{upload_id}` (auth) raw zip body. Header `X-Archive-Sha256` optional; server always computes.
3. `POST /uploads/{upload_id}/commit` (auth) -> save record (runs validation, duplicate detection, moderation queue)

Uploads/archives are deleted from staging after commit or expiry.

### Moderation
- `GET /admin/reports` (admin)
- `POST /admin/reports/{id}/resolve` (admin) `{action: "none"|"remove", note?}`
- `POST /admin/saves/{id}/status` (admin) `{status: "approved"|"rejected"|"pending"}`

## Server-side safety

- Archives treated as untrusted: zip structure validation, path traversal rejection, entry count/size caps, encrypted/unsafe entries rejected.
- SHA-256 integrity hash and archive duplicate rejection.
- Token bucket rate limits on register, upload, download, report.
- Passwords PBKDF2-HMAC-SHA256; tokens stored hashed.
- Archive bytes stored in object storage (`objects/archives` or R2), metadata in SQLite.

HTTPS is expected to be terminated by a reverse proxy (Caddy/nginx) in production; the console client supports HTTPS through the system SSL service in a later milestone. See `docs/ARCHITECTURE.md`.
