#!/usr/bin/env python3
"""One-command verification for YTMUSIC_ESP32.

Runs, in order:
  1. generate test fixtures (synthetic m4a files)
  2. host tests: portable core (json/url/m3u/catalog/piped/mp4/ui) under ASan+UBSan
  3. simulator: the REAL firmware sketch against fake hardware (buttons/OLED/WiFi/BT/HTTP),
     verifying behavior through OCR of the pixels the display chip receives and PCM actually
     reaching the A2DP pull callback
  4. cloudflare Pages Function tests (node, mock KV/R2)
  5. helper tests (pytest, localhost only; pytest is auto-installed if missing)

Usage: python3 tests/verify.py [--quick]   (--quick skips sanitizers)
Exit code 0 = everything passed.
"""
import argparse
import pathlib
import shutil
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]


def step(name: str, cmd: list, **kw) -> bool:
    print(f"\n=== {name} ===")
    print("$", " ".join(str(c) for c in cmd))
    r = subprocess.run(cmd, cwd=ROOT, **kw)
    if r.returncode != 0:
        print(f"!!! STEP FAILED: {name} (exit {r.returncode})")
        return False
    return True


def have_pytest() -> bool:
    return subprocess.run([sys.executable, "-c", "import pytest"], capture_output=True).returncode == 0


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--quick", action="store_true", help="skip ASan/UBSan (faster)")
    args = ap.parse_args()

    san = [] if args.quick else ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    ok = True

    ok &= step("fixtures", [sys.executable, "tests/host/make_fixtures.py"])

    exe = "/tmp/ytmusic_test_core"
    ok &= step(
        "host tests (build)",
        ["g++", "-std=gnu++11", "-Wall", "-Wextra", "-Werror", "-O1", "-g", *san,
         "-I", "firmware/ytmusic_player", "-I", "tests/host",
         "tests/host/test_core.cpp", "-o", exe],
    )
    ok &= step("host tests (run)", [exe, "tests/host/fixtures"])

    ok &= step("simulator (build+run)", [sys.executable, "tests/sim/run_sim.py"] +
               (["--no-asan"] if args.quick else []))

    ok &= step("build checks (real-lib API + stack frames + DRAM budget)",
               [sys.executable, "tests/build_check/run_build_check.py"])

    node = shutil.which("node")
    if node:
        # the site page tests drive index.html in jsdom; install it on demand
        if subprocess.run([node, "-e", "require('./cloudflare/node_modules/jsdom')"],
                          capture_output=True).returncode != 0:
            print("\n=== cloudflare site tests ===\n(jsdom missing; installing from npm)")
            subprocess.run(["npm", "install", "--no-save", "--no-package-lock", "--silent", "jsdom"],
                           cwd="cloudflare", capture_output=True)
        ok &= step("cloudflare function tests",
                   [node, "--test", "cloudflare/test_functions.mjs", "cloudflare/test_site.mjs"])
    else:
        print("\n=== cloudflare tests ===\n(node not found; skipped)")

    if not have_pytest():
        print("\n=== helper tests ===\n(pytest missing; installing from pypi)")
        subprocess.run([sys.executable, "-m", "pip", "install", "-q", "--break-system-packages", "pytest"],
                       capture_output=True)
    if have_pytest():
        ok &= step("helper tests", [sys.executable, "-m", "pytest", "-q", "tools/ytmusic_helper"])
    else:
        print("\n=== helper tests ===\n(pytest not available; running helper self-check instead)")
        ok &= step("helper self-check",
                   [sys.executable, "tools/ytmusic_helper/ythelp.py", "check"])

    print("\n" + "=" * 50)
    print("VERIFY:", "ALL GREEN" if ok else "FAILURES — see steps above")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
