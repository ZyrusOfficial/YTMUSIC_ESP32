// Pages Function: /audio/<code>/<name> — serves uploaded audio from R2 to the device.
// The ESP32 fetches this URL like any stream (no Range support needed: whole-object GET).
import { json, mimeFor } from "../_lib.js";

export async function onRequestGet(ctx) {
  const [code, ...nameParts] = ctx.params.path ?? [];
  const name = nameParts.join("/");
  if (!code || !name) return json({ error: "use /audio/<code>/<name>" }, 404);
  if (!ctx.env.AUDIO_R2) return json({ error: "R2 not bound (AUDIO_R2)" }, 501);
  const obj = await ctx.env.AUDIO_R2.get(`${code}/${name}`);
  if (!obj) return json({ error: "no such audio" }, 404);
  return new Response(obj.body, {
    headers: {
      "Content-Type": obj.httpMetadata?.contentType ?? mimeFor(name),
      "Content-Length": String(obj.size),
      "Cache-Control": "public, max-age=86400",
    },
  });
}
