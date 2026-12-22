#!/usr/bin/env python3
"""Build checks for the firmware - the "no more Arduino IDE surprises" layer.

Three checks, all executed (not static analysis):

1. real-library API check: compiles the firmware's ESP32-A2DP / ESP8266Audio
   usage against the ACTUAL current library headers (fetched fresh from GitHub
   into /tmp, never vendored), so API drift fails here instead of in the user's
   Arduino build.
2. stack-frame check: compiles the whole firmware sketch with
   -Werror=frame-larger-than=2048 (the Arduino loop task has an 8 KB stack;
   anything bigger must go on the heap).
3. DRAM budget check: `size`/`nm` on that object fails when static data (.bss)
   grows past budget - the classic ESP32 link error 'dram0_0_seg overflowed'
   is exactly this regression.

Run: python3 tests/build_check/run_build_check.py
"""
import os
import shutil
import subprocess
import sys
import tarfile
import urllib.request

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
CACHE = "/tmp/ytmusic_libs"
LIBS = {
    "ESP32-A2DP": "pschatzmann/ESP32-A2DP",
    "ESP8266Audio": "earlephilhower/ESP8266Audio",
}
BSS_TOTAL_BUDGET = 32768      # our firmware's whole .bss contribution (was 65 KB+ before the heap move)
BSS_SYMBOL_BUDGET = 20480     # largest single static object (mp4 moof buffer is 16 KB)

failures = 0


def fail(msg):
    global failures
    failures += 1
    print(f"FAIL: {msg}")


def fetch_lib(name, repo):
    dest = os.path.join(CACHE, name)
    if os.path.isdir(os.path.join(dest, "src")):
        print(f"[build_check] {name}: cached")
        return dest
    with urllib.request.urlopen(f"https://api.github.com/repos/{repo}/releases/latest") as r:
        import json
        tag = json.load(r)["tag_name"]
    print(f"[build_check] {name}: fetching {tag} from GitHub")
    os.makedirs(dest, exist_ok=True)
    url = f"https://codeload.github.com/{repo}/tar.gz/refs/tags/{tag}"
    with urllib.request.urlopen(url) as r, open(f"{dest}.tar.gz", "wb") as f:
        shutil.copyfileobj(r, f)
    with tarfile.open(f"{dest}.tar.gz") as t:
        try:
            t.extractall(dest, filter="tar")
        except TypeError:  # older Python without the filter argument
            t.extractall(dest)
        members = t.getnames()
    # strip the top-level <repo>-<tag>/ directory
    top = os.path.join(dest, members[0].split("/")[0])
    for entry in os.listdir(top):
        shutil.move(os.path.join(top, entry), os.path.join(dest, entry))
    os.rmdir(top)
    return dest


def run(cmd, **kw):
    return subprocess.run(cmd, cwd=ROOT, capture_output=True, text=True, **kw)


def check_real_lib_api(a2dp, esp8266audio):
    print("[build_check] 1/3 real-library API check")
    cmd = ["g++", "-std=gnu++11", "-fsyntax-only", "-DARDUINO=10812",
           "-I", f"{a2dp}/src", "-I", f"{esp8266audio}/src",
           "-I", "tests/build_check/shim", "-I", "tests/sim/include",
           "-I", "firmware/ytmusic_player", "tests/build_check/compile_check.cpp"]
    r = run(cmd)
    if r.returncode != 0:
        fail("firmware no longer compiles against the current library APIs:\n" +
             "\n".join(r.stderr.splitlines()[:15]))
    else:
        print("  ok: bt_link.h + audio_engine.h compile against real ESP32-A2DP / ESP8266Audio headers")


def check_frames_and_bss():
    print("[build_check] 2/3 stack-frame check (<= 2048 B per function)")
    obj = "/tmp/ytmusic_frame_check.o"
    cmd = ["g++", "-std=gnu++11", "-Wall", "-Wextra", "-O1", "-g",
           "-DARDUINO=10812", "-DSIM_BUILD",
           "-I", "tests/sim/include", "-I", "firmware/ytmusic_player", "-I", "tests/host",
           "-Wframe-larger-than=2048", "-Werror=frame-larger-than=2048",
           "-c", "tests/build_check/frame_check.cpp", "-o", obj]
    r = run(cmd)
    if r.returncode != 0:
        fail("stack frames over 2048 bytes (the loop task has 8 KB - move buffers to the heap):\n" +
             "\n".join(l for l in r.stderr.splitlines() if "frame" in l or "error" in l)[:1500])
        return
    print("  ok: no function exceeds a 2 KB stack frame")

    print("[build_check] 3/3 DRAM .bss budget check")
    size = run(["size", obj])
    bss = int(size.stdout.splitlines()[-1].split()[2])
    if bss > BSS_TOTAL_BUDGET:
        fail(f"static .bss is {bss} bytes (budget {BSS_TOTAL_BUDGET}) - move big objects to the heap")
    else:
        print(f"  ok: .bss total {bss} / {BSS_TOTAL_BUDGET} bytes")
    nm = run(["nm", "-S", "--size-sort", obj])
    worst = 0
    worst_name = ""
    for line in nm.stdout.splitlines():
        parts = line.split()
        if len(parts) >= 4 and parts[2].lower() in "bBdD":
            sz = int(parts[1], 16)
            if sz > worst:
                worst, worst_name = sz, parts[3]
    if worst > BSS_SYMBOL_BUDGET:
        fail(f"largest static object {worst_name} is {worst} bytes (budget {BSS_SYMBOL_BUDGET})")
    else:
        print(f"  ok: largest static object {worst} / {BSS_SYMBOL_BUDGET} bytes")


def main():
    a2dp = fetch_lib("ESP32-A2DP", LIBS["ESP32-A2DP"])
    esp = fetch_lib("ESP8266Audio", LIBS["ESP8266Audio"])
    check_real_lib_api(a2dp, esp)
    check_frames_and_bss()
    if failures:
        print(f"\nBUILD CHECKS: {failures} FAILED")
        return 1
    print("\nBUILD CHECKS: ALL GREEN")
    return 0


if __name__ == "__main__":
    sys.exit(main())
