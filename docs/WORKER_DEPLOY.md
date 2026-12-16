# SaveHub on Cloudflare Workers (free, email-only account)

Permanent host for the SaveHub API. No credit card, no VPS, no domain purchase:
- API: Cloudflare Worker (`worker/src/index.js`) — same routes/JSON as `backend/server.py`
- Database: Cloudflare D1 (SQLite) — users, devices, tokens, saves, ratings, reports
- Icons: D1 table `icons` (base64, <=512 KB each)
- Archives: catbox.moe (anonymous, 200 MB/file)
- URL: `https://savehub-api.<your-subdomain>.workers.dev` (resolves through your DNS filter)

Free plan limits (enough for a community): Workers 100k requests/day, D1 5 GB / 5M rows read/day,
128 MB memory per request, 10 ms CPU per request (PBKDF2 login is the heaviest path; device auth skips it).

## One-time setup (needs you, browser)

1. Create a Cloudflare account at https://dash.cloudflare.com/sign-up (email + password only, free plan).
2. Open a terminal in `C:\Users\dev\SaveHub\worker` and run:
   ```
   npx wrangler login
   ```
   A browser opens; click **Allow**. Wrangler stores the OAuth token on this PC, no password shared.

## Deploy (assistant runs these once login is done)

```bash
cd worker
npx wrangler d1 create savehub-db          # prints database_id -> paste into wrangler.toml
npx wrangler d1 execute savehub-db --remote --file=schema.sql
python migrate_to_d1.py > migration.sql    # run from repo root: python worker/migrate_to_d1.py > worker/migration.sql
npx wrangler d1 execute savehub-db --remote --file=migration.sql   # optional: copy current users/saves/icons
npx wrangler deploy
```

Then in SaveHub on the console: **Settings -> Server URL** -> `https://savehub-api.<subdomain>.workers.dev`.

Check `curl https://<worker-url>/api/v1/health` and test a save upload + download.

## Notes

- `wrangler.toml` needs the real `database_id` from `wrangler d1 create`.
- If the worker subdomain differs, the deploy output prints the exact URL.
- Updating code later: edit `worker/src/index.js` then `npx wrangler deploy`.
- Promote an admin: `npx wrangler d1 execute savehub-db --remote --command "UPDATE users SET role='admin' WHERE username='...'"`
- Local test (no Cloudflare login): `npx wrangler dev --local --port 8790` after applying `schema.sql` with `--local`.
