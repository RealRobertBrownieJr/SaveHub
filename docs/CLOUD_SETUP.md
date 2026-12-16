# SaveHub Cloud Setup

**Current permanent host: PythonAnywhere** — see `docs/PYTHONANYWHERE_DEPLOY.md`.
Live backend: `https://savehub.example.com` (free Beginner account, no card,
persistent 512 MB disk, forced HTTPS). The console config already points there.

Older paths kept below for reference:

- **Option A (no account, LAN only):** backend on your PC + **catbox.moe** archive storage + **localtunnel** HTTPS tunnel.
  - `tools\cloud_tunnel.ps1` starts backend with `SAVEHUB_STORAGE=catbox`, opens `https://<random>.loca.lt`, prints URL + health.
  - Set `SAVEHUB_STORAGE=catbox` in env when starting backend manually. Archives upload to `https://catbox.moe/user/api.php`
    (anonymous, 200 MB/file, permanent); `backend\data\objects\archives\_catbox_map.json` maps sha256 key -> catbox URL.
  - `loca.lt` is used because your DNS filter blocks `lhr.life`, `trycloudflare`, `serveo`, `pinggy` subdomains.
  - Console: Settings -> Server URL -> printed `https://*.loca.lt` URL.
  - Limits: PC must stay on, URL changes per tunnel restart, catbox files cannot be deleted remotely (anonymous).
