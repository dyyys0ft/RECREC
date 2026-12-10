# RECREC admin panel on Cloudflare Pages

Clean public URL for the RECREC admin panel and watch pages:

- Panel: https://recrec.pages.dev/admin
- Watch pages: https://recrec.pages.dev/<key>
- Raw stream: https://recrec.pages.dev/stream/<key>

The Pages project is named `recrec` and is independent from the account
workers.dev subdomain (which is shared with other projects).

## How it works

- `functions/[[path]].js` forwards every request to the Worker code in
  `functions/worker.js` with the Pages `env` (R2 binding `BUCKET`).
- `functions/worker.js` is a copy of `../admin-worker/worker.js`. The Worker
  folder remains the source of truth; copy it here before deploying changes.
- `wrangler.toml` declares the Pages project and the R2 binding.

## Deploy

```powershell
cd cloud\admin-pages
Copy-Item ..\admin-worker\worker.js functions\worker.js -Force
npx wrangler pages deploy public --project-name recrec --branch main --force --commit-dirty=true
```

Secrets (already set for production):

```powershell
npx wrangler pages secret put ADMIN_PASSWORD --project-name recrec
npx wrangler pages secret put SESSION_SECRET --project-name recrec
```

After adding secrets, deploy once more so the production deployment picks
them up.

## Notes

- The old `recrec-admin.isim-examenes.workers.dev` Worker still works as a
  fallback, but the app uses the Pages URL for new links.
- The Pages URL has no "isim-examenes" because it is a project domain, not the
  account-wide workers.dev subdomain.