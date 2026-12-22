# Cloudflare pairing site + API

This folder is a complete [Cloudflare Pages](https://pages.cloudflare.com/) project that gives
every device its own editable music list — no YouTube account, no USB, no typing on the device.

```
site/index.html        the dashboard you open in a browser (phone or PC)
functions/api/         Pages Function: config store per pairing code (KV), audio upload (R2)
functions/audio/       Pages Function: serves uploaded audio to the device
functions/_lib.js      shared validation/normalization (tested: test_functions.mjs)
```

**How the pieces talk:**

```
device PAIR screen:  PAIR: AB12CD   https://ytmusic.pages.dev
browser:             https://ytmusic.pages.dev/?code=AB12CD   <- you edit the list here
device sync:         GET  https://ytmusic.pages.dev/api/AB12CD        -> config.json
save from page:      PUT  https://ytmusic.pages.dev/api/AB12CD        -> rev +1
upload audio:        PUT  /api/AB12CD/file/song.mp3 -> stored in R2
device plays it:     GET  /audio/AB12CD/song.mp3     <- like any stream URL
```

The document is the **same `config.json` schema 1** the firmware stores on flash — the page edits
it, the device applies it (and keeps its own WiFi/BT pairing when the page leaves those empty).
Separation between users is just the code: nothing is private by design.

## Deploy (free tier, ~5 minutes)

1. Create a KV namespace in the Cloudflare dashboard (**Storage & databases → Workers KV**) —
   call it `ytmusic-config`. Optionally an R2 bucket `ytmusic-audio` (only for file uploads).
2. Put your namespace id into `cloudflare/wrangler.toml` (`[[kv_namespaces]] id = ...`). The
   binding name must stay `CONFIG_KV`. *(The dashboard's "Add" button under Settings → Bindings
   is disabled because wrangler.toml manages bindings for this project — that's expected.)*
3. Deploy: **Workers & Pages → Create → Continue to Pages → Connect to Git** → this repo →
   root directory `cloudflare`, build command empty, build output directory `site`. Or with CLI:
   `npx wrangler pages project create ytmusic-esp32 --production-branch main && npx wrangler pages deploy site`.
4. Open the printed `https://ytmusic-esp32.pages.dev` URL — that's your site.
5. On the device: set `CLOUD_HOST` in `firmware/ytmusic_player/config.h` to that URL (or set
   `cloud.host` in the device's config.json), reflash. The **PAIR** screen shows the code.

First visit: open `https://<your-site>/?code=<the code on the PAIR screen>`, add folders/links,
press **Save to device**. The device syncs on next boot or immediately via **PAIR → OK**.

## API (for the curious)

| Route | Method | Meaning |
|---|---|---|
| `/api/<code>` | GET | the device's config JSON (404 until first save) |
| `/api/<code>` | PUT | validate + save; `cloud.rev` increments; returns `{"ok":true,"rev":N}` |
| `/api/<code>/file/<name>` | PUT | upload audio (R2), max 25 MB |
| `/audio/<code>/<name>` | GET | serve uploaded audio to the device |

## Tests

```bash
node --test cloudflare/test_functions.mjs   # 9 checks against the real handlers (mock KV/R2)
python3 tests/verify.py                      # runs these along with the firmware suites
```
