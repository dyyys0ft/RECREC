import worker from "./worker.js";
import { createHash } from "node:crypto";

class MockR2 {
  constructor() { this.map = new Map(); }
  async put(key, value, opts = {}) {
    const bytes = typeof value === "string" ? new TextEncoder().encode(value) : (value instanceof Uint8Array ? value : new Uint8Array(value));
    this.map.set(key, { bytes, uploaded: new Date("2026-12-10T12:00:00Z"), httpMetadata: opts.httpMetadata || {}, httpEtag: '"etag-' + key + '"' });
  }
  async get(key, opts = {}) {
    const stored = this.map.get(key);
    if (!stored) return null;
    let bytes = stored.bytes;
    let range = null;
    if (opts.range) {
      if (opts.range.suffix != null) {
        const start = Math.max(0, bytes.length - opts.range.suffix);
        range = { offset: start, length: bytes.length - start };
        bytes = bytes.slice(start);
      } else {
        const start = opts.range.offset;
        const length = opts.range.length != null ? opts.range.length : bytes.length - start;
        range = { offset: start, length };
        bytes = bytes.slice(start, start + length);
      }
    }
    return {
      key, size: stored.bytes.length, uploaded: stored.uploaded,
      httpMetadata: stored.httpMetadata, httpEtag: stored.httpEtag, range, body: bytes,
      async text() { return new TextDecoder().decode(stored.bytes); },
    };
  }
  async head(key) {
    const stored = this.map.get(key);
    if (!stored) return null;
    return { key, size: stored.bytes.length, uploaded: stored.uploaded, httpMetadata: stored.httpMetadata, httpEtag: stored.httpEtag };
  }
  async delete(key) { this.map.delete(key); }
  async list({ prefix = "", limit = 1000 } = {}) {
    const objects = [...this.map.keys()].filter(k => k.startsWith(prefix)).sort().map(k => {
      const o = this.map.get(k);
      return { key: k, size: o.bytes.length, uploaded: o.uploaded };
    });
    return { objects, truncated: false };
  }
}

const bucket = new MockR2();
const env = { BUCKET: bucket, ADMIN_PASSWORD: "test-pass", SESSION_SECRET: "test-secret" };
const origin = "https://recrec-admin.example.workers.dev";
let failures = 0;
function check(name, condition, extra = "") {
  console.log((condition ? "PASS " : "FAIL ") + name + (extra ? "  " + extra : ""));
  if (!condition) failures++;
}
async function call(path, options = {}, cookie = null) {
  const headers = new Headers(options.headers || {});
  if (cookie) headers.set("Cookie", cookie);
  return worker.fetch(new Request(origin + path, { ...options, headers }), env);
}

const key = "recrec/2026/12/10/My-Demo-abc123.mp4";
await bucket.put(key, new Uint8Array(Array.from({ length: 256 }, (_, i) => i)), { httpMetadata: { contentType: "video/mp4" } });

let res = await call("/");
check("root redirects to admin", res.status === 302 && res.headers.get("location") === "/admin");

res = await call("/admin");
check("login page", res.status === 200 && (await res.text()).includes("Admin panel"));

res = await call("/admin/login", { method: "POST", body: new URLSearchParams({ password: "test-pass" }), headers: { "content-type": "application/x-www-form-urlencoded" } });
const cookie = (res.headers.get("set-cookie") || "").split(";")[0];
check("login sets cookie", res.status === 302 && cookie.startsWith("recrec_admin="));

res = await call("/api/videos", {}, cookie);
let list = await res.json();
check("list videos", res.status === 200 && list.videos.length === 1 && list.videos[0].views === 0, JSON.stringify(list.stats));

res = await call("/api/videos/action", { method: "POST", body: JSON.stringify({ key, action: "title", title: "My Demo Title" }), headers: { "content-type": "application/json" } }, cookie);
const titleData = await res.json();
check("title action", res.status === 200 && titleData.title === "My Demo Title");
res = await call("/api/videos", {}, cookie);
list = await res.json();
check("title in list", list.videos[0].title === "My Demo Title");

