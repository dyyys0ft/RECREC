import worker from "./worker.js";
import { createHash } from "node:crypto";

class MockR2 {
  constructor() { this.map = new Map(); }
  async put(key, value, opts = {}) {
    let bytes;
    if (typeof value === "string") {
      bytes = new TextEncoder().encode(value);
    } else if (value instanceof Uint8Array) {
      bytes = value;
    } else if (value && typeof value.getReader === "function") {
      const chunks = [];
      const reader = value.getReader();
      for (;;) {
        const { done, value: chunk } = await reader.read();
        if (done) break;
        chunks.push(chunk);
      }
      const total = chunks.reduce((sum, chunk) => sum + chunk.length, 0);
      bytes = new Uint8Array(total);
      let offset = 0;
      for (const chunk of chunks) { bytes.set(chunk, offset); offset += chunk.length; }
    } else {
      bytes = new Uint8Array(value);
    }
    const stored = { bytes, uploaded: new Date("2026-12-10T12:00:00Z"), httpMetadata: opts.httpMetadata || {}, httpEtag: '"etag-' + key + '"' };
    this.map.set(key, stored);
    return { key, size: bytes.length, uploaded: stored.uploaded, httpMetadata: stored.httpMetadata, httpEtag: stored.httpEtag };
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
await bucket.put(key + ".meta.json", JSON.stringify({
  version: 1, width: 1920, height: 1080, fps: 60, durationMs: 12345,
  bitrate: 4500000, videoCodec: "h264", audioCodec: "aac",
  webOptimized: false, originalSize: 0,
}));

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
check("quality metadata in list", list.videos[0].width === 1920 &&
  list.videos[0].height === 1080 && list.videos[0].fps === 60 &&
  list.videos[0].durationMs === 12345 && list.videos[0].bitrate === 4500000 &&
  list.videos[0].videoCodec === "h264" && list.videos[0].audioCodec === "aac",
  JSON.stringify(list.videos[0]));

res = await call("/admin", {}, cookie);
const adminHtml = await res.text();
check("admin has swipe cut selector", adminHtml.includes('id="cutBar"') &&
  adminHtml.includes('id="cutInThumb"') && adminHtml.includes("qualityText"));
check("admin has preview and manual upload", adminHtml.includes('id="previewModal"') &&
  adminHtml.includes("function openPreview") && adminHtml.includes('id="uploadModal"'));
check("admin has a duration column", adminHtml.includes("<th>Duration</th>") &&
  adminHtml.includes("durationTd") && adminHtml.includes("v.durationMs > 0"));
check("admin has screenshot label and viewer", adminHtml.includes("shotLabel") &&
  adminHtml.includes('id="shotViewer"') && adminHtml.includes("openShotViewer"));

res = await call("/" + key);
let html = await res.text();
check("watch page", res.status === 200 && html.includes("<video") && html.includes("recrec") && html.includes("Transcripción") && html.includes("My Demo Title"), res.status + " " + html.length);
check("watch quality line", html.includes("1920×1080") && html.includes("60 fps") &&
  html.includes("4.50 Mbps") && html.includes("H.264/AAC"), html.match(/1920[^<]*/)?.[0] || "missing");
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
check("delete removes metadata sidecar", !bucket.map.has(key + ".meta.json"));
res = await call("/" + key);
check("deleted watch 410", res.status === 410);
res = await call("/stream/" + key);
check("deleted stream 410", res.status === 410);
res = await call("/api/videos", {}, cookie);
list = await res.json();
check("deleted record kept", list.videos.length === 1 && list.videos[0].status === "deleted" && list.stats.deleted === 1 && list.videos[0].views === 3);

res = await call("/api/clips?title=Demo%20Clip&source=" + encodeURIComponent(key) +
  "&width=1280&height=720&durationMs=5000&fps=30&vcodec=h264&acodec=aac", {
  method: "POST", headers: { "content-type": "video/mp4", "origin": origin,
    "content-length": "1024" }, body: new Uint8Array(1024)
}, cookie);
const clip = await res.json();
check("clip upload", res.status === 200 && clip.ok && clip.key.includes("-clip-"), JSON.stringify(clip));
res = await call("/api/videos", {}, cookie);
list = await res.json();
const clipRecord = list.videos.find(v => v.key === clip.key);
check("clip quality metadata", !!clipRecord && clipRecord.width === 1280 &&
  clipRecord.height === 720 && clipRecord.durationMs === 5000 &&
  clipRecord.fps === 30 && Math.round(clipRecord.bitrate) === 1638 &&
  clipRecord.videoCodec === "h264" && clipRecord.audioCodec === "aac",
  JSON.stringify(clipRecord));

res = await call("/api/uploads?title=Manual%20Test&quality=720p" +
  "&width=1280&height=720&durationMs=4000&fps=30&vcodec=h264&acodec=aac", {
  method: "POST", headers: { "content-type": "video/mp4", "origin": origin,
    "content-length": "2048" }, body: new Uint8Array(2048)
}, cookie);
const manual = await res.json();
check("manual upload", res.status === 200 && manual.ok &&
  manual.key.includes("-upload-") && manual.quality === "720p",
  JSON.stringify(manual));
res = await call("/api/videos", {}, cookie);
list = await res.json();
const manualRecord = list.videos.find(v => v.key === manual.key);
check("manual upload metadata", !!manualRecord && manualRecord.manual === true &&
  manualRecord.clip === false && manualRecord.quality === "720p" &&
  manualRecord.width === 1280 && manualRecord.height === 720 &&
  manualRecord.durationMs === 4000 && manualRecord.fps === 30 &&
  Math.round(manualRecord.bitrate) === 4096,
  JSON.stringify(manualRecord));
res = await call("/" + manual.key);
const manualHtml = await res.text();
check("manual watch page", res.status === 200 &&
  manualHtml.includes('data-manual="1"') && manualHtml.includes("1280×720"),
  res.status + " " + manualHtml.length);
res = await call("/api/videos/action", { method: "POST",
  body: JSON.stringify({ key: manual.key, action: "delete" }),
  headers: { "content-type": "application/json" } }, cookie);
check("manual upload delete", res.status === 200 &&
  (await res.json()).status === "deleted" && !bucket.map.has(manual.key));

const transcriptKey = "recrec/2026/12/11/Transcript-Demo.mp4";
await bucket.put(transcriptKey, new Uint8Array(128), { httpMetadata: { contentType: "video/mp4" } });
await bucket.put(transcriptKey + ".json", JSON.stringify({ words: [{ text: "hola", startMs: 0 }] }));
await bucket.put(transcriptKey + ".transcription.json", JSON.stringify({ status: "failed", error: "stale failure" }));
res = await call("/api/videos", {}, cookie);
list = await res.json();
const transcriptRecord = list.videos.find(v => v.key === transcriptKey);
check("transcript detected", !!transcriptRecord && transcriptRecord.hasTranscript === true &&
  transcriptRecord.transcriptStatus === "ok" && list.stats.transcribed >= 1,
  JSON.stringify(transcriptRecord));
await bucket.delete(transcriptKey + ".json");
res = await call("/api/videos", {}, cookie);
list = await res.json();
const failedRecord = list.videos.find(v => v.key === transcriptKey);
check("transcription failure reason", !!failedRecord && failedRecord.hasTranscript === false &&
  failedRecord.transcriptStatus === "failed" &&
  failedRecord.transcriptError === "stale failure", JSON.stringify(failedRecord));

await bucket.put(transcriptKey + ".screenshots/screenshot-001.png", new Uint8Array([137, 80, 78, 71]), { httpMetadata: { contentType: "image/png" } });
res = await call("/api/videos", {}, cookie);
list = await res.json();
const shotRecord = list.videos.find(v => v.key === transcriptKey);
check("screenshot count in list", !!shotRecord && shotRecord.screenshotCount === 1 &&
  shotRecord.hasScreenshots === true, JSON.stringify(shotRecord));
res = await call("/api/screenshots?key=" + encodeURIComponent(transcriptKey), {}, cookie);
const shots = await res.json();
check("screenshot list", res.status === 200 && shots.screenshots.length === 1 &&
  shots.screenshots[0].name === "screenshot-001.png", JSON.stringify(shots));
res = await call(new URL(shots.screenshots[0].url).pathname, {}, cookie);
check("screenshot served with auth", res.status === 200 &&
  res.headers.get("content-type") === "image/png" && res.headers.get("content-length") === "4");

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