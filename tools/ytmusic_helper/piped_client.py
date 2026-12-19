"""Piped/Invidious resolution, mirroring firmware/ytmusic_player/piped.h.

Pure stdlib. Network only when called; tests run it against a localhost mock.
"""
import json
import re
import urllib.error
import urllib.parse
import urllib.request
from dataclasses import dataclass, field


@dataclass
class Track:
    videoId: str
    title: str
    uploader: str = ""
    durationSec: int = 0


@dataclass
class AudioPick:
    url: str
    title: str = ""
    durationSec: int = 0
    bitrateKbps: int = 0
    m4a: bool = False


def get(url: str, timeout: float = 15) -> str:
    req = urllib.request.Request(url, headers={"User-Agent": "ytmusic-esp32-helper/1.0"})
    with urllib.request.urlopen(req, timeout=timeout) as r:
        return r.read().decode("utf-8", "replace")


def probe(base: str, timeout: float = 5) -> bool:
    try:
        get(base + "/healthcheck", timeout)
        return True
    except Exception:
        return False


def yt_link_kind(url: str):
    """-> (kind, id) with kind in PLAYLIST|VIDEO|CHANNEL|MIX, or (None, None)."""
    m = re.search(r"[?&]list=([\w-]+)", url)
    if m:
        return "PLAYLIST", m.group(1)
    m = re.search(r"(?:v=|youtu\.be/|shorts/|/watch\?v=)([\w-]{11})", url)
    if m:
        return "VIDEO", m.group(1)
    m = re.search(r"/channel/(UC[\w-]{22})", url)
    if m:
        return "CHANNEL", m.group(1)
    m = re.search(r"[?&]list=RD([\w-]+)", url)
    if m:
        return "MIX", "RD" + m.group(1)
    return None, None


def _tracks_from(data: dict) -> (list, str):
    tracks = []
    streams = data.get("relatedStreams") or data.get("videos") or []
    for s in streams:
        u = s.get("url") or ""
        vid = ""
        m = re.search(r"[?&]v=([\w-]{11})", u)
        if m:
            vid = m.group(1)
        if not vid:
            continue
        tracks.append(Track(vid, s.get("title", "(untitled)"), s.get("uploader", ""),
                            int(s.get("duration") or 0)))
    return tracks, data.get("name") or data.get("title") or ""


def resolve(url: str, resolvers: list, timeout: float = 15):
    """-> (tracks, title, error). Tries each resolver, then Invidious-style fallbacks."""
    kind, ident = yt_link_kind(url)
    if not kind:
        return [], "", f"not a recognized YouTube link: {url}"
    last_err = None
    for base in resolvers:
        base = base.rstrip("/")
        try:
            if kind in ("PLAYLIST", "MIX"):
                body = get(f"{base}/playlists/{urllib.parse.quote(ident)}", timeout)
            elif kind == "CHANNEL":
                body = get(f"{base}/channel/{urllib.parse.quote(ident)}", timeout)
            else:
                body = get(f"{base}/streams/{urllib.parse.quote(ident)}", timeout)
            tracks, title = _tracks_from(json.loads(body))
            if tracks:
                return tracks, title, None
            last_err = "no tracks in response"
        except (urllib.error.URLError, TimeoutError, json.JSONDecodeError, OSError) as e:
            last_err = str(e)
    return [], "", last_err or "all resolvers failed"


def pick_audio(stream_json: dict) -> AudioPick:
    """Same rules as firmware pipedParseStream: best audio-only stream, m4a preferred."""
    best = None
    for s in stream_json.get("audioStreams", []):
        if s.get("videoOnly"):
            continue
        mime = s.get("mimeType", "")
        br = int(s.get("bitrate") or 0)
        if br >= 1000:
            br //= 1000  # bits/s -> kbps
        cand = AudioPick(s.get("url", ""), stream_json.get("title", ""),
                         int(stream_json.get("duration") or 0), br, mime.startswith("audio/mp4"))
        if best is None or (cand.m4a, cand.bitrateKbps) > (best.m4a, best.bitrateKbps):
            best = cand
    return best
