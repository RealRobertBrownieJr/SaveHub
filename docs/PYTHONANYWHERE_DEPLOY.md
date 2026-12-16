# SaveHub on PythonAnywhere (current permanent host)

SaveHub's backend is live on a free PythonAnywhere Beginner account:

- URL: `https://savehub.example.com`
- Account username: `savehub-user`
- Login email: `dev@example.com` (password saved in `C:\Users\dev\.savehub-pythonanywhere.json`)
- Disk: 512 MB persistent, includes SQLite DB + icons + uploaded archives
- HTTPS: forced (`force_https`), certificate managed by PythonAnywhere
- Backend: original `backend/server.py`, served through `pythonanywhere/wsgi.py`

## How it works

- `pythonanywhere/wsgi.py` adapts WSGI requests to `server.Handler` (the original
  stdout/stdlib HTTP handler). No rewrite of the API logic was needed.
- `HybridStorage` stores new uploads on PythonAnywhere's persistent disk and falls back
  to `_catbox_map.json` / `files.catbox.moe` if an older archive is not on disk.
- Existing SQLite data (users, devices, saves, ratings) and icons were migrated.
- Console config `/switch/SaveHub/config.json` now has
  `server = https://savehub.example.com`.

## Redeploy updates

Set the PythonAnywhere API token and run the deploy script:

```powershell
$env:PYTHONANYWHERE_TOKEN = "<token from Account -> API Token>"
python tools\deploy_pythonanywhere.py
```

The script snapshots the local SQLite DB (WAL-safe) when syncing data,
uploads `server.py` and `pythonanywhere/wsgi.py`, rewrites the WSGI file
and reloads the web app. By default it only updates code; set
`$env:SAVEHUB_PA_SYNC_DATA = "1"` to also upload the local DB/icons/archives
(overwrites the live DB — only use when local data is the source of truth).

## Limits to keep in mind

- Free account disk is 512 MB total. Keep uploads reasonably small; archives are
  validated (zip-slip/size/entry caps) before commit.
- Outbound internet is allowlisted; `files.catbox.moe` is on the allowlist.
- Free web apps may be paused if the account expires without login; PythonAnywhere
  reminders help keep it active.

## Notes

- Cloudflare Workers was abandoned because new accounts hit error `10034`
  (`email_verified` stays `false` even after the verification link returns success).
- Railway email OTP login also failed with `400 code incorrect or has expired`.
