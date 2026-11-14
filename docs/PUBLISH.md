# Publishing Harbor and the Dock (GitHub Pages)

Both are static files. They are published from the repository `sksenapati007/shipwright` to GitHub Pages:

| What | URL |
| --- | --- |
| Harbor (the PWA) | `https://sksenapati007.github.io/shipwright/` |
| Dock catalogue (firmware default) | `https://sksenapati007.github.io/shipwright/dock/catalog.json` |
| Ships | `https://sksenapati007.github.io/shipwright/dock/ships/<name>.lua` |

The firmware default (`SHIPWRIGHT_DOCK_URL` in `firmware/src/net/dock_client.h`), Harbor (`harbor/src/lib/config.ts`) and
`dock/build_catalog.py` (`DEFAULT_BASE`) all use that Dock address. The settings key `dock_url` still overrides it on the device.

Harbor is built with Vite `base: './'` (relative asset paths, service worker scope `./`), so it works under the `/shipwright/`
path without a rebuild per host. Nothing here needs a secret or a token.

## One-time setup

1. Push the repository to GitHub as `sksenapati007/shipwright`.
2. Repository **Settings**, **Pages**, **Build and deployment**, Source: **GitHub Actions**.
3. Push to `main`: `.github/workflows/pages.yml` runs.

## What the workflow does

On every push to `main` that touches `harbor/`, `dock/` or the workflow, and on manual **Run workflow**:

1. `npm ci` and `npm run build` in `harbor/` (release build, no FakeDevice).
2. Copies `harbor/dist/` to the site root and `dock/` (`catalog.json`, `ships/`, `art/` if present) to `site/dock/`.
3. Uploads `site/` and deploys it with the official Pages actions.

## Updating the Dock

```
source .venv/bin/activate
python3 dock/build_catalog.py        # regenerates dock/catalog.json (sizes, sha256, lint) and validates the schema
git add dock && git commit -m "Dock: update" && git push
```

`python3 dock/build_catalog.py --check` fails when the committed catalogue is stale; run it before pushing.
Ship files are never changed after publishing without a version bump: devices verify the sha256 in the catalogue.

## Manual alternative (a gh-pages branch, no Actions)

```
npm --prefix harbor ci && npm --prefix harbor run build
rm -rf /tmp/site && mkdir -p /tmp/site/dock
cp -R harbor/dist/. /tmp/site/ && cp -R dock/catalog.json dock/ships /tmp/site/dock/
touch /tmp/site/.nojekyll
cd /tmp/site && git init -q -b gh-pages && git add -A && git commit -qm "Publish" \
  && git remote add origin git@github.com:sksenapati007/shipwright.git && git push -f origin gh-pages
```

Then set Pages Source to the `gh-pages` branch. (The force push replaces only that branch.)

## Checks after publishing

- Open Harbor's address, reload once online, then go offline: it should still open (service worker).
- `curl -sI https://sksenapati007.github.io/shipwright/dock/catalog.json` returns 200 and `access-control-allow-origin: *` (Pages sends it; Harbor reads the catalogue cross-origin).
- Harbor, Ships, Dock lists the six ships.
- Google sign-in needs the Pages origin registered: see `docs/guides/GOOGLE-CLIENT-ID.md`.
