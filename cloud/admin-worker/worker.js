// RECREC admin panel + gated video delivery for Cloudflare Workers.
// Bindings: BUCKET (R2 bucket, e.g. "recrec").
// Secrets:  ADMIN_PASSWORD, SESSION_SECRET.
// State:    _admin/state.json inside the bucket (metadata only: status and shares).

const STATE_KEY = "_admin/state.json";
const VIDEO_PREFIX = "recrec/";
const COOKIE = "recrec_admin";
const WEEK = 7 * 24 * 60 * 60 * 1000;

export default {
  async fetch(request, env) {
    const url = new URL(request.url);
    try {
      if (url.pathname === "/admin" || url.pathname === "/admin/" ||
          url.pathname === "/admin/login" || url.pathname === "/admin/logout") {
        return await handleAdmin(request, env, url);
      }
      if (url.pathname.startsWith("/api/")) {
        return await handleApi(request, env, url);
      }
      return await serveVideo(request, env, url);
    } catch (error) {
      return new Response("Server error: " + (error && error.message ? error.message : error), {
        status: 500,
        headers: { "content-type": "text/plain; charset=utf-8", "cache-control": "no-store" },
      });
    }
  },
};

// ---------------------------------------------------------------- auth

function constantEqual(a, b) {
  if (typeof a !== "string" || typeof b !== "string") return false;
  let diff = a.length ^ b.length;
  const length = Math.max(a.length, b.length);
  for (let i = 0; i < length; i++) {
    diff |= (a.charCodeAt(i % Math.max(1, a.length)) || 0) ^
            (b.charCodeAt(i % Math.max(1, b.length)) || 0);
  }
  return diff === 0 && a.length === b.length;
}