res = await call("/" + key);
let html = await res.text();
check("watch page", res.status === 200 && html.includes("<video") && html.includes("recrec") && html.includes("Transcripción") && html.includes("My Demo Title"), res.status + " " + html.length);
res = await call("/" + key);
html = await res.text();
check("watch page counts views", html.includes("2 vistas"), html.match(/\d+ vistas/)?.[0] || "no views");

res = await call("/stream/" + key);
check("stream get 200", res.status === 200 && res.headers.get("content-type") === "video/mp4", res.status + " " + res.headers.get("content-length"));
res = await call("/stream/" + key, { headers: { Range: "bytes=10-19" } });
check("stream range 206", res.status === 206 && res.headers.get("content-range") === "bytes 10-19/256", res.headers.get("content-range"));
res = await call("/stream/" + key, { method: "HEAD" });
check("stream head", res.status === 200 && res.headers.get("content-length") === "256");

res = await call("/api/videos", {}, cookie);
list = await res.json();
check("api views", list.videos[0].views === 2 && list.stats.views === 2, JSON.stringify(list.stats));

res = await call("/api/videos/action", { method: "POST", body: JSON.stringify({ key, action: "share" }), headers: { "content-type": "application/json" } }, cookie);
let data = await res.json();
check("share action", res.status === 200 && data.url === origin + "/" + key && data.sharedCount === 1, data.url);

res = await call("/api/videos/action", { method: "POST", body: JSON.stringify({ key, action: "disable" }), headers: { "content-type": "application/json" } }, cookie);
check("disable action", res.status === 200 && (await res.json()).status === "disabled");
res = await call("/" + key);
check("disabled watch 410", res.status === 410);
res = await call("/stream/" + key);
check("disabled stream 410", res.status === 410);

res = await call("/api/videos/action", { method: "POST", body: JSON.stringify({ key, action: "enable" }), headers: { "content-type": "application/json" } }, cookie);
check("enable action", res.status === 200 && (await res.json()).status === "active");
res = await call("/" + key);
check("enabled watch 200", res.status === 200);

res = await call("/api/videos/action", { method: "POST", body: JSON.stringify({ key, action: "delete" }), headers: { "content-type": "application/json" } }, cookie);
check("delete action", res.status === 200 && (await res.json()).status === "deleted");
res = await call("/" + key);
check("deleted watch 410", res.status === 410);
res = await call("/stream/" + key);
check("deleted stream 410", res.status === 410);
res = await call("/api/videos", {}, cookie);
list = await res.json();
check("deleted record kept", list.videos.length === 1 && list.videos[0].status === "deleted" && list.stats.deleted === 1 && list.videos[0].views === 3);

res = await call("/api/videos");
check("api requires auth", res.status === 401);
res = await call("/_admin/state.json");
check("state is not served", res.status === 404);

const salt = "test-salt";
const filePassword = "file-pass";
const fileHash = createHash("sha256").update(salt + filePassword).digest("hex");
await bucket.put("_admin/auth.json", JSON.stringify({ version: 1, salt, hash: fileHash, sessionSecret: "file-secret" }));
res = await call("/admin/login", { method: "POST", body: new URLSearchParams({ password: filePassword }), headers: { "content-type": "application/x-www-form-urlencoded" } });
const fileCookie = (res.headers.get("set-cookie") || "").split(";")[0];
check("auth file login", res.status === 302 && fileCookie.startsWith("recrec_admin="));
res = await call("/api/videos", {}, fileCookie);
check("auth file session", res.status === 200);
res = await call("/admin/login", { method: "POST", body: new URLSearchParams({ password: "test-pass" }), headers: { "content-type": "application/x-www-form-urlencoded" } });
check("env password ignored when auth file exists", res.status === 401);

console.log(failures === 0 ? "ALL LOCAL TESTS PASSED" : failures + " FAILURES");
process.exit(failures === 0 ? 0 : 1);