# Roadmap

## Done
- Phase 1 discovery: Checkpoint architecture inspected (GPLv3 + terms 7.b/7.c), Switch 2 APIs proven via ns2mcp, toolchain confirmed (libounce, minizip/zlib, no curl/mbedtls/freetype).
- Phase 2 proof of concept: console app boots on hardware, creates dirs/config, renders UI; backend runs with 11/11 tests.
- Phase 3 repository: backend API, SQLite, local + R2 object storage, Docker/Caddy deploy files.

## In progress
- Hardware verification of UI after font atlas fix.
- End-to-end hardware test: backup -> upload -> discover -> download -> restore on disposable save.

## Next
- HTTPS in console client (system SSL `ssl` service: context, root CA, hostname verify) or document reverse-proxy requirement.
- Moderation admin UX in client (currently API only).
- Screenshots metadata/upload.
- Delete own saves from client.
- Checkpoint interop polish (import/export layout meta).
- Rename/delete confirmations verified on hardware.
- In-game personal data warning before public share.
- Robustness tests on hardware: failed download, corrupt zip, server offline, restore failure recovery.

## Later
- Google Sign-In (OAuth device flow) for accounts.
- SaveHub deployment: VPS + R2 + HTTPS domain.
- Optional mirrors (Google Drive / Mega) via backend-side mirroring.
