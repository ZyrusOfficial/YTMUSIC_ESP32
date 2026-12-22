// Shared logic for the YTMUSIC_ESP32 pairing Pages Function (not a route: "_" prefix).
// The config document is the SAME config.json schema the firmware stores on flash (schema 1):
// the web page edits it, the device pulls GET /api/<code> and applies it.

export const SCHEMA = 1;

// Codes are the only separation between users. 6 chars of an unambiguous alphabet
// (the device generates them); nothing here is private by design.
export const CODE_RE = /^[A-Z0-9]{4,12}$/;

const KINDS = new Set(["stream", "youtube", "helper", "m3u"]);

export function validateConfig(cfg) {
  const problems = [];
  if (typeof cfg !== "object" || cfg === null || Array.isArray(cfg)) {
    return ["config must be a JSON object"];
  }
  const ver = cfg.schema ?? cfg.configVersion;
  if (ver !== SCHEMA) problems.push(`schema must be ${SCHEMA}, got ${JSON.stringify(ver)}`);
  const settings = cfg.settings ?? {};
  const vol = settings.volume ?? 80;
  if (typeof vol !== "number" || vol < 0 || vol > 100) problems.push("settings.volume must be 0..100");
  if (!["off", "all", "one"].includes(settings.repeat ?? "off")) {
    problems.push("settings.repeat must be off|all|one");
  }
  const resolvers = settings.resolvers;
  if (resolvers !== undefined) {
    if (!Array.isArray(resolvers) || !resolvers.every((r) => typeof r === "string" && r.startsWith("http"))) {
      problems.push("settings.resolvers must be a list of http(s) URLs");
    }
  }
  for (const side of ["library", "stations"]) {
    const folders = cfg[side];
    if (folders === undefined) continue;
    if (!Array.isArray(folders)) {
      problems.push(`${side} must be a list`);
      continue;
    }
    folders.forEach((folder, fi) => {
      if (typeof folder?.name !== "string") problems.push(`${side}[${fi}].name missing`);
      (folder?.items ?? []).forEach((item, ii) => {
        if (!KINDS.has(item?.kind)) problems.push(`${side}[${fi}].items[${ii}].kind invalid: ${item?.kind}`);
        if (typeof item?.url !== "string" || !item.url) problems.push(`${side}[${fi}].items[${ii}].url missing`);
      });
    });
  }
  return problems;
}

// The document we store: schema markers + content. Device-specific fields (wifi, bt, cloud
// identity) are allowed here — the firmware keeps its own when the page leaves them empty.
export function normalizeConfig(cfg) {
  return {
    schema: SCHEMA,
    configVersion: SCHEMA,
    settings: {
      volume: cfg.settings?.volume ?? 80,
      shuffle: !!cfg.settings?.shuffle,
      repeat: cfg.settings?.repeat ?? "off",
      resolvers: cfg.settings?.resolvers ?? ["https://pipedapi.kavin.rocks", "https://pipedapi.leptons.xyz"],
    },
    wifi: { ssid: cfg.wifi?.ssid ?? "", pass: cfg.wifi?.pass ?? "" },
    bt: { auto: cfg.bt?.auto ?? true, mac: cfg.bt?.mac ?? "", name: cfg.bt?.name ?? "" },
    library: cfg.library ?? [],
    stations: cfg.stations ?? [],
    cloud: {
      host: cfg.cloud?.host ?? "",
      code: cfg.cloud?.code ?? "",
      sync: !!cfg.cloud?.sync,
      rev: cfg.cloud?.rev ?? 0,
    },
  };
}

export function json(data, status = 200, headers = {}) {
  return new Response(JSON.stringify(data), {
    status,
    headers: { "Content-Type": "application/json", ...headers },
  });
}

export const MIME = {
  ".m4a": "audio/mp4",
  ".mp4": "audio/mp4",
  ".mp3": "audio/mpeg",
  ".aac": "audio/aac",
  ".ogg": "audio/ogg",
  ".flac": "audio/flac",
};

export function mimeFor(name) {
  const dot = name.lastIndexOf(".");
  return MIME[dot >= 0 ? name.slice(dot).toLowerCase() : ""] ?? "application/octet-stream";
}
