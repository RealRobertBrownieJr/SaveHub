# Deploying SaveHub

Production shape: one small VPS (or Oracle Cloud Always Free) running the backend behind Caddy (automatic HTTPS), archives in Cloudflare R2 (optional) or the data volume.

## 1. DNS

Point `savehub.example.com` at the server IP (A/AAAA record). Caddy needs this before first start to issue a certificate.

## 2. Configure

```bash
cp .env.example .env
# edit .env: SAVEHUB_DOMAIN, SAVEHUB_STORAGE=r2 + R2 credentials (or leave local)
```

### Cloudflare R2 setup

1. Cloudflare dashboard -> R2 -> Create bucket `savehub-archives`.
2. Create an R2 API token (Object Read & Write on that bucket). Copy Access Key ID + Secret Access Key.
3. Set `SAVEHUB_STORAGE=r2` and the four `SAVEHUB_R2_*` values in `.env`.
4. Endpoint is `https://<account-id>.r2.cloudflarestorage.com` (no bucket name in endpoint).
5. Free tier: 10 GB storage, zero egress fees. Backend streams downloads through `/api/v1/saves/{id}/download` so the console needs no presigned URLs.

## 3. Run

```bash
docker compose up -d --build
docker compose logs -f backend
curl https://savehub.example.com/api/v1/health
```

## 4. Promote an admin

```bash
docker compose exec backend python server.py --data /data --make-admin <username>
```

## 5. Point the console at it

Settings -> Server URL -> `https://savehub.example.com` (HTTPS support in console client is tracked in docs/ROADMAP.md; until then use `http://<server>:8787`).

## Without Docker

```bash
python backend/server.py --host 127.0.0.1 --port 8787 --data /var/lib/savehub
```

Put nginx/Caddy in front for TLS. The API is stateless besides the data directory.