- **Option B (permanent, cheap, no domain purchase):** any Ubuntu VPS + `https://<VPS_IP>.sslip.io` (resolves through your
  DNS filter, Caddy gets a Let's Encrypt cert automatically) + catbox storage. One command on the VPS:
  `sudo bash tools/deploy_vps.sh <VPS_IP>.sslip.io`.
  VPS picks with no real-info/KYC requirements: BuyVM (crypto), BitLaunch (crypto), Njalla (crypto), or any €4/mo provider.
  Optional later: Cloudflare R2 (needs Cloudflare account) — set `SAVEHUB_STORAGE=r2` + `SAVEHUB_R2_*` in `.env`.
- **Option C (Oracle free VM):** below, requires real-info signup.

---

# Option B — Oracle Cloud + Cloudflare R2

Goal: SaveHub backend reachable at `https://<your-domain>` (HTTPS via Caddy), saves stored in a
Cloudflare R2 bucket instead of the local disk.

You need to create the accounts yourself (signup requires your email / payment card verification).
Everything else is prepared in this repo.

---

## 1. Oracle Cloud free VM (Ubuntu 24.04)

1. Sign up / log in at https://cloud.oracle.com (choose a home region near you).
2. **Create instance** → *Create a VM instance*:
   - Image: **Canonical Ubuntu 24.04**
   - Shape: **VM.Standard.E2.1.Micro** (Always Free) or Ampere A1 (Always Free, 4 OCPU / 24 GB)
   - Networking: create/choose VCN, **assign a public IPv4 address**
   - SSH key: upload your public key (or download the generated private key)
3. After it boots, note the **public IP** (e.g. `203.0.113.10`).

### Open ports 80 and 443

In the Oracle console: **Networking → VCN → Security Lists → Default Security List → Add Ingress Rules**
- Source `0.0.0.0/0`, IP protocol TCP, Destination port `80`
- Source `0.0.0.0/0`, IP protocol TCP, Destination port `443`

Also check the instance's firewall (Ubuntu images usually ship with iptables rules blocking these):

```bash
sudo iptables -I INPUT 6 -m state --state NEW -p tcp --dport 80 -j ACCEPT
sudo iptables -I INPUT 6 -m state --state NEW -p tcp --dport 443 -j ACCEPT
sudo netfilter-persistent save
```

### Install Docker

```bash
ssh ubuntu@<PUBLIC_IP>
curl -fsSL https://get.docker.com | sudo sh
sudo usermod -aG docker $USER
# log out and back in
docker --version
```

---

## 2. Cloudflare R2 bucket + API token

1. Log in at https://dash.cloudflare.com.
2. On the left sidebar open **R2 Object Storage** (first time: activate R2; free tier 10 GB, card may be requested).
3. **Create bucket** → name `savehub-archives` → location automatic → Create.
4. On the bucket page copy the **S3 API endpoint**: `https://<account-id>.r2.cloudflarestorage.com`.
   (Also shown on the R2 overview page as *Account ID*.)
5. Create the API token: **R2 → Overview → Manage R2 API Tokens → Create API Token**:
   - Permissions: **Object Read & Write**
   - Specify bucket: `savehub-archives`
   - TTL: forever
   - Create → copy **Access Key ID** and **Secret Access Key** (secret shown only once).

---

## 3. Domain + DNS

Use any domain you own (Cloudflare Registrar, Namecheap, etc.). Add an **A record**:

```
savehub.yourdomain.com   A   <ORACLE_PUBLIC_IP>   (DNS only / grey cloud is fine)
```

If the domain is on Cloudflare DNS, keep the record **proxied OFF (grey cloud)** while Caddy
obtains its certificate, or use Cloudflare SSL mode Full; the simplest is grey cloud.

Caddy will automatically request a Let's Encrypt certificate once DNS resolves to the VM and
ports 80/443 are open.

---

## 4. Deploy on the VM

Copy the repo to the VM (git clone or scp), then:

```bash
cd SaveHub
cp .env.example .env
nano .env
```

Fill in `.env`:

```ini
SAVEHUB_DOMAIN=savehub.yourdomain.com
SAVEHUB_STORAGE=r2
SAVEHUB_R2_ENDPOINT=https://<account-id>.r2.cloudflarestorage.com
SAVEHUB_R2_BUCKET=savehub-archives
SAVEHUB_R2_ACCESS_KEY_ID=<access key id>
SAVEHUB_R2_SECRET_ACCESS_KEY=<secret access key>
SAVEHUB_R2_REGION=auto
```

Start:

```bash
sudo docker compose up -d --build
sudo docker compose logs -f caddy backend
```

First boot Caddy needs a minute to get the certificate. Verify:

```bash
curl https://savehub.yourdomain.com/api/v1/health
# {"ok": true, ...}
```

The SQLite database (`/data`) lives in the `savehub_data` Docker volume and survives restarts.
Save archives go to R2 (bucket `savehub-archives`, key prefix `archives/`).

### Promote an admin (optional)

```bash
sudo docker compose exec backend python server.py --data /data --make-admin <username>
```

---

## 5. Point the console client at the cloud

On the Switch: **SaveHub → Settings → Server URL** → enter `https://savehub.yourdomain.com`
(or change the default in `app/source/common.c` / settings screen and rebuild).

HTTPS is supported by the client through the console's system SSL service (`app/source/http.c`),
with CA + hostname + date verification enabled. Debug output for TLS failures is written to
`sdmc:/switch/SaveHub/debug.log` (`https handshake failed ...` / `https read failed ...`).

Client error codes from HTTP/TLS:
- `-11` SSL context/connection setup failed
- `-12` TLS handshake failed (hostname/CA/date mismatch or blocked network)

---

## 6. Smoke test

1. Open SaveHub on the console, confirm Profile shows a device identity (auto-registered).
2. Game page → Local Saves → **Y** upload a save. Backend log should show `PUT /api/v1/saves/...` 201.
3. In Cloudflare R2 → bucket → you should see `archives/<sha256>.zip`.
4. From another Switch / after deleting local backups, open the same game's Community Saves,
   open the save, restore it. Verify the game reads the restored save.

## Costs / safety

- Oracle Always Free VM: $0.
- Cloudflare R2 free tier: 10 GB storage, no egress fees.
- Backend validates every archive (SHA-256, zip-slip, size/entry caps, duplicate detection, rate limit).
- Keep `.env` off git (already ignored); rotate R2 keys if leaked.
