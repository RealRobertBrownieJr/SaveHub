// SaveHub API v1 — Cloudflare Worker (D1 + catbox.moe archive storage)
// Same routes/JSON as backend/server.py so the Switch client works unchanged.

const API_VERSION = "v1";
const MAX_ARCHIVE_BYTES = 64 * 1024 * 1024;
const MAX_UNPACKED_BYTES = 256 * 1024 * 1024;
const MAX_ZIP_ENTRIES = 4000;
const MAX_ICON_BYTES = 512 * 1024;
const MAX_METADATA_BYTES = 64 * 1024;
const TOKEN_TTL = 60 * 60 * 24 * 30;
const CATBOX_API = "https://catbox.moe/user/api.php";
const USERNAME_RE = /^[A-Za-z0-9_.-]{3,32}$/;

const enc = new TextEncoder();
const dec = new TextDecoder();

class HttpError extends Error {
    constructor(status, message, code = "error") {
        super(message);
        this.status = status;
        this.code = code;
    }
}

const now = () => Math.floor(Date.now() / 1000);

// ---------------------------------------------------------------------------
// crypto helpers
// ---------------------------------------------------------------------------

function toHex(buf) {
    const b = new Uint8Array(buf);
    let s = "";
    for (let i = 0; i < b.length; i++) s += b[i].toString(16).padStart(2, "0");
    return s;
}

function fromHex(hex) {
    const out = new Uint8Array(hex.length / 2);
    for (let i = 0; i < out.length; i++) out[i] = parseInt(hex.substr(i * 2, 2), 16);
    return out;
}

function randomHex(bytes) {
    const b = new Uint8Array(bytes);
    crypto.getRandomValues(b);
    return toHex(b);
}

async function sha256Hex(input) {
    const data = typeof input === "string" ? enc.encode(input) : input;
    return toHex(await crypto.subtle.digest("SHA-256", data));
}

async function hashPassword(password, saltHex) {
    const key = await crypto.subtle.importKey("raw", enc.encode(password), "PBKDF2", false, ["deriveBits"]);
    const bits = await crypto.subtle.deriveBits(
        { name: "PBKDF2", salt: fromHex(saltHex), iterations: 120000, hash: "SHA-256" },
        key,
        256,
    );
    return toHex(bits);
}

function safeEqual(a, b) {
    if (typeof a !== "string" || typeof b !== "string" || a.length !== b.length) return false;
    let r = 0;
    for (let i = 0; i < a.length; i++) r |= a.charCodeAt(i) ^ b.charCodeAt(i);
    return r === 0;
}

// ---------------------------------------------------------------------------
// db helpers
// ---------------------------------------------------------------------------

const dbAll = async (env, sql, args = []) => (await env.DB.prepare(sql).bind(...args).all()).results || [];
const dbFirst = async (env, sql, args = []) => await env.DB.prepare(sql).bind(...args).first();
const dbRun = async (env, sql, args = []) => await env.DB.prepare(sql).bind(...args).run();

// ---------------------------------------------------------------------------
// rate limiting (in-memory per isolate; good enough as a first line)
// ---------------------------------------------------------------------------

const buckets = new Map();

function rateAllowed(key, rate, burst) {
    const t = Date.now() / 1000;
    const cur = buckets.get(key) || { tokens: burst, last: t };
    const tokens = Math.min(burst, cur.tokens + (t - cur.last) * rate);
    if (tokens < 1) {
        buckets.set(key, { tokens, last: t });
        return false;
    }
    buckets.set(key, { tokens: tokens - 1, last: t });
    if (buckets.size > 20000) buckets.clear();
    return true;
}

// ---------------------------------------------------------------------------
// validation helpers
// ---------------------------------------------------------------------------

function safeTitleId(tid) {
    if (!tid) return null;
    tid = String(tid).toLowerCase().replace(/0x/g, "");
    return /^[0-9a-f]{16}$/.test(tid) ? tid : null;
}

function normalizeTags(tags) {
    if (tags == null) return [];
    if (typeof tags === "string") tags = tags.split(",").map((t) => t.trim());
    const out = [];
    if (Array.isArray(tags)) {
        for (let t of tags) {
            if (typeof t !== "string") continue;
            t = t.trim().slice(0, 32);
            if (t && !out.includes(t)) out.push(t);
        }
    }
    return out.slice(0, 12);
}

