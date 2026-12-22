#!/usr/bin/env python3
"""YTMUSIC_ESP32 helper: everything easier on a computer than on the device.

  ythelp.py resolve <url>       resolve a YouTube playlist/video/channel to tracks (Piped API)
  ythelp.py serve --port 8000   serve /config.json + /stream/<key> for the firmware's "helper" items
  ythelp.py check               sanity checks (config schema, network to resolvers)
  ythelp.py config show|write   inspect / validate config.json (same schema as the firmware)

The firmware never needs this tool — it is an optional convenience. Resolution uses the same
Piped-compatible API the firmware uses (see firmware/ytmusic_player/piped.h), so results match.
"""
import argparse
import json
import pathlib
import sys

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import piped_client  # noqa: E402
import localserve  # noqa: E402

SCHEMA = 1
DEFAULT_RESOLVERS = ["https://pipedapi.kavin.rocks", "https://pipedapi.leptons.xyz"]


def load_config(path: str) -> dict:
    with open(path, "r", encoding="utf-8") as f:
        return json.load(f)


def check_config(cfg: dict) -> list:
    """Validate a config.json against schema 1. Returns a list of problems (empty = ok)."""
    problems = []
    if not isinstance(cfg, dict):
        return ["config is not a JSON object"]
    ver = cfg.get("configVersion", cfg.get("schema"))
    if ver != SCHEMA:
        problems.append(f"configVersion should be {SCHEMA}, got {ver!r}")
    settings = cfg.get("settings", {})
    vol = settings.get("volume", 80)
    if not (0 <= vol <= 100):
        problems.append(f"volume must be 0..100, got {vol}")
    if settings.get("repeat", "off") not in ("off", "all", "one"):
        problems.append(f"repeat must be off|all|one, got {settings.get('repeat')!r}")
    resolvers = settings.get("resolvers", [])
    if not resolvers or not all(isinstance(r, str) and r.startswith("http") for r in resolvers):
        problems.append("settings.resolvers must be a non-empty list of http(s) URLs")
    for side in ("library", "stations"):
        folders = cfg.get(side, [])
        if not isinstance(folders, list):
            problems.append(f"{side} must be a list")
            continue
        for fi, folder in enumerate(folders):
            if not isinstance(folder.get("name"), str):
                problems.append(f"{side}[{fi}].name missing")
            for ii, item in enumerate(folder.get("items", [])):
                kind = item.get("kind")
                if kind not in ("stream", "youtube", "helper", "m3u"):
                    problems.append(f"{side}[{fi}].items[{ii}].kind invalid: {kind!r}")
                if not isinstance(item.get("url"), str) or not item["url"]:
                    problems.append(f"{side}[{fi}].items[{ii}].url missing")
    return problems


def cmd_resolve(args) -> int:
    resolvers = args.resolver or DEFAULT_RESOLVERS
    tracks, title, err = piped_client.resolve(args.url, resolvers, timeout=args.timeout)
    if err:
        print(f"error: {err}", file=sys.stderr)
        return 1
    print(f"# {title}  ({len(tracks)} tracks)")
    if args.json:
        json.dump([t.__dict__ for t in tracks], sys.stdout, indent=1)
        print()
    else:
        for i, t in enumerate(tracks):
            dur = f"{t.durationSec // 60}:{t.durationSec % 60:02d}" if t.durationSec else "live?"
            print(f"{i + 1:3d}. {t.title}  [{t.uploader}] {dur}  {t.videoId}")
    return 0


def cmd_serve(args) -> int:
    return localserve.serve(args.port, args.config, args.library)


def cmd_check(args) -> int:
    problems = []
    if args.config:
        try:
            problems += check_config(load_config(args.config))
        except FileNotFoundError:
            problems.append(f"{args.config}: not found")
        except json.JSONDecodeError as e:
            problems.append(f"{args.config}: invalid JSON ({e})")
    if problems:
        print("CONFIG PROBLEMS:")
        for p in problems:
            print(" -", p)
    else:
        print("config: ok" if args.config else "config: (none given)")
    print("probing resolvers (network)...")
    for r in DEFAULT_RESOLVERS:
        alive = piped_client.probe(r, timeout=5)
        print(f"  {r}: {'ok' if alive else 'unreachable'}")
    print("note: network probes failing here is normal offline; the device self-test checks this live.")
    return 1 if problems else 0


def cmd_config(args) -> int:
    if args.action == "show":
        cfg = load_config(args.config)
        json.dump(cfg, sys.stdout, indent=1)
        print()
    else:  # write
        problems = check_config(load_config(args.config))
        if problems:
            print("refusing: config has problems:")
            for p in problems:
                print(" -", p)
            return 1
        print("config ok — copy it to the device's LittleFS as /config.json (or use: ythelp.py serve)")
        return 0


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    sub = ap.add_subparsers(dest="cmd", required=True)

    p = sub.add_parser("resolve", help="resolve a YouTube link to track ids")
    p.add_argument("url", help="playlist / video / channel / mix link")
    p.add_argument("--resolver", action="append", help="Piped API base URL (repeatable)")
    p.add_argument("--json", action="store_true")
    p.add_argument("--timeout", type=float, default=15)
    p.set_defaults(fn=cmd_resolve)

    p = sub.add_parser("serve", help="local helper server for the firmware")
    p.add_argument("--port", type=int, default=8000)
    p.add_argument("--config", default="config.json", help="config.json to serve at /config.json")
    p.add_argument("--library", default=".", help="directory of m4a/mp3 files to serve at /stream/<name>")
    p.set_defaults(fn=cmd_serve)

    p = sub.add_parser("check", help="validate config + probe resolvers")
    p.add_argument("--config", default=None)
    p.set_defaults(fn=cmd_check)

    p = sub.add_parser("config", help="show or validate a config.json")
    p.add_argument("action", choices=["show", "write"])
    p.add_argument("config", help="path to config.json")
    p.set_defaults(fn=cmd_config)

    args = ap.parse_args()
    return args.fn(args)


if __name__ == "__main__":
    sys.exit(main())
