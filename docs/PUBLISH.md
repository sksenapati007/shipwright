# Publishing Harbor and the Dock (GitHub Pages)

The project uses two repositories:

| Repository | Visibility | Content |
| --- | --- | --- |
| `sksenapati007/shipwright` | Private | Everything: firmware, tools, Drydock, Harbor, Dock, docs |
| `sksenapati007/shipwright-harbor` | Public | Harbor, the Dock, `docs/protocol/`, `docs/guides/`, licence files. GitHub Pages publishes it. |

| What | URL |
| --- | --- |
| Harbor (the PWA) | `https://sksenapati007.github.io/shipwright-harbor/` |
| Dock catalogue (firmware default) | `https://sksenapati007.github.io/shipwright-harbor/dock/catalog.json` |
| Ships | `https://sksenapati007.github.io/shipwright-harbor/dock/ships/<name>.lua` |

The firmware default (`SHIPWRIGHT_DOCK_URL` in `firmware/src/net/dock_client.h`), Harbor (`harbor/src/lib/config.ts`) and
`dock/build_catalog.py` (`DEFAULT_BASE`) all use that Dock address. The settings key `dock_url` still overrides it on the device.

Harbor is built with Vite `base: './'` (relative asset paths, service worker scope `./`), so it works under the
`/shipwright-harbor/` path without a rebuild per host. Nothing here needs a secret or a token.

## Publish

Make all changes in the private repository. Then copy them to the public one:

```
source .venv/bin/activate
python3 dock/build_catalog.py         # when a ship changed: regenerates dock/catalog.json (sizes, sha256, lint)
scripts/check.sh dock && scripts/check.sh harbor
git commit ...                        # in the private repository
scripts/publish_harbor.sh --push      # copies into ../shipwright-harbor, commits, pushes to main
```

The push starts `.github/workflows/pages.yml` in the public repository. It builds Harbor (`npm ci`, `npm run build`),
copies `harbor/dist/` to the site root and the Dock (`catalog.json`, `ships/`, `art/`) to `site/dock/`, and deploys
it with the official Pages actions.

One-time setup (done once): in the public repository, **Settings**, **Pages**, **Build and deployment**, Source:
**GitHub Actions**.

Ship files are never changed after publishing without a version bump: devices verify the sha256 in the catalogue.
`python3 dock/build_catalog.py --check` fails when the committed catalogue is stale; run it before publishing.

## Checks after publishing

- Open Harbor's address, reload once online, then go offline: it should still open (service worker).
- `curl -sI https://sksenapati007.github.io/shipwright-harbor/dock/catalog.json` returns 200 and
  `access-control-allow-origin: *` (Pages sends it; Harbor reads the catalogue cross-origin).
- Harbor, Ships, Dock lists the ships.
- Google sign-in needs the Pages origin registered: see `docs/guides/GOOGLE-CLIENT-ID.md`.