function validateZip(buf) {
    const u = new Uint8Array(buf);
    const dv = new DataView(buf);
    if (u.length < 22) throw new Error("not a valid zip archive");
    let eocd = -1;
    const minPos = Math.max(0, u.length - 22 - 65535);
    for (let i = u.length - 22; i >= minPos; i--) {
        if (dv.getUint32(i, true) === 0x06054b50) { eocd = i; break; }
    }
    if (eocd < 0) throw new Error("not a valid zip archive");
    const count = dv.getUint16(eocd + 10, true);
    const cdSize = dv.getUint32(eocd + 12, true);
    const cdOffset = dv.getUint32(eocd + 16, true);
    if (count === 0) throw new Error("archive is empty");
    if (count === 0xffff || cdOffset === 0xffffffff || cdSize === 0xffffffff) {
        throw new Error("ZIP64 archives are not supported");
    }
    if (count > MAX_ZIP_ENTRIES) throw new Error(`too many entries (${count} > ${MAX_ZIP_ENTRIES})`);
    if (cdOffset + cdSize > u.length) throw new Error("not a valid zip archive");
    let p = cdOffset;
    let total = 0;
    let files = 0;
    for (let i = 0; i < count; i++) {
        if (p + 46 > u.length || dv.getUint32(p, true) !== 0x02014b50) {
            throw new Error("not a valid zip archive");
        }
        const flags = dv.getUint16(p + 8, true);
        const uncomp = dv.getUint32(p + 24, true);
        const nameLen = dv.getUint16(p + 28, true);
        const extraLen = dv.getUint16(p + 30, true);
        const commentLen = dv.getUint16(p + 32, true);
        const extAttr = dv.getUint32(p + 38, true);
        if (p + 46 + nameLen > u.length) throw new Error("not a valid zip archive");
        const name = dec.decode(u.subarray(p + 46, p + 46 + nameLen));
        if (name.includes("\0")) throw new Error("archive entry contains NUL byte");
        if (name.length > 240) throw new Error("archive entry name too long");
        if (flags & 0x1) throw new Error("encrypted zip entries are not supported");
        const norm = name.replace(/\\/g, "/");
        if (norm.startsWith("/")) throw new Error(`absolute path in archive: ${name}`);
        const parts = norm.split("/").filter((x) => x !== "" && x !== ".");
        if (parts.includes("..")) throw new Error(`path traversal in archive: ${name}`);
        if (parts.length && parts[0].includes(":")) throw new Error(`drive-qualified path in archive: ${name}`);
        const mode = (extAttr >>> 16) & 0o170000;
        if (mode === 0o120000) throw new Error(`symlink entry rejected: ${name}`);
        total += uncomp;
        if (total > MAX_UNPACKED_BYTES) throw new Error("archive expands beyond size limit");
        if (!name.endsWith("/")) files++;
        p += 46 + nameLen + extraLen + commentLen;
    }
    if (files === 0) throw new Error("archive contains no files");
    return { unpacked_size: total, file_count: files };
}

// ---------------------------------------------------------------------------
// serialization
// ---------------------------------------------------------------------------

async function userJson(env, u, includePrivate = false) {
    const cnt = await dbFirst(env, "SELECT COUNT(*) AS c FROM saves WHERE owner_id=? AND status='approved'", [u.id]);
    const d = {
        id: u.id,
        username: u.username,
        display_name: u.display_name,
        role: u.role,
        created_at: u.created_at,
        upload_count: cnt ? cnt.c : 0,
    };
    if (includePrivate) d.email = null;
    return d;
}

async function gameJson(env, g) {
    const sc = await dbFirst(env, "SELECT COUNT(*) AS c FROM saves WHERE game_title_id=? AND status='approved'", [g.title_id]);
    const dl = await dbFirst(env, "SELECT COALESCE(SUM(download_count),0) AS d FROM saves WHERE game_title_id=? AND status='approved'", [g.title_id]);
    return {
        title_id: g.title_id,
        name: g.name,
        platform: g.platform,
        icon_url: g.icon_path ? `/api/${API_VERSION}/games/${g.title_id}/icon` : null,
        save_count: sc ? sc.c : 0,
        download_count: dl ? dl.d : 0,
    };
}

async function saveJson(env, s) {
    const r = await dbFirst(env, "SELECT COALESCE(AVG(rating),0) AS avg, COUNT(*) AS c FROM ratings WHERE save_id=?", [s.id]);
    let tags = [];
    try { tags = JSON.parse(s.tags); } catch (e) { tags = []; }
    const g = await dbFirst(env, "SELECT name FROM games WHERE title_id=?", [s.game_title_id]);
    const avg = r ? Math.round(Number(r.avg || 0) * 100) / 100 : 0;
    return {
        id: s.id,
        game_title_id: s.game_title_id,
        game_name: g ? g.name : s.game_title_id,
        uploader: { id: s.owner_id, username: s.uploader_name },
        title: s.title,
        description: s.description,
        tags,
        game_version: s.game_version,
        required_dlc: s.required_dlc,
        compatibility: s.compatibility,
        file_size: s.archive_size,
        unpacked_size: s.unpacked_size,
        file_count: s.file_count,
        sha256: s.archive_sha256,
        status: s.status,
        download_count: s.download_count,
        rating: { average: avg, count: r ? r.c : 0 },
        created_at: s.created_at,
        download_url: `/api/${API_VERSION}/saves/${s.id}/download`,
        screenshots: [],
    };
}

async function listSaves(env, where, args, sort, limit, offset) {
    const order = {
        newest: "s.created_at DESC, s.id DESC",
        downloads: "s.download_count DESC, s.created_at DESC, s.id DESC",
        rating: "avg_rating DESC, rating_count DESC, s.created_at DESC, s.id DESC",
        popular: "(s.download_count + avg_rating * rating_count * 5 + rating_count * 10) DESC, s.created_at DESC, s.id DESC",
    }[sort] || "s.created_at DESC, s.id DESC";
    const sql = "SELECT s.*, COALESCE((SELECT AVG(rating) FROM ratings r WHERE r.save_id=s.id),0) AS avg_rating, " +
        "(SELECT COUNT(*) FROM ratings r WHERE r.save_id=s.id) AS rating_count FROM saves s WHERE s.status='approved' " +
        where + " ORDER BY " + order + " LIMIT ? OFFSET ?";
    const rows = await dbAll(env, sql, [...args, limit, offset]);
    const out = [];
    for (const row of rows) out.push(await saveJson(env, row));
    return out;
}

