# SaveHub

A community save-sharing homebrew app for **Nintendo Switch 2 and Nintendo Switch 1**.

SaveHub lets you back up your game saves, share them with the community, browse and download saves uploaded by other players, and restore them safely. Everything is controller-first on the console, with no manual sign-in and no PC required.

An official community backend is built into the app and used by default, so no setup is required.

---

## Download

Grab the latest NRO from the **[Releases](../../releases)** page:

| File | Platform | Runtime |
|---|---|---|
| `savehub-switch2-v*.nro` | Nintendo Switch 2 | libounce / kaiHEN |
| `savehub-switch1-v*.nro` | Nintendo Switch 1 | standard libnx / Atmosphère |

### Install

1. Copy the NRO to your SD card:
   - Switch 2: `sdmc:/switch/savehub.nro`
   - Switch 1: `sdmc:/switch/savehub_switch1.nro`
2. Launch it from the homebrew menu (hbmenu / title override).
3. No config file is needed. The app creates `sdmc:/switch/SaveHub/` and connects to the default server automatically.

---

## Features

### Save management

- **Installed Games** — lists your installed titles with NACP names, icons, title IDs, versions, save state and backup counts.
- **Backup all saves** — press `Y` on Installed Games to back up every save for the active Switch profile in one go.
- **Local Backups** — browse backups per game with game name, titleID, date (`dd.mm.yy-HH:MM`), size and source pill:
  - `SysNAND` — regular console save data
  - `LayeredFS` — nx2-flow local save (Switch 2)
  - `Checkpoint` — existing Checkpoint backups are detected and can be restored, shared, renamed or deleted
- **Bulk operations** — press `Minus` in Local Backups to enter select mode:
  - `A` mark/unmark, `X` mark all/clear
  - `Y` delete marked backups
  - `ZR` restore marked backups
  - `B` exit select mode
- **Downloads** — downloaded community archives are kept locally so they can be restored again later; `Y` toggles auto-delete after restore.
- **Local browser access** — while SaveHub is running, open the `http://<switch-ip>:42069` address shown in **Settings** on a PC on the same Wi-Fi:
  - browse local save backups with game titles/icons and download them as `.zip` files
  - replace a backup with an uploaded `.zip` archive, or delete old backups
  - upload a new `.zip` archive from the PC into the console's Downloads, then restore it from the Downloads screen
- **Restore destination** — when restoring on Switch 2, choose **Auto / SysNAND / nx2-flow**:
  - **Auto** = SysNAND if a NAND save exists, otherwise nx2-flow
  - Existing saves are backed up automatically before restoring

### Community save sharing

- **Upload** — pick a game, pick a Switch profile, back up the save, add title/description/tags/version, and upload. Game icons are uploaded automatically.
- **Community Saves** — browse games with community saves; search with `ZL`; open a game to see community saves.
- **Trending Saves** — popular saves across the whole community.
- **Recently Uploaded / Your Recent Uploads** — shows only *your* uploads; press `X` on one to delete it.
- **Ratings and reports** — rate saves 1–5 or report problem uploads.
- **Compatibility labels** — automatically set from the title ID:
  - Switch 2 native titles (`04...`) → `Switch 2 only`
  - Switch 1 titles (`01...`) → `Switch 1 & Switch 2`

### Accounts with no sign-in

SaveHub creates an account automatically for each Switch profile using a random device key stored on the SD card. There is no password or sign-in screen.

- The generated username is visible in **Profile** and can be edited there.
- Usernames are unique on the server. If a name is already taken, the server returns `username already taken`.
- **Use the same account on multiple consoles**:
  1. On Console A: **Profile → `X Export link`**. This writes `sdmc:/switch/SaveHub/account.token`.
  2. Copy that file to Console B's `sdmc:/switch/SaveHub/account.token`.
  3. Launch SaveHub on Console B (or use **Profile → `Y Import link`**).
  4. Both consoles now use the same account and username. Uploads, ratings and username changes are shared.

### Safety

Saves are treated as untrusted input at every step:

- SHA-256 verification of downloaded archives.
- Zip validation: rejects zip-slip paths, absolute/drive paths, symlinks, encrypted entries, too many entries and oversized archives.
- Only save-like files are accepted; executable/archive magic headers and extensions are rejected.
- Server-side archive size caps: 256 MB compressed / 1 GB unpacked.
- Duplicate archives are rejected by hash.
- Restores never overwrite silently: the current save is backed up first, then restored, committed and verified file-by-file.
- Restore destination and auto-delete are shown on an explicit confirmation screen.

---

## Controls

