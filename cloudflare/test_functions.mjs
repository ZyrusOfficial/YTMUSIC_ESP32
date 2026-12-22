// Tests for the Cloudflare Pages Functions (no Cloudflare needed): mock KV/R2 bindings and
// drive the real handlers with standard Requests. Run: node --test cloudflare/test_functions.mjs
import { test } from "node:test";
import assert from "node:assert/strict";

import { onRequestGet, onRequestPut } from "./functions/api/[[path]].js";
import { onRequestGet as audioGet } from "./functions/audio/[[path]].js";
import { validateConfig, normalizeConfig, mimeFor } from "./functions/_lib.js";

function mockEnv({ withR2 = true } = {}) {
  const kv = new Map();
  const r2 = new Map();
  return {
    env: {
      CONFIG_KV: {
        get: async (k) => (kv.has(k) ? kv.get(k) : null),
        put: async (k, v) => {
          kv.set(k, v);
        },
      },
      AUDIO_R2: withR2
        ? {
            put: async (k, v, opts) => r2.set(k, { v, opts }),
            get: async (k) =>
              r2.has(k)
                ? {
                    body: r2.get(k).v,
                    size: r2.get(k).v.byteLength ?? r2.get(k).v.length,
                    httpMetadata: r2.get(k).opts?.httpMetadata,
                  }
                : null,
          }
        : undefined,
    },
    kv,
    r2,
  };
}

function ctxFor(env, method, url, { body, params, headers } = {}) {
  // Pages passes [[path]] as decoded segments after the route's first folder (api/ or audio/)
  const segments = new URL(url).pathname.split("/").filter(Boolean).slice(1).map(decodeURIComponent);
  return {
    env: env.env ?? env,
    params: { path: params ?? segments },
    request: new Request(url, {
      method,
      body:
        body === undefined
          ? undefined
          : typeof body === "string" || body instanceof ArrayBuffer || ArrayBuffer.isView(body)
            ? body
            : JSON.stringify(body),
      headers,
    }),
  };
}

const GOOD = {
  schema: 1,
  settings: { volume: 80, shuffle: false, repeat: "off", resolvers: ["https://pipedapi.kavin.rocks"] },
  library: [{ name: "My Mix", items: [{ name: "Mix", kind: "youtube", url: "https://youtube.com/playlist?list=PLx", enabled: true }] }],
  stations: [{ name: "Radio", items: [{ name: "Groove", kind: "stream", url: "https://ice.example/g.mp3", enabled: true }] }],
};

test("validateConfig: good config passes", () => {
  assert.deepEqual(validateConfig(GOOD), []);
});

test("validateConfig: bad volume/kind/url reported", () => {
  const bad = structuredClone(GOOD);
  bad.settings.volume = 900;
  bad.stations[0].items[0].kind = "torrent";
  bad.stations[0].items[0].url = "";
  const problems = validateConfig(bad);
  assert.equal(problems.length, 3);
});

test("normalizeConfig fills defaults and both schema markers", () => {
  const n = normalizeConfig({});
  assert.equal(n.schema, 1);
  assert.equal(n.configVersion, 1);
  assert.equal(n.settings.volume, 80);
  assert.equal(n.cloud.rev, 0);
});

test("GET before save = 404, after PUT = same config, rev increments", async () => {
  const env = mockEnv();
  let r = await onRequestGet(ctxFor(env, "GET", "https://x.test/api/AB12CD"));
  assert.equal(r.status, 404);

  r = await onRequestPut(ctxFor(env, "PUT", "https://x.test/api/AB12CD", { body: GOOD }));
  assert.equal(r.status, 200);
  assert.deepEqual(await r.json(), { ok: true, rev: 1 });

  r = await onRequestGet(ctxFor(env, "GET", "https://x.test/api/AB12CD"));
  assert.equal(r.status, 200);
  const cfg = await r.json();
  assert.equal(cfg.library[0].items[0].url, GOOD.library[0].items[0].url);
  assert.equal(cfg.cloud.rev, 1);

  // second save bumps to 2 (device applies it because its rev differs)
  r = await onRequestPut(ctxFor(env, "PUT", "https://x.test/api/AB12CD", { body: GOOD }));
  assert.equal((await r.json()).rev, 2);
});

test("codes are case-normalized and validated", async () => {
  const env = mockEnv();
  const r = await onRequestPut(ctxFor(env, "PUT", "https://x.test/api/ab12cd", { body: GOOD }));
  assert.equal(r.status, 200);
  assert.ok(env.kv.has("cfg:AB12CD"));

  const bad = await onRequestPut(ctxFor(env, "PUT", "https://x.test/api/hi there", { body: GOOD }));
  assert.equal(bad.status, 400);
});

test("PUT invalid config = 400 with problems list", async () => {
  const env = mockEnv();
  // {schema:1} alone is valid (everything defaults)
  const r = await onRequestPut(ctxFor(env, "PUT", "https://x.test/api/AB12CD", { body: { schema: 1 } }));
  assert.equal(r.status, 200);
  // a truly bad one is rejected with a problems list
  const r2 = await onRequestPut(
    ctxFor(env, "PUT", "https://x.test/api/AB12CD", { body: { schema: 2, settings: { volume: -5 } } }),
  );
  assert.equal(r2.status, 400);
  assert.ok((await r2.json()).problems.length >= 2);
});

test("audio upload then download through /audio/<code>/<name>", async () => {
  const env = mockEnv();
  const bytes = new Uint8Array([0, 1, 2, 3]).buffer;
  let r = await onRequestPut(
    ctxFor(env, "PUT", "https://x.test/api/AB12CD/file/tune one.m4a", {
      body: bytes,
      headers: { "Content-Type": "audio/mp4" },
    }),
  );
  assert.equal(r.status, 200);
  assert.equal((await r.json()).url, "/audio/AB12CD/tune%20one.m4a");

  r = await audioGet(ctxFor(env, "GET", "https://x.test/audio/AB12CD/tune%20one.m4a", {
    params: ["AB12CD", "tune one.m4a"],
  }));
  assert.equal(r.status, 200);
  assert.equal(r.headers.get("Content-Type"), "audio/mp4");
  const got = new Uint8Array(await r.arrayBuffer());
  assert.deepEqual([...got], [0, 1, 2, 3]);

  // unknown file 404s
  r = await audioGet(ctxFor(env, "GET", "https://x.test/audio/AB12CD/nope.mp3", { params: ["AB12CD", "nope.mp3"] }));
  assert.equal(r.status, 404);
});

test("upload without R2 binding = 501", async () => {
  const env = mockEnv({ withR2: false });
  const r = await onRequestPut(
    ctxFor(env, "PUT", "https://x.test/api/AB12CD/file/x.mp3", { body: new ArrayBuffer(2) }),
  );
  assert.equal(r.status, 501);
});

test("mimeFor maps the audio extensions the firmware sniffs", () => {
  assert.equal(mimeFor("a.m4a"), "audio/mp4");
  assert.equal(mimeFor("a.mp3"), "audio/mpeg");
  assert.equal(mimeFor("a.bin"), "application/octet-stream");
});