async function ensureGame(env, title_id, name) {
    const existing = await dbFirst(env, "SELECT * FROM games WHERE title_id=?", [title_id]);
    if (existing) {
        if (name && (existing.name === "" || existing.name === title_id) && name !== existing.name) {
            await dbRun(env, "UPDATE games SET name=? WHERE title_id=?", [name, title_id]);
            return await dbFirst(env, "SELECT * FROM games WHERE title_id=?", [title_id]);
        }
        return existing;
    }
    await dbRun(env, "INSERT INTO games(title_id,name,created_at) VALUES(?,?,?)", [title_id, (name || title_id).slice(0, 120), now()]);
    return await dbFirst(env, "SELECT * FROM games WHERE title_id=?", [title_id]);
}

// ---------------------------------------------------------------------------
// auth helpers
// ---------------------------------------------------------------------------

async function issueToken(env, userId) {
    const token = randomHex(32);
    const t = now();
    await dbRun(env, "INSERT INTO tokens(token_hash,user_id,created_at,expires_at) VALUES(?,?,?,?)",
        [await sha256Hex(token), userId, t, t + TOKEN_TTL]);
    return token;
}

async function authUser(request, env) {
    const auth = request.headers.get("Authorization") || "";
    if (!auth.startsWith("Bearer ")) return null;
    const tok = auth.slice(7).trim();
    if (!tok) return null;
    const row = await dbFirst(env, "SELECT * FROM tokens WHERE token_hash=?", [await sha256Hex(tok)]);
    if (!row || row.expires_at < now()) return null;
    return await dbFirst(env, "SELECT * FROM users WHERE id=?", [row.user_id]);
}

async function readJson(request) {
    const text = await request.text();
    if (!text) return {};
    if (text.length > MAX_METADATA_BYTES) throw new HttpError(400, "request body too large", "bad_request");
    try {
        const obj = JSON.parse(text);
        if (!obj || typeof obj !== "object" || Array.isArray(obj)) throw new Error("JSON object expected");
        return obj;
    } catch (e) {
        throw new HttpError(400, `invalid JSON: ${e.message}`, "bad_request");
    }
}

// ---------------------------------------------------------------------------
// responses
// ---------------------------------------------------------------------------

function json(status, obj, extraHeaders = {}) {
    return new Response(JSON.stringify(obj), {
        status,
        headers: { "Content-Type": "application/json; charset=utf-8", "Cache-Control": "no-store", ...extraHeaders },
    });
}

function errorJson(status, message, code = "error") {
    return json(status, { error: { code, message } });
}

function clientIp(request) {
    return request.headers.get("CF-Connecting-IP") || request.headers.get("X-Forwarded-For") || "unknown";
}

function checkRate(request, bucket, rate, burst) {
    if (!rateAllowed(`${bucket}:${clientIp(request)}`, rate, burst)) {
        throw new HttpError(429, "rate limit exceeded", "rate_limited");
    }
}

async function catboxUpload(bytes, filename) {
    const boundary = "----SaveHub" + randomHex(8);
    const head = enc.encode(
        `--${boundary}\r\nContent-Disposition: form-data; name="reqtype"\r\n\r\nfileupload\r\n` +
        `--${boundary}\r\nContent-Disposition: form-data; name="fileToUpload"; filename="${filename}"\r\n` +
        `Content-Type: application/zip\r\n\r\n`,
    );
    const tail = enc.encode(`\r\n--${boundary}--\r\n`);
    const body = new Uint8Array(head.length + bytes.length + tail.length);
    body.set(head, 0);
    body.set(bytes, head.length);
    body.set(tail, head.length + bytes.length);
    const resp = await fetch(CATBOX_API, {
        method: "POST",
        headers: {
            "Content-Type": `multipart/form-data; boundary=${boundary}`,
            "Content-Length": String(body.length),
            "User-Agent": "SaveHub/1.0",
            "Accept": "*/*",
        },
        body,
    });
    const url = (await resp.text()).trim();
    if (!url.startsWith("https://files.catbox.moe/")) {
        throw new Error(`catbox upload failed: ${url.slice(0, 200)}`);
    }
    return url;
}

// ---------------------------------------------------------------------------
// request handler
// ---------------------------------------------------------------------------

async function requireAuth(request, env) {
    const user = await authUser(request, env);
    if (!user) throw new HttpError(401, "authentication required", "unauthorized");
    return user;
}

async function requireAdmin(request, env) {
    const user = await requireAuth(request, env);
    if (user.role !== "admin") throw new HttpError(403, "admin role required", "forbidden");
    return user;
}