| Button | Action |
|---|---|
| `L` | Enter the sidebar (Home, Installed Games, Community Saves, Trending Saves, Recently Uploaded, Local Backups, Downloads, Profile, Settings) |
| `B` / `Right` | Leave sidebar / go back |
| `A` | Open / confirm / select |
| `Y` | Context action (backup all saves, upload, toggle, delete upload, etc.) |
| `X` | Context action (delete upload, rate, report, export link, auto-delete toggle) |
| `Up` / `Down` | Move selection |
| `ZL` | Search games / saves |
| `Minus` | Toggle select mode in Local Backups |
| `Plus` | Exit app |

### Profile screen

| Button | Action |
|---|---|
| `A` | Edit your SaveHub username |
| `X` | Export `account.token` for linking another console |
| `Y` | Import `account.token` (or retry connection if not connected) |

---

## How it works

### Console client (`app/`)

- Written in C with a software RGBA8888 framebuffer (1280×720) and its own UI.
- **Switch 2 build** uses [libounce](https://github.com/devkitPro) / libnx.
- **Switch 1 build** uses standard libnx and is built with `PLATFORM=switch1`.
- Title enumeration uses `nsListApplicationRecord`, `fsSaveDataInfoReader` and nx2-flow game metadata.
- Saves are mounted with `fsOpenSaveDataFileSystem` / `fsOpenSaveDataFileSystemBySystemSaveDataId`.
- Restore uses journal-aware commits (`fsdevCommitDevice`) so larger save files do not hit the save journal limit.
- HTTPS uses the console's system SSL service.
- Local data lives under `sdmc:/switch/SaveHub/`:
  - `config.json` — server URL, token, profile keys, settings
  - `account.token` — optional account link file
  - `backups/<titleid>/<timestamp>/` — local backups
  - `downloads/` — downloaded archives
  - `cache/` — icons and cached metadata

### Backend (`backend/`)

Zero-dependency Python 3 (stdlib only) API server:

- `ThreadingHTTPServer`, SQLite metadata, zip validation and hashing.
- Archive storage keyed by SHA-256; metadata in SQLite.
- Production host runs on PythonAnywhere through `pythonanywhere/wsgi.py`, with a hybrid storage adapter.
- Upload protocol:
  1. `POST /api/v1/uploads` — metadata
  2. `PUT /api/v1/uploads/{id}` — raw zip
  3. `POST /api/v1/uploads/{id}/commit` — validate + commit
- Passwords use PBKDF2-HMAC-SHA256; bearer tokens are stored hashed.
- Rate limiting on register/login/upload/download/report/icon endpoints.
- API endpoints are documented in [`backend/README.md`](backend/README.md).

### Data flow

```
Switch client <-> HTTPS <-> SaveHub API <-> SQLite + archive storage
```

No console identifiers or personal info are uploaded; only username/display name, game title ID/name, save files and optional metadata. Save files themselves may contain in-game personal data (player names etc.).

---

## Build from source

### Requirements

- devkitPro with devkitA64, libnx and `msys2`
- Switch 2: libounce (`$DEVKITPRO/libounce`)
- portlibs: `minizip`, `zlib`
- Windows PowerShell (scripts provided) or adapt the `make` command for Linux/macOS

### Switch 2

```powershell
powershell -ExecutionPolicy Bypass -File app\build.ps1
# output: app\savehub.nro
```

### Switch 1

```powershell
powershell -ExecutionPolicy Bypass -File app\build_switch1.ps1
# output: app\savehub_switch1.nro
```

### Backend (local dev)

```powershell
python backend/server.py --host 0.0.0.0 --port 8787 --data backend/data
```

Run tests:

```powershell
python backend/test_api.py
```

Deployment guide: [`docs/PYTHONANYWHERE_DEPLOY.md`](docs/PYTHONANYWHERE_DEPLOY.md).

---

## Project layout

```
app/            Switch client (C)
backend/        Python 3 API server + tests
pythonanywhere/ WSGI adapter for the live backend
docs/           Architecture and progress notes
tools/          Icon generator and backend deploy script
```

---

## Credits and licence

- SaveHub is licensed under the **GNU General Public License v3.0** (see `LICENSE`). It reimplements backup/restore patterns learned from [Checkpoint](https://github.com/FlagBrew/Checkpoint) (FlagBrew). No Checkpoint source code is compiled into SaveHub.
- Bundled font: [Space Mono](https://fonts.google.com/specimen/Space+Mono), SIL Open Font License (`app/romfs/SpaceMono-OFL.txt`).
- [stb_image / stb_truetype](https://github.com/nothings/stb): public domain / MIT.
- Built with devkitPro (libnx, libounce), minizip and zlib.
