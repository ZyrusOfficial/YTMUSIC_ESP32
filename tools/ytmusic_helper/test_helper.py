"""Helper tests: pure Python, localhost only (mock Piped server + helper HTTP server)."""
import json
import pathlib
import sys
import threading

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))

import piped_client
import localserve
import ythelp


# ---------- piped parsing / link handling (no network) ----------
def test_yt_link_kind():
    assert piped_client.yt_link_kind("https://youtube.com/playlist?list=PLabc") == ("PLAYLIST", "PLabc")
    assert piped_client.yt_link_kind("https://youtu.be/dQw4w9WgXcQ") == ("VIDEO", "dQw4w9WgXcQ")
    assert piped_client.yt_link_kind("https://youtube.com/channel/UCxxxxxxxxxxxxxxxxxxxxxx") == (
        "CHANNEL", "UCxxxxxxxxxxxxxxxxxxxxxx")
    assert piped_client.yt_link_kind("https://example.com/nope") == (None, None)


def test_pick_audio_prefers_m4a():
    stream = {
        "title": "Song",
        "audioStreams": [
            {"url": "http://x/v.webm", "mimeType": "audio/webm", "bitrate": 320000, "videoOnly": False},
            {"url": "http://x/v.m4a", "mimeType": "audio/mp4", "bitrate": 128000, "videoOnly": False},
            {"url": "http://x/vid.m4a", "mimeType": "audio/mp4", "bitrate": 256000, "videoOnly": True},
        ],
    }
    pick = piped_client.pick_audio(stream)
    assert pick.url == "http://x/v.m4a"
    assert pick.m4a and pick.bitrateKbps == 128


# ---------- config schema validation ----------
GOOD_CONFIG = {
    "configVersion": 1,
    "settings": {"volume": 80, "shuffle": False, "repeat": "off",
                 "resolvers": ["https://pipedapi.kavin.rocks", "https://pipedapi.leptons.xyz"]},
    "wifi": {"ssid": "", "pass": ""},
    "bt": {"auto": True, "mac": "", "name": "YTMUSIC-ESP32"},
    "library": [{"name": "My Mix", "items": [
        {"name": "Mix", "kind": "youtube", "url": "https://youtube.com/playlist?list=PLx", "enabled": True}]}],
    "stations": [{"name": "Radio", "items": [
        {"name": "Groove", "kind": "stream", "url": "https://ice.example/g.mp3", "enabled": True}]}],
}


def test_check_config_ok():
    assert ythelp.check_config(GOOD_CONFIG) == []


def test_check_config_bad():
    bad = json.loads(json.dumps(GOOD_CONFIG))
    bad["settings"]["volume"] = 200
    bad["stations"][0]["items"][0]["kind"] = "torrent"
    problems = ythelp.check_config(bad)
    assert any("volume" in p for p in problems)
    assert any("kind" in p for p in problems)


# ---------- resolve against a localhost mock Piped ----------
def test_resolve_localhost():
    import http.server

    playlist = {
        "name": "Mock Mix",
        "relatedStreams": [
            {"url": "/watch?v=AAAAAAAAAAA", "title": "One", "uploader": "A", "duration": 10},
            {"url": "/watch?v=BBBBBBBBBBB", "title": "Two", "uploader": "B", "duration": 20},
        ],
    }

    class H(http.server.BaseHTTPRequestHandler):
        def log_message(self, *a):
            pass

        def do_GET(self):
            body = json.dumps(playlist).encode()
            self.send_response(200)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    try:
        tracks, title, err = piped_client.resolve(
            "https://youtube.com/playlist?list=PLmock", [f"http://127.0.0.1:{port}"], timeout=5)
        assert err is None
        assert title == "Mock Mix"
        assert [t.videoId for t in tracks] == ["AAAAAAAAAAA", "BBBBBBBBBBB"]
    finally:
        srv.shutdown()


# ---------- localserve: /config.json + /stream/<name> ----------
def test_localserve(tmp_path):
    import http.server
    import urllib.request

    (tmp_path / "config.json").write_text(json.dumps(GOOD_CONFIG))
    (tmp_path / "tune one.m4a").write_bytes(b"\x00\x01\x02fake-m4a")

    class H(localserve.Handler):
        config_path = str(tmp_path / "config.json")
        library = str(tmp_path)

    srv = http.server.ThreadingHTTPServer(("127.0.0.1", 0), H)
    port = srv.server_address[1]
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    try:
        cfg = json.loads(urllib.request.urlopen(f"http://127.0.0.1:{port}/config.json", timeout=5).read())
        assert cfg["configVersion"] == 1
        data = urllib.request.urlopen(f"http://127.0.0.1:{port}/stream/tune%20one", timeout=5).read()
        assert data == b"\x00\x01\x02fake-m4a"
    finally:
        srv.shutdown()
