#!/usr/bin/env bash
# One-shot SaveHub deployment for a fresh Ubuntu 22.04/24.04 VPS.
# Run as root from the repo root:
#   bash tools/deploy_vps.sh <hostname-or-ip>
# Hostname may be a real domain (savehub.example.com) or a free sslip.io name
# for the VPS IP, e.g. 203.0.113.10.sslip.io (no domain purchase needed).
# Archive storage defaults to catbox.moe (no account). Set SAVEHUB_STORAGE=r2 and
# the SAVEHUB_R2_* vars in .env if you have Cloudflare R2.
set -euo pipefail
cd "$(dirname "$0")/.."

HOST="${1:-}"
if [ -z "$HOST" ]; then
    echo "usage: bash tools/deploy_vps.sh <domain-or-sslip-host>"
    exit 1
fi

if [ "$(id -u)" -ne 0 ]; then
    echo "run as root (sudo bash tools/deploy_vps.sh $HOST)"
    exit 1
fi

# 1. Docker
if ! command -v docker >/dev/null 2>&1; then
    echo "== installing docker =="
    curl -fsSL https://get.docker.com | sh
fi
systemctl enable --now docker

# 2. .env
if [ ! -f .env ]; then
    cp .env.example .env
    sed -i "s|^SAVEHUB_DOMAIN=.*|SAVEHUB_DOMAIN=$HOST|" .env
    sed -i "s|^SAVEHUB_STORAGE=.*|SAVEHUB_STORAGE=catbox|" .env
    echo "== wrote .env (storage=catbox, domain=$HOST) =="
else
    sed -i "s|^SAVEHUB_DOMAIN=.*|SAVEHUB_DOMAIN=$HOST|" .env
    echo "== reusing existing .env, updated SAVEHUB_DOMAIN=$HOST =="
fi

# 3. Firewall (if ufw is active, allow SSH + HTTP/HTTPS)
if command -v ufw >/dev/null 2>&1; then
    ufw allow 22/tcp >/dev/null 2>&1 || true
    ufw allow 80/tcp >/dev/null 2>&1 || true
    ufw allow 443/tcp >/dev/null 2>&1 || true
fi

# 4. Start backend + Caddy (automatic HTTPS via Let's Encrypt)
docker compose up -d --build

# 5. Wait for certificate + health
echo "== waiting for HTTPS health check at https://$HOST/api/v1/health =="
for i in $(seq 1 30); do
    if curl -fsS --max-time 5 "https://$HOST/api/v1/health" 2>/dev/null; then
        echo
        echo "SaveHub is live at https://$HOST"
        echo "Console: Settings -> Server URL -> https://$HOST"
        exit 0
    fi
    sleep 4
done
echo "Health check did not pass yet. Check: docker compose logs -f caddy backend"
exit 1
