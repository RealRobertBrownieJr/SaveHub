# SaveHub

Community save-sharing homebrew for Nintendo Switch 2: a controller-first console client plus a self-hosted repository backend.

## Layout

- `app/` - Switch 2 NRO client (C, libounce/libnx, software framebuffer, minizip/zlib, stb_truetype/stb_image).
- `backend/` - Python 3 stdlib API server (SQLite metadata + archive object storage: local disk or Cloudflare R2).
- `docs/` - architecture, roadmap, progress log, deployment.
- `reference/Checkpoint` - GPLv3 reference clone (not committed; not linked, patterns reimplemented).

## Quick start (dev)

Backend:

```powershell
python backend/server.py --host 0.0.0.0 --port 8787 --data backend/data
```

Console app:

```powershell
powershell -ExecutionPolicy Bypass -File app\build.ps1
# copy app\savehub.nro to sdmc:/switch/savehub.nro
```

Console config is `sdmc:/switch/SaveHub/config.json` (server URL editable in Settings).

## Tests

```powershell
python backend/test_api.py
```

## Licences / attribution

SaveHub reimplements save mount/backup/restore patterns learned from Checkpoint (FlagBrew, GPLv3 with additional terms 7.b/7.c). No Checkpoint source is compiled into SaveHub. Bundled font: Space Mono, SIL Open Font License (`app/romfs/SpaceMono-OFL.txt`). stb_image / stb_truetype: public domain / MIT.