async function sign(secret, value) {
  const key = await crypto.subtle.importKey(
    "raw", new TextEncoder().encode(secret),
    { name: "HMAC", hash: "SHA-256" }, false, ["sign"]);
  const signature = await crypto.subtle.sign(
    "HMAC", key, new TextEncoder().encode(value));
  return btoa(String.fromCharCode(...new Uint8Array(signature)))
    .replace(/\+/g, "-").replace(/\//g, "_").replace(/=+$/, "");
}

function getCookie(request, name) {
  const raw = request.headers.get("Cookie") || "";
  for (const part of raw.split(";")) {
    const [key, ...rest] = part.trim().split("=");
    if (key === name) return rest.join("=");
  }
  return null;
}

async function isAuthed(request, env) {
  if (!env.SESSION_SECRET) return false;
  const value = getCookie(request, COOKIE);
  if (!value) return false;
  const [expires, signature] = value.split(".");
  if (!expires || !signature || Number(expires) < Date.now()) return false;
  const expected = await sign(env.SESSION_SECRET, expires);
  return constantEqual(signature, expected);
}

function cookieHeader(value, maxAge) {
  return COOKIE + "=" + value + "; Path=/; HttpOnly; Secure; SameSite=Strict; Max-Age=" + maxAge;
}

function redirect(location, extraHeaders) {
  const headers = new Headers(extraHeaders || {});
  headers.set("Location", location);
  headers.set("Cache-Control", "no-store");
  return new Response(null, { status: 302, headers });
}

// ---------------------------------------------------------------- state

async function loadState(env) {
  const object = await env.BUCKET.get(STATE_KEY);
  if (!object) return { videos: {} };
  try {
    const parsed = JSON.parse(await object.text());
    if (!parsed || typeof parsed !== "object") return { videos: {} };
    if (!parsed.videos || typeof parsed.videos !== "object") parsed.videos = {};
    return parsed;
  } catch {
    return { videos: {} };
  }
}

async function saveState(env, state) {
  await env.BUCKET.put(STATE_KEY, JSON.stringify(state), {
    httpMetadata: { contentType: "application/json; charset=utf-8", cacheControl: "no-store" },
  });
}

function videoUrl(origin, key) {
  return origin.replace(/\/$/, "") + "/" + key.split("/").map(encodeURIComponent).join("/");
}

async function reconcile(env, state) {
  let cursor;
  let changed = false;
  do {
    const page = await env.BUCKET.list({ prefix: VIDEO_PREFIX, cursor, limit: 1000 });
    for (const object of page.objects) {
      const existing = state.videos[object.key];
      if (!existing) {
        state.videos[object.key] = {
          uploaded: object.uploaded.toISOString(),
          size: object.size,
          status: "active",
          sharedCount: 0,
          lastShared: null,
        };
        changed = true;
      } else {
        if (existing.size !== object.size) { existing.size = object.size; changed = true; }
        if (!existing.uploaded) { existing.uploaded = object.uploaded.toISOString(); changed = true; }
        if (existing.status === "missing") { existing.status = "active"; changed = true; }
      }
    }
    cursor = page.truncated ? page.cursor : undefined;
  } while (cursor);
  if (changed) await saveState(env, state);
  return state;
}

function publicList(origin, state) {
  const videos = Object.entries(state.videos)
    .map(([key, value]) => ({
      key,
      name: key.split("/").pop(),
      uploaded: value.uploaded || null,
      size: value.size || 0,
      status: value.status || "active",
      sharedCount: value.sharedCount || 0,
      lastShared: value.lastShared || null,
      deletedAt: value.deletedAt || null,
      url: videoUrl(origin, key),
    }))
    .sort((a, b) => String(b.uploaded).localeCompare(String(a.uploaded)));
  const stats = {
    total: videos.length,
    active: videos.filter((v) => v.status === "active").length,
    shared: videos.filter((v) => v.sharedCount > 0).length,
    disabled: videos.filter((v) => v.status === "disabled").length,
    deleted: videos.filter((v) => v.status === "deleted").length,
    bytes: videos.filter((v) => v.status !== "deleted").reduce((sum, v) => sum + v.size, 0),
  };
  return { videos, stats };
}

// ---------------------------------------------------------------- admin

async function handleAdmin(request, env, url) {
  if (!env.ADMIN_PASSWORD || !env.SESSION_SECRET) {
    return new Response("Configure the ADMIN_PASSWORD and SESSION_SECRET secrets for this Worker first.", {
      status: 500, headers: { "content-type": "text/plain; charset=utf-8" },
    });
  }

  if (url.pathname === "/admin/logout") {
    return redirect("/admin", { "Set-Cookie": cookieHeader("", 0) });
  }

  if (url.pathname === "/admin/login" && request.method === "POST") {
    const form = await request.formData();
    const password = String(form.get("password") || "");
    if (!constantEqual(password, env.ADMIN_PASSWORD)) {
      return loginPage("Wrong password.", 401);
    }
    const expires = String(Date.now() + WEEK);
    const token = expires + "." + await sign(env.SESSION_SECRET, expires);
    return redirect("/admin", { "Set-Cookie": cookieHeader(token, WEEK / 1000) });
  }

  if (url.pathname !== "/admin" && url.pathname !== "/admin/") {
    return redirect("/admin");
  }

  if (!(await isAuthed(request, env))) {
    return loginPage("", 200);
  }

  return new Response(adminPage(), {
    headers: { "content-type": "text/html; charset=utf-8", "cache-control": "no-store" },
  });
}

// ---------------------------------------------------------------- api

async function handleApi(request, env) {
  if (!(await isAuthed(request, env))) {
    return json({ error: "unauthorized" }, 401);
  }
  const url = new URL(request.url);
  if (url.pathname === "/api/videos" && request.method === "GET") {
    const state = await reconcile(env, await loadState(env));
    return json(publicList(url.origin, state));
  }
  if (url.pathname === "/api/videos/action" && request.method === "POST") {
    const origin = request.headers.get("Origin");
    if (origin && origin !== url.origin) return json({ error: "bad origin" }, 403);
    let body;
    try { body = await request.json(); } catch { return json({ error: "bad body" }, 400); }
    const key = String(body.key || "");
    const action = String(body.action || "");
    if (!key.startsWith(VIDEO_PREFIX) || key.length > 512) return json({ error: "bad key" }, 400);

    const state = await loadState(env);
    if (!state.videos[key]) return json({ error: "not found" }, 404);
    const record = state.videos[key];

    if (action === "share") {
      record.sharedCount = (record.sharedCount || 0) + 1;
      record.lastShared = new Date().toISOString();
      await saveState(env, state);
      return json({ ok: true, url: videoUrl(url.origin, key), sharedCount: record.sharedCount });
    }
    if (action === "disable") {
      if (record.status === "deleted") return json({ error: "deleted" }, 409);
      record.status = "disabled";
      record.disabledAt = new Date().toISOString();
      await saveState(env, state);
      return json({ ok: true, status: record.status });
    }
    if (action === "enable") {
      if (record.status === "deleted") return json({ error: "deleted" }, 409);
      record.status = "active";
      record.disabledAt = null;
      await saveState(env, state);
      return json({ ok: true, status: record.status });
    }
    if (action === "delete") {
      await env.BUCKET.delete(key);
      record.status = "deleted";
      record.deletedAt = new Date().toISOString();
      await saveState(env, state);
      return json({ ok: true, status: record.status });
    }
    return json({ error: "bad action" }, 400);
  }
  return json({ error: "not found" }, 404);
}

function json(value, status = 200) {
  return new Response(JSON.stringify(value), {
    status,
    headers: { "content-type": "application/json; charset=utf-8", "cache-control": "no-store" },
  });
}

// ---------------------------------------------------------------- video delivery

function parseRange(header) {
  if (!header) return null;
  const match = /^bytes=(\d*)-(\d*)$/.exec(header.trim());
  if (!match) return null;
  const start = match[1] === "" ? null : Number(match[1]);
  const end = match[2] === "" ? null : Number(match[2]);
  if (start === null && end === null) return null;
  if (start === null) return { suffix: end };
  if (end === null) return { offset: start };
  if (end < start) return null;
  return { offset: start, length: end - start + 1 };
}

function baseHeaders(object) {
  const headers = new Headers();
  if (object.httpMetadata && object.httpMetadata.contentType) {
    headers.set("content-type", object.httpMetadata.contentType);
  } else {
    headers.set("content-type", "application/octet-stream");
  }
  headers.set("etag", object.httpEtag || "");
  headers.set("accept-ranges", "bytes");
  headers.set("cache-control", "no-store");
  return headers;
}

async function serveVideo(request, env, url) {
  if (url.pathname === "/" || url.pathname === "") {
    return new Response(null, { status: 302, headers: { "Location": "/admin", "Cache-Control": "no-store" } });
  }
  if (request.method !== "GET" && request.method !== "HEAD") {
    return new Response("Method not allowed", { status: 405, headers: { "allow": "GET, HEAD" } });
  }
  let key;
  try { key = decodeURIComponent(url.pathname.replace(/^\/+/, "")); }
  catch { return new Response("Bad request", { status: 400 }); }
  if (!key.startsWith(VIDEO_PREFIX) || key.length > 512) {
    return new Response("Not found", { status: 404 });
  }

  const state = await loadState(env);
  const record = state.videos[key];
  if (record && (record.status === "disabled" || record.status === "deleted")) {
    const deleted = record.status === "deleted";
    return new Response(deleted ? "This video was deleted." : "This video is disabled.", {
      status: 410,
      headers: { "content-type": "text/plain; charset=utf-8", "cache-control": "no-store" },
    });
  }

  if (request.method === "HEAD") {
    const object = await env.BUCKET.head(key);
    if (!object) return new Response("Not found", { status: 404 });
    const headers = baseHeaders(object);
    headers.set("content-length", String(object.size));
    return new Response(null, { status: 200, headers });
  }

  const range = parseRange(request.headers.get("Range"));
  const object = await env.BUCKET.get(key, range ? { range } : undefined);
  if (!object) return new Response("Not found", { status: 404 });

  const headers = baseHeaders(object);
  headers.set("content-disposition", "inline; filename=\"" +
    key.split("/").pop().replace(/"/g, "") + "\"");
  let status = 200;
  if (object.range) {
    status = 206;
    headers.set("content-range", "bytes " + object.range.offset + "-" +
      (object.range.offset + object.range.length - 1) + "/" + object.size);
    headers.set("content-length", String(object.range.length));
  } else {
    headers.set("content-length", String(object.size));
  }
  return new Response(request.method === "HEAD" ? null : object.body, { status, headers });
}

// ---------------------------------------------------------------- pages

function loginPage(error, status) {
  const errorHtml = error ? '<p class="error">' + error + '</p>' : "";
  const html = `<!doctype html>
<html lang="en"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>RECREC Admin</title>
<link rel="icon" href="data:,">
<style>
:root{color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;min-height:100vh;display:grid;place-items:center;background:#111113;color:#f5f5f7;
  font:14px/1.5 "Segoe UI",system-ui,sans-serif}
.card{width:min(92vw,360px);padding:28px;border:1px solid #29292e;border-radius:18px;background:#1b1b1e}
.brand{display:flex;align-items:center;gap:12px;margin-bottom:22px}
.logo{width:38px;height:38px;border-radius:11px;background:linear-gradient(#48de72,#1eba54);position:relative}
.logo::after{content:"";position:absolute;inset:9px;border-radius:50%;background:#0c110e}
h1{font-size:18px;margin:0;letter-spacing:.02em}
h1 span{color:#8a8a92;font-weight:400;font-size:12px;display:block;letter-spacing:.12em;text-transform:uppercase;margin-top:2px}
label{display:block;font-size:11px;letter-spacing:.12em;text-transform:uppercase;color:#82828a;margin:0 0 6px}
input{width:100%;padding:11px 12px;border-radius:10px;border:1px solid #3a3a42;background:#232327;color:#f5f5f7;font:inherit;outline:none}
input:focus{border-color:#3ddc5a}
button{width:100%;margin-top:16px;padding:12px;border:0;border-radius:10px;background:#22c55e;color:#08130c;font:600 14px inherit;cursor:pointer}
button:hover{background:#3ddc5a}
.error{color:#ef4444;font-size:12.5px;margin:12px 0 0}
.hint{color:#6f6f78;font-size:11.5px;margin-top:16px}
</style></head><body>
<form class="card" method="post" action="/admin/login">
  <div class="brand"><div class="logo"></div><h1>recrec <span>Admin panel</span></h1></div>
  <label for="password">Password</label>
  <input id="password" name="password" type="password" autocomplete="current-password" autofocus>
  ${errorHtml}
  <button type="submit">Enter</button>
  <p class="hint">Videos are served only when active. Disabled and deleted links return 410.</p>
</form></body></html>`;
  return new Response(html, {
    status: status || 200,
    headers: { "content-type": "text/html; charset=utf-8", "cache-control": "no-store" },
  });
}

function adminPage() {
  return `<!doctype html>
<html lang="es"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>RECREC Admin</title>
<link rel="icon" href="data:,">
<style>
:root{color-scheme:dark}
*{box-sizing:border-box}
body{margin:0;background:#111113;color:#f5f5f7;font:14px/1.5 "Segoe UI",system-ui,sans-serif}
header{display:flex;align-items:center;gap:14px;padding:18px 24px;border-bottom:1px solid #29292e;background:#17171a;position:sticky;top:0;z-index:5}
.logo{width:34px;height:34px;border-radius:10px;background:linear-gradient(#48de72,#1eba54);position:relative;flex:none}
.logo::after{content:"";position:absolute;inset:8px;border-radius:50%;background:#0c110e}
h1{font-size:17px;margin:0;font-weight:600}
h1 span{display:block;font-size:10px;color:#82828a;letter-spacing:.16em;text-transform:uppercase;font-weight:500}
.spacer{flex:1}
a.ghost,button.ghost{background:transparent;border:1px solid #3a3a42;color:#d8d8de;border-radius:9px;padding:8px 12px;font:inherit;font-size:12.5px;text-decoration:none;cursor:pointer}
button.ghost:hover,a.ghost:hover{border-color:#5a5a64}
main{max-width:1180px;margin:0 auto;padding:24px}
.stats{display:grid;grid-template-columns:repeat(auto-fit,minmax(140px,1fr));gap:12px;margin-bottom:20px}
.stat{border:1px solid #29292e;border-radius:14px;background:#1b1b1e;padding:14px 16px}
.stat b{display:block;font-size:22px;line-height:1.2}
.stat small{color:#82828a;font-size:10.5px;letter-spacing:.12em;text-transform:uppercase}
.toolbar{display:flex;gap:10px;align-items:center;flex-wrap:wrap;margin-bottom:12px}
.tabs{display:flex;gap:4px;flex-wrap:wrap}
.tabs button{border:1px solid transparent;background:#1b1b1e;color:#a8a8b0;border-radius:999px;padding:7px 13px;font:500 12.5px inherit;cursor:pointer}
.tabs button.active{background:#22c55e;color:#08130c}
input.search{margin-left:auto;min-width:220px;padding:9px 12px;border-radius:9px;border:1px solid #3a3a42;background:#1b1b1e;color:#f5f5f7;font:inherit;outline:none}
.tableWrap{border:1px solid #29292e;border-radius:16px;background:#17171a;overflow:auto}
table{width:100%;border-collapse:collapse;min-width:840px}
th,td{text-align:left;padding:12px 14px;border-bottom:1px solid #242429;vertical-align:middle}
tr:last-child td{border-bottom:0}
th{font-size:10.5px;letter-spacing:.12em;text-transform:uppercase;color:#82828a;font-weight:600;background:#1b1b1e}
td.name{max-width:330px}
td.name .file{font-weight:600;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
td.name .key{font-size:11px;color:#6f6f78;overflow:hidden;text-overflow:ellipsis;white-space:nowrap}
.badge{display:inline-block;padding:3px 9px;border-radius:999px;font-size:10.5px;font-weight:600;letter-spacing:.04em;text-transform:uppercase}
.badge.active{background:#12351f;color:#6ee7a0}
.badge.disabled{background:#3a2f12;color:#f5c451}
.badge.deleted{background:#3a1618;color:#f87171}
.badge.missing{background:#2a2a30;color:#a8a8b0}
.shared{color:#8a8a92;font-size:12px}
.actions{display:flex;gap:6px;flex-wrap:wrap}
.actions button{border:1px solid #3a3a42;background:#232327;color:#e8e8ee;border-radius:8px;padding:6px 9px;font:500 11.5px inherit;cursor:pointer}
.actions button:hover{border-color:#5a5a64}
.actions button.primary{background:#22c55e;border-color:#22c55e;color:#08130c}
.actions button.danger{color:#f87171}
.empty{padding:48px 16px;text-align:center;color:#82828a}
footer{color:#5f5f68;font-size:11px;text-align:center;margin:22px 0 8px}
.toast{position:fixed;left:50%;bottom:24px;transform:translateX(-50%);background:#22c55e;color:#08130c;
  padding:10px 16px;border-radius:999px;font-weight:600;font-size:12.5px;opacity:0;pointer-events:none;transition:opacity .2s}
.toast.show{opacity:1}
@media(max-width:640px){main{padding:16px} input.search{width:100%;margin-left:0}}
</style></head><body>
<header>
  <div class="logo"></div>
  <h1>recrec <span>Video admin</span></h1>
  <div class="spacer"></div>
  <a class="ghost" href="/admin/logout">Log out</a>
</header>
<main>
  <section class="stats">
    <div class="stat"><b id="statTotal">0</b><small>Videos</small></div>
    <div class="stat"><b id="statSize">0</b><small>Storage</small></div>
    <div class="stat"><b id="statShared">0</b><small>Shared</small></div>
    <div class="stat"><b id="statDisabled">0</b><small>Disabled</small></div>
    <div class="stat"><b id="statDeleted">0</b><small>Deleted</small></div>
  </section>
  <div class="toolbar">
    <div class="tabs" id="tabs">
      <button data-filter="all" class="active">All</button>
      <button data-filter="active">Active</button>
      <button data-filter="shared">Shared</button>
      <button data-filter="disabled">Disabled</button>
      <button data-filter="deleted">Deleted</button>
    </div>
    <input class="search" id="search" placeholder="Search by name or key">
  </div>
  <div class="tableWrap">
    <table><thead><tr>
      <th>Video</th><th>Uploaded</th><th>Size</th><th>Status</th><th>Shared</th><th>Actions</th>
    </tr></thead><tbody id="rows"></tbody></table>
    <div class="empty" id="empty" hidden>No videos in this view.</div>
  </div>
  <footer>Links are served through this Worker. Disabled and deleted videos return 410. Delete removes the file from R2.</footer>
</main>
<div class="toast" id="toast"></div>
<script>
let videos = [];
let filter = 'all';
let query = '';
const $ = (id) => document.getElementById(id);
const rows = $('rows');
const toast = $('toast');

function formatBytes(bytes) {
  if (!bytes) return '0 B';
  const units = ['B','KB','MB','GB','TB'];
  const i = Math.min(units.length - 1, Math.floor(Math.log(bytes) / Math.log(1024)));
  return (bytes / Math.pow(1024, i)).toFixed(i ? 2 : 0) + ' ' + units[i];
}
function formatDate(value) {
  if (!value) return '—';
  const date = new Date(value);
  return isNaN(date) ? '—' : date.toLocaleString();
}
function showToast(text) {
  toast.textContent = text;
  toast.classList.add('show');
  setTimeout(() => toast.classList.remove('show'), 1800);
}
async function copy(text) {
  try { await navigator.clipboard.writeText(text); showToast('Link copied'); }
  catch { prompt('Copy the link', text); }
}
function badge(status) {
  const span = document.createElement('span');
  span.className = 'badge ' + status;
  span.textContent = status;
  return span;
}
function render() {
  const visible = videos.filter(v => {
    if (filter === 'shared') return v.sharedCount > 0 && v.status !== 'deleted';
    if (filter === 'active') return v.status === 'active';
    if (filter !== 'all' && v.status !== filter) return false;
    if (query) {
      const needle = query.toLowerCase();
      if (!v.name.toLowerCase().includes(needle) && !v.key.toLowerCase().includes(needle)) return false;
    }
    return true;
  });
  rows.replaceChildren();
  for (const v of visible) {
    const tr = document.createElement('tr');
    const nameTd = document.createElement('td');
    nameTd.className = 'name';
    const file = document.createElement('div'); file.className = 'file'; file.textContent = v.name;
    const key = document.createElement('div'); key.className = 'key'; key.textContent = v.key;
    nameTd.append(file, key);
    const dateTd = document.createElement('td'); dateTd.textContent = formatDate(v.uploaded);
    const sizeTd = document.createElement('td'); sizeTd.textContent = formatBytes(v.size);
    const statusTd = document.createElement('td'); statusTd.append(badge(v.status));
    const sharedTd = document.createElement('td'); sharedTd.className = 'shared';
    sharedTd.textContent = v.sharedCount ? v.sharedCount + ' · ' + formatDate(v.lastShared) : '—';
    const actionsTd = document.createElement('td');
    const actions = document.createElement('div'); actions.className = 'actions';
    if (v.status !== 'deleted') {
      const share = document.createElement('button');
      share.className = 'primary'; share.textContent = 'Share';
      share.onclick = () => act(v.key, 'share');
      const copyBtn = document.createElement('button');
      copyBtn.textContent = 'Copy link'; copyBtn.onclick = () => copy(v.url);
      const disable = document.createElement('button');
      disable.textContent = v.status === 'disabled' ? 'Enable' : 'Disable';
      disable.onclick = () => act(v.key, v.status === 'disabled' ? 'enable' : 'disable');
      const del = document.createElement('button');
      del.className = 'danger'; del.textContent = 'Delete';
      del.onclick = () => {
        if (confirm('Delete this video permanently?\\n\\n' + v.name + '\\n\\nThe link will stop working.')) act(v.key, 'delete');
      };
      actions.append(share, copyBtn, disable, del);
    }
    actionsTd.append(actions);
    tr.append(nameTd, dateTd, sizeTd, statusTd, sharedTd, actionsTd);
    rows.append(tr);
  }
  $('empty').hidden = visible.length !== 0;
  $('statTotal').textContent = videos.length;
  $('statSize').textContent = formatBytes(videos.filter(v => v.status !== 'deleted').reduce((s, v) => s + v.size, 0));
  $('statShared').textContent = videos.filter(v => v.sharedCount > 0).length;
  $('statDisabled').textContent = videos.filter(v => v.status === 'disabled').length;
  $('statDeleted').textContent = videos.filter(v => v.status === 'deleted').length;
}
async function load() {
  const res = await fetch('/api/videos', { credentials: 'same-origin' });
  if (res.status === 401) { location.href = '/admin'; return; }
  const data = await res.json();
  videos = data.videos || [];
  render();
}
async function act(key, action) {
  const res = await fetch('/api/videos/action', {
    method: 'POST', credentials: 'same-origin',
    headers: { 'content-type': 'application/json' },
    body: JSON.stringify({ key, action })
  });
  const data = await res.json().catch(() => ({}));
  if (!res.ok) { showToast(data.error || 'Action failed'); return; }
  if (action === 'share' && data.url) await copy(data.url);
  await load();
}
$('tabs').addEventListener('click', (event) => {
  const button = event.target.closest('button[data-filter]');
  if (!button) return;
  filter = button.dataset.filter;
  for (const b of $('tabs').querySelectorAll('button')) b.classList.toggle('active', b === button);
  render();
});
$('search').addEventListener('input', (event) => { query = event.target.value.trim(); render(); });
load();
</script></body></html>`;
}