# RECREC admin panel (Cloudflare Worker)

Web panel for the videos stored in the R2 bucket: upload date, size, whether a
link was shared, disabled videos and deleted videos. It also serves the video
links through the Worker, so **Disable** and **Delete** really block the link
(410) instead of only changing a label.

- `/admin` - password-protected panel.
- `/<key>` - public video delivery (only for active videos).
- State is stored in `_admin/state.json` inside the same bucket (small JSON
  with status and share counters; no secrets).

## Deploy from the Cloudflare dashboard

1. Cloudflare dashboard -> **Workers & Pages** -> **Create** -> **Worker**.
2. Name it `recrec-admin`, deploy the placeholder, then **Edit code**.
3. Replace the code with the contents of `worker.js` and **Deploy**.
4. **Settings -> Bindings -> Add -> R2 bucket**:
   - Variable name: `BUCKET`
   - Bucket: `recrec`
5. **Settings -> Variables and Secrets** add two **secrets**:
   - `ADMIN_PASSWORD`: the password you will type in the panel.
   - `SESSION_SECRET`: a long random string (for example 40+ letters/numbers).
6. Open `https://recrec-admin.<your-subdomain>.workers.dev/admin` and log in.

## Deploy with wrangler

```powershell
cd cloud\admin-worker
npx wrangler login
npx wrangler secret put ADMIN_PASSWORD
npx wrangler secret put SESSION_SECRET
npx wrangler deploy
```

The bucket binding comes from `wrangler.toml`.

## Point RECREC at the Worker

In RECREC: **CLOUD -> Configure connection... -> Public URL** = the Worker URL
(for example `https://recrec-admin.your-name.workers.dev`, without a trailing
slash). New recordings will then generate Worker links that the panel can
disable or delete. The app still uploads directly to R2 with the S3 API.

For the panel to be the only way to reach the videos, also disable the
**R2.dev public access** of the bucket (R2 -> bucket -> Settings -> Public
access). Old r2.dev links stop working; Worker links keep working. The panel
generates Worker links for old objects too.

## What the panel does

- **All / Active / Shared / Disabled / Deleted** tabs, search, storage counter.
- **Share** copies the Worker link and increments the share counter/date.
- **Copy link** copies without changing the counter.
- **Disable** makes the link return 410 until re-enabled; the file stays in R2.
- **Delete** removes the file from R2 and keeps a row in the panel with the
  original date/size and status "deleted" (the link stops working).
- Links are served with Range support, so browsers can seek/stream the MP4.

## Security notes

- The panel is protected by `ADMIN_PASSWORD`; the session cookie is signed with
  `SESSION_SECRET`, HttpOnly, Secure, SameSite=Strict.
- Do not reuse your Cloudflare API token or R2 secret as the admin password.
- If the bucket still has public access enabled, the `_admin/state.json`
  object is readable if someone guesses its key; it contains only video keys,
  sizes and share counters. Disable public access when you switch to the
  Worker as described above.