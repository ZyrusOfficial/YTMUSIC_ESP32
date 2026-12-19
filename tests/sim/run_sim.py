#!/usr/bin/env python3
"""Build & run the firmware simulator: the REAL sketch against fake hardware.

Usage: python3 tests/sim/run_sim.py [--fixtures tests/host/fixtures] [--no-asan]
"""
import argparse
import pathlib
import subprocess
import sys

ROOT = pathlib.Path(__file__).resolve().parents[2]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--fixtures", default=str(ROOT / "tests/host/fixtures"))
    ap.add_argument("--no-asan", action="store_true", help="skip address/UB sanitizers")
    args = ap.parse_args()

    fixtures = pathlib.Path(args.fixtures)
    if not (fixtures / "prog_aac.m4a").exists():
        print("[SIM] fixtures missing; running make_fixtures.py first")
        subprocess.run([sys.executable, str(ROOT / "tests/host/make_fixtures.py")], check=True)

    out = "/tmp/ytmusic_sim"
    cmd = [
        "g++", "-std=gnu++11", "-Wall", "-Wextra", "-O1", "-g",
        "-DARDUINO=10812", "-DSIM_BUILD",
        "-I", "tests/sim/include",
        "-I", "firmware/ytmusic_player",
        "-I", "tests/host",
        "tests/sim/sim_main.cpp",
        "-o", out,
    ]
    if not args.no_asan:
        cmd[4:4] = ["-fsanitize=address,undefined", "-fno-sanitize-recover=undefined"]
    print("[SIM] building:", " ".join(cmd))
    build = subprocess.run(cmd, cwd=ROOT)
    if build.returncode != 0:
        return build.returncode
    print("[SIM] running...")
    run = subprocess.run([out, args.fixtures], cwd=ROOT)
    return run.returncode


if __name__ == "__main__":
    sys.exit(main())
