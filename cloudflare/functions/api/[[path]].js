// Pages Function: /api/<code> — per-device config store (KV) + audio upload (R2).
//   GET  /api/<code>            -> config JSON (404 when the device never synced)
//   PUT  /api/<code>            -> validate + save (rev auto-increments) -> {"ok":true,"rev":N}
//   PUT  /api/<code>/file/<name> -> store an audio file in R2 -> {"ok":true,"url":"/audio/<code>/<name>"}
//
// Bindings (Pages dashboard -> Settings -> Bindings, or wrangler.toml):
//   CONFIG_KV  KV namespace   (required)
//   AUDIO_R2   R2 bucket     (optional, enables file uploads)
import { CODE_RE, validateConfig, normalizeConfig, json, mimeFor } from "../_lib.js";

function codeFrom(params) {
  const code = ((params.path ?? []).join("/") || "").toUpperCase();
  return CODE_RE.test(code) ? code : null;
}

export async function onRequestGet(ctx) {
  const rest = ctx.params.path ?? [];
  if (rest.length !== 1) return json({ error: "use /api/<code>" }, 404);
  const code = codeFrom(ctx.params);
  if (!code) return json({ error: "bad code" }, 400);
  const raw = await ctx.env.CONFIG_KV.get(`cfg:${code}`);
  if (!raw) return json({ error: "no config for this code yet — save from the page first" }, 404);
  return new Response(raw, { headers: { "Content-Type": "application/json" } });
}

export async function onRequestPut(ctx) {
  const rest = ctx.params.path ?? [];

  // audio upload: /api/<code>/file/<name>
  if (rest.length === 3 && rest[1] === "file") {
    const code = codeFrom({ path: [rest[0]] });
    const name = rest[2];
    if (!code) return json({ error: "bad code" }, 400);
    if (!/^[\w.\- ]{1,80}$/.test(name)) return json({ error: "bad file name" }, 400);
    if (!ctx.env.AUDIO_R2) return json({ error: "R2 not bound (AUDIO_R2)" }, 501);
    const body = await ctx.request.arrayBuffer();
    if (body.byteLength > 25 * 1024 * 1024) return json({ error: "file too large (25 MB max)" }, 413);
    await ctx.env.AUDIO_R2.put(`${code}/${name}`, body, {
      httpMetadata: { contentType: mimeFor(name) },
    });
    return json({ ok: true, url: `/audio/${code}/${encodeURIComponent(name)}` });
  }

  // config save: /api/<code>
  if (rest.length !== 1) return json({ error: "use PUT /api/<code>" }, 404);
  const code = codeFrom(ctx.params);
  if (!code) return json({ error: "bad code" }, 400);

  let cfg;
  try {
    cfg = await ctx.request.json();
  } catch {
    return json({ error: "body is not JSON" }, 400);
  }
  const problems = validateConfig(cfg);
  if (problems.length) return json({ error: "invalid config", problems }, 400);

  const key = `cfg:${code}`;
  const prevRaw = await ctx.env.CONFIG_KV.get(key);
  const prevRev = prevRaw ? (JSON.parse(prevRaw).cloud?.rev ?? 0) : 0;
  const stored = normalizeConfig(cfg);
  stored.cloud.rev = prevRev + 1;
  await ctx.env.CONFIG_KV.put(key, JSON.stringify(stored));
  return json({ ok: true, rev: stored.cloud.rev });
}