async function route(request, env) {
    const url = new URL(request.url);
    const path = url.pathname.replace(/\/+$/, "") || "/";
    const method = request.method.toUpperCase();
    const q = (name, dflt = null) => url.searchParams.get(name) ?? dflt;
    let m;

    // ---- health / meta ----
    if (method === "GET" && path === "/api/v1/health") {
        return json(200, { ok: true, service: "savehub", version: API_VERSION, time: now() });
    }
    if (method === "GET" && path === "/api/v1/meta") {
        return json(200, {
            api_versions: [API_VERSION],
            max_archive_bytes: MAX_ARCHIVE_BYTES,
            max_unpacked_bytes: MAX_UNPACKED_BYTES,
            max_zip_entries: MAX_ZIP_ENTRIES,
            max_icon_bytes: MAX_ICON_BYTES,
        });
    }

    // ---- auth ----
    if (method === "POST" && path === "/api/v1/auth/register") {
        checkRate(request, "register", 10 / 60.0, 50);
        const body = await readJson(request);
        const username = String(body.username ?? "").trim();
        const password = String(body.password ?? "");
        const display = String(body.display_name ?? "").trim() || username;
        if (!USERNAME_RE.test(username)) throw new HttpError(400, "username must be 3-32 chars: letters, digits, _ . -", "invalid_username");
        if (password.length < 8 || password.length > 128) throw new HttpError(400, "password must be 8-128 characters", "weak_password");
        if (await dbFirst(env, "SELECT id FROM users WHERE username=?", [username])) {
            throw new HttpError(409, "username already taken", "username_taken");
        }
        const salt = randomHex(16);
        const pwHash = await hashPassword(password, salt);
        const res = await dbRun(env, "INSERT INTO users(username,display_name,password_hash,salt,created_at) VALUES(?,?,?,?,?)",
            [username, display.slice(0, 64), pwHash, salt, now()]);
        const uid = res.meta.last_row_id;
        const token = await issueToken(env, uid);
        const user = await dbFirst(env, "SELECT * FROM users WHERE id=?", [uid]);
        return json(201, { token, user: await userJson(env, user) });
    }

    if (method === "POST" && path === "/api/v1/auth/device") {
        checkRate(request, "device_auth", 30 / 60.0, 30);
        const body = await readJson(request);
        const deviceKey = String(body.device_key ?? "").trim();
        if (deviceKey.length < 16 || deviceKey.length > 128) throw new HttpError(400, "device_key must be 16-128 characters", "invalid_device_key");
        const display = String(body.display_name ?? "").trim().slice(0, 64);
        const keyHash = await sha256Hex(deviceKey);
        const dev = await dbFirst(env, "SELECT * FROM devices WHERE device_key_hash=?", [keyHash]);
        let created = false;
        let user;
        if (dev) {
            user = await dbFirst(env, "SELECT * FROM users WHERE id=?", [dev.user_id]);
            await dbRun(env, "UPDATE devices SET last_seen_at=? WHERE device_key_hash=?", [now(), keyHash]);
            if (display && user && display !== user.display_name) {
                await dbRun(env, "UPDATE users SET display_name=? WHERE id=?", [display, user.id]);
                user = await dbFirst(env, "SELECT * FROM users WHERE id=?", [user.id]);
            }
        } else {
            let base = display.replace(/[^A-Za-z0-9]/g, "").toLowerCase().slice(0, 16) || "player";
            if (base.length < 3) base = "player";
            let username = null;
            for (let i = 0; i < 20; i++) {
                const cand = `${base}_${randomHex(3)}`;
                if (!(await dbFirst(env, "SELECT id FROM users WHERE username=?", [cand]))) { username = cand; break; }
            }
            if (!username) throw new HttpError(500, "could not allocate username", "server_error");
            // Device accounts have no user-chosen password; store an unusable placeholder (no PBKDF2 cost).
            const res = await dbRun(env, "INSERT INTO users(username,display_name,password_hash,salt,created_at) VALUES(?,?,?,?,?)",
                [username, display || username, "!", "", now()]);
            const uid = res.meta.last_row_id;
            await dbRun(env, "INSERT INTO devices(device_key_hash,user_id,created_at,last_seen_at) VALUES(?,?,?,?)",
                [keyHash, uid, now(), now()]);
            user = await dbFirst(env, "SELECT * FROM users WHERE id=?", [uid]);
            created = true;
        }
        const token = await issueToken(env, user.id);
        return json(created ? 201 : 200, { token, user: await userJson(env, user), created });
    }

    if (method === "POST" && path === "/api/v1/auth/login") {
        checkRate(request, "login", 30 / 60.0, 20);
        const body = await readJson(request);
        const username = String(body.username ?? "").trim();
        const password = String(body.password ?? "");
        const u = await dbFirst(env, "SELECT * FROM users WHERE username=?", [username]);
        const ok = u && u.password_hash !== "!" && safeEqual(u.password_hash, await hashPassword(password, u.salt));
        if (!ok) throw new HttpError(401, "invalid username or password", "bad_credentials");
        const token = await issueToken(env, u.id);
        return json(200, { token, user: await userJson(env, u) });
    }

    if (method === "POST" && path === "/api/v1/auth/logout") {
        const user = await requireAuth(request, env);
        const tok = (request.headers.get("Authorization") || "").slice(7).trim();
        await dbRun(env, "DELETE FROM tokens WHERE token_hash=?", [await sha256Hex(tok)]);
        return json(200, { ok: true });
    }

    // ---- users ----
    if (method === "GET" && path === "/api/v1/users/me") {
        const user = await requireAuth(request, env);
        const d = await userJson(env, user, true);
        const saves = await dbAll(env, "SELECT * FROM saves WHERE owner_id=? ORDER BY created_at DESC LIMIT 50", [user.id]);
        d.saves = [];
        for (const s of saves) d.saves.push(await saveJson(env, s));
        const rc = await dbFirst(env, "SELECT COUNT(*) AS c FROM ratings WHERE user_id=?", [user.id]);
        d.rating_count = rc ? rc.c : 0;
        return json(200, d);
    }

    if (method === "PATCH" && path === "/api/v1/users/me") {
        const user = await requireAuth(request, env);
        const body = await readJson(request);
        let newUsername = user.username;
        let newDisplay = user.display_name;
        if ("username" in body) {
            const cand = String(body.username ?? "").trim();
            if (!USERNAME_RE.test(cand)) throw new HttpError(400, "username must be 3-32 chars: letters, digits, _ . -", "invalid_username");
            const clash = await dbFirst(env, "SELECT id FROM users WHERE username=? AND id<>?", [cand, user.id]);
            if (clash) throw new HttpError(409, "username already taken", "username_taken");
            newUsername = cand;
        }
        if ("display_name" in body) {
            const cand = String(body.display_name ?? "").trim().slice(0, 64);
            if (cand) newDisplay = cand;
        }
        if (newUsername !== user.username) {
            await dbRun(env, "UPDATE users SET username=?, display_name=? WHERE id=?", [newUsername, newDisplay, user.id]);
            await dbRun(env, "UPDATE saves SET uploader_name=? WHERE owner_id=?", [newUsername, user.id]);
        } else if (newDisplay !== user.display_name) {
            await dbRun(env, "UPDATE users SET display_name=? WHERE id=?", [newDisplay, user.id]);
        }
        const u = await dbFirst(env, "SELECT * FROM users WHERE id=?", [user.id]);
        return json(200, await userJson(env, u));
    }

    if (method === "GET" && (m = path.match(/^\/api\/v1\/users\/([A-Za-z0-9_.-]{3,32})$/))) {
        const u = await dbFirst(env, "SELECT * FROM users WHERE username=?", [m[1]]);
        if (!u) throw new HttpError(404, "user not found", "not_found");
        const d = await userJson(env, u);
        const saves = await dbAll(env, "SELECT * FROM saves WHERE owner_id=? AND status='approved' ORDER BY created_at DESC LIMIT 50", [u.id]);
        d.saves = [];
        for (const s of saves) d.saves.push(await saveJson(env, s));
        return json(200, d);
    }

    // ---- games ----
    if (method === "GET" && path === "/api/v1/games") {
        const query = String(q("q") || "").trim();
        const limit = Math.min(200, Math.max(1, parseInt(q("limit") || "100", 10) || 100));
        let rows;
        if (query) {
            const like = `%${query}%`;
            rows = await dbAll(env, "SELECT * FROM games WHERE name LIKE ? OR title_id LIKE ? ORDER BY name COLLATE NOCASE LIMIT ?", [like, like, limit]);
        } else {
            rows = await dbAll(env, "SELECT * FROM games ORDER BY name COLLATE NOCASE LIMIT ?", [limit]);
        }
        const games = [];
        for (const g of rows) games.push(await gameJson(env, g));
        return json(200, { games, count: games.length });
    }

    if ((m = path.match(/^\/api\/v1\/games\/([0-9a-fA-F]{16})$/)) && method === "GET") {
        const tid = m[1].toLowerCase();
        const g = await dbFirst(env, "SELECT * FROM games WHERE title_id=?", [tid]);
        if (!g) throw new HttpError(404, "game not found", "not_found");
        const d = await gameJson(env, g);
        d.saves = await listSaves(env, "AND s.game_title_id=?", [tid], q("sort") || "newest", 50, 0);
        return json(200, d);
    }

    if ((m = path.match(/^\/api\/v1\/games\/([0-9a-fA-F]{16})\/icon$/)) && method === "GET") {
        const tid = m[1].toLowerCase();
        const g = await dbFirst(env, "SELECT * FROM games WHERE title_id=?", [tid]);
        if (!g || !g.icon_path) throw new HttpError(404, "no icon", "not_found");
        const ic = await dbFirst(env, "SELECT mime, data FROM icons WHERE title_id=?", [tid]);
        if (!ic) throw new HttpError(404, "no icon", "not_found");
        const bin = atob(ic.data);
        const bytes = new Uint8Array(bin.length);
        for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
        return new Response(bytes, {
            status: 200,
            headers: {
                "Content-Type": ic.mime || "image/jpeg",
                "Content-Length": String(bytes.length),
                "Cache-Control": "public, max-age=86400",
            },
        });
    }

    if ((m = path.match(/^\/api\/v1\/games\/([0-9a-fA-F]{16})\/icon$/)) && method === "PUT") {
        await requireAuth(request, env);
        checkRate(request, "icon", 20 / 60.0, 20);
        const tid = m[1].toLowerCase();
        const buf = await request.arrayBuffer();
        if (buf.byteLength <= 0 || buf.byteLength > MAX_ICON_BYTES) throw new HttpError(413, "icon must be 1..512 KiB", "too_large");
        const u = new Uint8Array(buf);
        const isJpg = u.length >= 3 && u[0] === 0xff && u[1] === 0xd8 && u[2] === 0xff;
        const isPng = u.length >= 8 && u[0] === 0x89 && u[1] === 0x50 && u[2] === 0x4e && u[3] === 0x47 &&
            u[4] === 0x0d && u[5] === 0x0a && u[6] === 0x1a && u[7] === 0x0a;
        if (!isJpg && !isPng) throw new HttpError(400, "icon must be JPEG or PNG", "bad_icon");
        const g = await dbFirst(env, "SELECT * FROM games WHERE title_id=?", [tid]);
        if (!g) throw new HttpError(404, "game not found", "not_found");
        const mime = isJpg ? "image/jpeg" : "image/png";
        const ext = isJpg ? ".jpg" : ".png";
        let b64 = "";
        const chunk = 0x8000;
        for (let i = 0; i < u.length; i += chunk) b64 += String.fromCharCode(...u.subarray(i, i + chunk));
        b64 = btoa(b64);
        await dbRun(env, "INSERT INTO icons(title_id,mime,data) VALUES(?,?,?) ON CONFLICT(title_id) DO UPDATE SET mime=excluded.mime, data=excluded.data",
            [tid, mime, b64]);
        await dbRun(env, "UPDATE games SET icon_path=? WHERE title_id=?", [tid + ext, tid]);
        return json(200, { ok: true, icon_url: `/api/${API_VERSION}/games/${tid}/icon` });
    }

    if ((m = path.match(/^\/api\/v1\/games\/([0-9a-fA-F]{16})\/saves$/)) && method === "GET") {
        const tid = m[1].toLowerCase();
        const sort = q("sort") || "newest";
        const query = String(q("q") || "").trim();
        const tag = String(q("tag") || "").trim();
        const limit = Math.min(100, Math.max(1, parseInt(q("limit") || "50", 10) || 50));
        const offset = Math.max(0, parseInt(q("offset") || "0", 10) || 0);
        let where = "AND s.game_title_id=?";
        let args = [tid];
        if (query) {
            const like = `%${query}%`;
            where += " AND (s.title LIKE ? OR s.description LIKE ? OR s.uploader_name LIKE ?)";
            args = [...args, like, like, like];
        }
        let saves = await listSaves(env, where, args, sort, limit, offset);
        if (tag) saves = saves.filter((s) => s.tags.some((t) => t.toLowerCase() === tag.toLowerCase()));
        return json(200, { saves, count: saves.length, sort });
    }

    // ---- feed ----
    if (method === "GET" && path === "/api/v1/feed") {
        const kind = q("type") || "recent";
        const limit = Math.min(100, Math.max(1, parseInt(q("limit") || "30", 10) || 30));
        let saves;
        if (kind === "trending") {
            const since = now() - 7 * 86400;
            const rows = await dbAll(env,
                "SELECT s.*, COALESCE((SELECT AVG(rating) FROM ratings r WHERE r.save_id=s.id),0) AS avg_rating, " +
                "(SELECT COUNT(*) FROM ratings r WHERE r.save_id=s.id) AS rating_count FROM saves s " +
                "WHERE s.status='approved' ORDER BY (s.download_count * 1.0 + rating_count * 25 + " +
                "CASE WHEN s.created_at>? THEN 20 ELSE 0 END) DESC, s.created_at DESC LIMIT ?", [since, limit]);
            saves = [];
            for (const r of rows) saves.push(await saveJson(env, r));
        } else {
            saves = await listSaves(env, "", [], "newest", limit, 0);
        }
        return json(200, { saves, count: saves.length, type: kind });
    }

    // ---- uploads ----
    if (method === "POST" && path === "/api/v1/uploads") {
        const user = await requireAuth(request, env);
        checkRate(request, "upload", 20 / 600.0, 60);
        const body = await readJson(request);
        const tid = safeTitleId(body.game_title_id);
        if (!tid) throw new HttpError(400, "game_title_id must be 16 hex digits", "invalid_title_id");
        const title = String(body.title ?? "").trim();
        if (title.length < 1 || title.length > 80) throw new HttpError(400, "title required (1-80 chars)", "invalid_title");
        const meta = {
            game_title_id: tid,
            game_name: String(body.game_name ?? "").trim().slice(0, 120),
            title,
            description: String(body.description ?? "").trim().slice(0, 2000),
            tags: normalizeTags(body.tags),
            game_version: String(body.game_version ?? "").trim().slice(0, 40),
            required_dlc: String(body.required_dlc ?? "").trim().slice(0, 120),
            compatibility: String(body.compatibility ?? "").trim().slice(0, 240),
        };
        const uploadId = randomHex(12);
        await dbRun(env, "INSERT INTO uploads(upload_id,user_id,meta,created_at) VALUES(?,?,?,?)",
            [uploadId, user.id, JSON.stringify(meta), now()]);
        return json(201, { upload_id: uploadId, put_url: `/api/${API_VERSION}/uploads/${uploadId}`, max_archive_bytes: MAX_ARCHIVE_BYTES });
    }

    if ((m = path.match(/^\/api\/v1\/uploads\/([0-9a-f]{24})$/)) && method === "PUT") {
        const user = await requireAuth(request, env);
        const row = await dbFirst(env, "SELECT * FROM uploads WHERE upload_id=?", [m[1]]);
        if (!row || row.user_id !== user.id) throw new HttpError(404, "upload not found", "not_found");
        if (row.state !== "pending" && row.state !== "uploaded") throw new HttpError(409, "upload already committed", "conflict");
        const len = parseInt(request.headers.get("Content-Length") || "0", 10);
        if (len <= 0) throw new HttpError(400, "empty archive body", "bad_request");
        if (len > MAX_ARCHIVE_BYTES) throw new HttpError(413, "archive exceeds size limit", "too_large");
        const buf = await request.arrayBuffer();
        if (buf.byteLength === 0) throw new HttpError(400, "empty archive body", "bad_request");
        if (buf.byteLength > MAX_ARCHIVE_BYTES) throw new HttpError(413, "archive exceeds size limit", "too_large");
        const sha = await sha256Hex(buf);
        const claimed = (request.headers.get("X-Archive-Sha256") || "").toLowerCase().trim();
        if (claimed && claimed !== sha) throw new HttpError(400, "archive checksum mismatch", "checksum_mismatch");
        let stats;
        try {
            stats = validateZip(buf);
        } catch (e) {
            throw new HttpError(400, e.message, "invalid_archive");
        }
        let archiveUrl;
        try {
            archiveUrl = await catboxUpload(new Uint8Array(buf), sha + ".zip");
        } catch (e) {
            throw new HttpError(500, "archive storage upload failed: " + e.message, "storage_error");
        }
        await dbRun(env,
            "UPDATE uploads SET sha256=?, archive_size=?, unpacked_size=?, file_count=?, archive_url=?, state='uploaded' WHERE upload_id=?",
            [sha, buf.byteLength, stats.unpacked_size, stats.file_count, archiveUrl, row.upload_id]);
        return json(200, { ok: true, sha256: sha, archive_size: buf.byteLength, unpacked_size: stats.unpacked_size, file_count: stats.file_count });
    }

    if ((m = path.match(/^\/api\/v1\/uploads\/([0-9a-f]{24})\/commit$/)) && method === "POST") {
        const user = await requireAuth(request, env);
        const row = await dbFirst(env, "SELECT * FROM uploads WHERE upload_id=?", [m[1]]);
        if (!row || row.user_id !== user.id) throw new HttpError(404, "upload not found", "not_found");
        if (row.state === "committed") throw new HttpError(409, "already committed", "conflict");
        if (row.state !== "uploaded" || !row.sha256 || !row.archive_url) throw new HttpError(409, "archive not uploaded yet", "not_ready");
        const meta = JSON.parse(row.meta);
        const dup = await dbFirst(env, "SELECT * FROM saves WHERE archive_sha256=?", [row.sha256]);
        if (dup) {
            return json(409, {
                error: { code: "duplicate", message: "an identical archive already exists" },
                existing_save_id: dup.id,
                existing_save: await saveJson(env, dup),
            });
        }
        await ensureGame(env, meta.game_title_id, meta.game_name);
        const res = await dbRun(env,
            "INSERT INTO saves(game_title_id,owner_id,uploader_name,title,description,tags,game_version," +
            "required_dlc,compatibility,archive_path,archive_size,archive_sha256,unpacked_size,file_count," +
            "status,created_at) VALUES(?,?,?,?,?,?,?,?,?,?,?,?,?,?,?,?)",
            [meta.game_title_id, user.id, user.username, meta.title, meta.description, JSON.stringify(meta.tags),
             meta.game_version, meta.required_dlc, meta.compatibility, row.archive_url, row.archive_size,
             row.sha256, row.unpacked_size, row.file_count, "approved", now()]);
        await dbRun(env, "UPDATE uploads SET state='committed' WHERE upload_id=?", [row.upload_id]);
        const save = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [res.meta.last_row_id]);
        return json(201, await saveJson(env, save));
    }

    // ---- saves ----
    if (method === "GET" && path === "/api/v1/saves") {
        const sort = q("sort") || "newest";
        const query = String(q("q") || "").trim();
        const limit = Math.min(100, Math.max(1, parseInt(q("limit") || "50", 10) || 50));
        const offset = Math.max(0, parseInt(q("offset") || "0", 10) || 0);
        let where = "";
        let args = [];
        if (query) {
            const like = `%${query}%`;
            where = "AND (s.title LIKE ? OR s.description LIKE ? OR s.uploader_name LIKE ?)";
            args = [like, like, like];
        }
        return json(200, { saves: await listSaves(env, where, args, sort, limit, offset) });
    }

    if ((m = path.match(/^\/api\/v1\/saves\/(\d+)$/)) && method === "GET") {
        const s = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [parseInt(m[1], 10)]);
        if (!s) throw new HttpError(404, "save not found", "not_found");
        const d = await saveJson(env, s);
        d.ratings_count = d.rating.count;
        return json(200, d);
    }

    if ((m = path.match(/^\/api\/v1\/saves\/(\d+)$/)) && method === "DELETE") {
        const user = await requireAuth(request, env);
        const s = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [parseInt(m[1], 10)]);
        if (!s) throw new HttpError(404, "save not found", "not_found");
        if (s.owner_id !== user.id && user.role !== "admin") throw new HttpError(403, "not your save", "forbidden");
        await dbRun(env, "DELETE FROM saves WHERE id=?", [s.id]);
        return json(200, { ok: true, deleted: s.id });
    }

    if ((m = path.match(/^\/api\/v1\/saves\/(\d+)\/download$/)) && method === "GET") {
        checkRate(request, "download", 2.0, 60);
        const s = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [parseInt(m[1], 10)]);
        if (!s || s.status !== "approved") throw new HttpError(404, "save not found", "not_found");
        let up;
        try {
            up = await fetch(s.archive_path, { headers: { "User-Agent": "SaveHub/1.0" } });
        } catch (e) {
            throw new HttpError(410, "archive missing from storage", "gone");
        }
        if (up.status === 404) throw new HttpError(410, "archive missing from storage", "gone");
        if (!up.ok) throw new HttpError(502, "archive storage error", "storage_error");
        await dbRun(env, "UPDATE saves SET download_count=download_count+1 WHERE id=?", [s.id]);
        const headers = {
            "Content-Type": "application/zip",
            "Content-Disposition": `attachment; filename="save-${s.id}.zip"`,
            "X-Archive-Sha256": s.archive_sha256,
            "Cache-Control": "no-store",
        };
        const cl = up.headers.get("Content-Length");
        if (cl) headers["Content-Length"] = cl;
        return new Response(up.body, { status: 200, headers });
    }

    if ((m = path.match(/^\/api\/v1\/saves\/(\d+)\/rate$/)) && method === "POST") {
        const user = await requireAuth(request, env);
        const s = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [parseInt(m[1], 10)]);
        if (!s || s.status !== "approved") throw new HttpError(404, "save not found", "not_found");
        const body = await readJson(request);
        const rating = parseInt(body.rating, 10);
        if (!(rating >= 1 && rating <= 5)) throw new HttpError(400, "rating 1..5 required", "bad_request");
        await dbRun(env,
            "INSERT INTO ratings(save_id,user_id,rating,created_at) VALUES(?,?,?,?) " +
            "ON CONFLICT(save_id,user_id) DO UPDATE SET rating=excluded.rating, created_at=excluded.created_at",
            [s.id, user.id, rating, now()]);
        const j = await saveJson(env, await dbFirst(env, "SELECT * FROM saves WHERE id=?", [s.id]));
        return json(200, { ok: true, rating: j.rating });
    }

    if ((m = path.match(/^\/api\/v1\/saves\/(\d+)\/report$/)) && method === "POST") {
        const user = await requireAuth(request, env);
        checkRate(request, "report", 10 / 60.0, 10);
        const s = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [parseInt(m[1], 10)]);
        if (!s) throw new HttpError(404, "save not found", "not_found");
        const body = await readJson(request);
        const reason = String(body.reason ?? "").trim().slice(0, 64);
        const details = String(body.details ?? "").trim().slice(0, 1000);
        if (!reason) throw new HttpError(400, "reason required", "bad_request");
        const res = await dbRun(env, "INSERT INTO reports(save_id,reporter_id,reason,details,created_at) VALUES(?,?,?,?,?)",
            [s.id, user.id, reason, details, now()]);
        return json(201, { ok: true, report_id: res.meta.last_row_id });
    }

    // ---- moderation ----
    if (method === "GET" && path === "/api/v1/admin/reports") {
        await requireAdmin(request, env);
        const rows = await dbAll(env,
            "SELECT r.*, s.title AS save_title, u.username AS reporter FROM reports r " +
            "LEFT JOIN saves s ON s.id=r.save_id LEFT JOIN users u ON u.id=r.reporter_id " +
            "ORDER BY r.created_at DESC LIMIT 200");
        return json(200, { reports: rows });
    }

    if ((m = path.match(/^\/api\/v1\/admin\/reports\/(\d+)\/resolve$/)) && method === "POST") {
        await requireAdmin(request, env);
        const body = await readJson(request);
        const rep = await dbFirst(env, "SELECT * FROM reports WHERE id=?", [parseInt(m[1], 10)]);
        if (!rep) throw new HttpError(404, "report not found", "not_found");
        const action = String(body.action ?? "none");
        await dbRun(env, "UPDATE reports SET status='resolved' WHERE id=?", [rep.id]);
        if (action === "remove") await dbRun(env, "UPDATE saves SET status='rejected' WHERE id=?", [rep.save_id]);
        return json(200, { ok: true, action });
    }

    if ((m = path.match(/^\/api\/v1\/admin\/saves\/(\d+)\/status$/)) && method === "POST") {
        await requireAdmin(request, env);
        const body = await readJson(request);
        const status = String(body.status ?? "");
        if (!["approved", "pending", "rejected"].includes(status)) throw new HttpError(400, "invalid status", "bad_request");
        const s = await dbFirst(env, "SELECT * FROM saves WHERE id=?", [parseInt(m[1], 10)]);
        if (!s) throw new HttpError(404, "save not found", "not_found");
        await dbRun(env, "UPDATE saves SET status=? WHERE id=?", [status, s.id]);
        return json(200, { ok: true, status });
    }

    throw new HttpError(404, "not found", "not_found");
}

export default {
    async fetch(request, env, ctx) {
        try {
            return await route(request, env);
        } catch (e) {
            if (e instanceof HttpError) return errorJson(e.status, e.message, e.code);
            console.error("internal error:", e && e.stack ? e.stack : e);
            return errorJson(500, "internal server error", "internal");
        }
    },
};
