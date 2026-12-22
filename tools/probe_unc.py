#!/usr/bin/env python3
"""Send the UNC-TESTER script through the module TCP bridge into a running
Roblox client and print the console lines it produces. Used to reproduce the
isfile / readonly failures without touching the Loader UI.

Run: python probe_unc.py [--url URL] [--wait S] [--tail PATH]
"""
from __future__ import annotations

import argparse
from pathlib import Path
import sys
import time

sys.path.insert(0, str(Path(__file__).resolve().parent))
from auto_sunc import (  # noqa: E402
    LogTail,
    console_lines,
    find_player_log,
    port_ready,
    safe_print,
    send_script_bytes,
)

DEFAULT_URL = "https://raw.githubusercontent.com/dustinRoblox/UNC-TESTER-2026/refs/heads/main/UNC-TESTER-2026"

READINESS = (
    b'local players = game:GetService("Players")\n'
    b'if not game:IsLoaded() then game.Loaded:Wait() end\n'
    b'local player = players.LocalPlayer\n'
    b'while not player do task.wait(); player = players.LocalPlayer end\n'
    b'pcall(function() player:WaitForChild("PlayerScripts", 60) end)\n'
    b'task.wait(2)\n'
)


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--url", default=DEFAULT_URL)
    ap.add_argument("--wait", type=float, default=120.0)
    ap.add_argument("--tail", default="", help="player log path (defaults to newest)")
    args = ap.parse_args()

    deadline = time.monotonic() + 30
    while time.monotonic() < deadline and not port_ready():
        time.sleep(0.5)
    if not port_ready():
        print("module port 6969 not ready")
        return 1

    script = f'loadstring(game:HttpGet("{args.url}"))()\n'.encode()
    payload = READINESS + script
    tail = LogTail()
    if args.tail:
        tail_path = Path(args.tail)
    else:
        tail_path = find_player_log(0)
        if tail_path is None:
            print("no player log found")
            return 1
    baseline = len(console_lines(tail.read(tail_path).text))
    send_script_bytes(payload)
    print(f"submitted {len(payload)} bytes; tailing {tail_path}")

    stop = time.monotonic() + args.wait
    printed = baseline
    while time.monotonic() < stop:
        lines = console_lines(tail.read(tail_path).text)
        for line in lines[printed:]:
            safe_print(line)
        printed = max(printed, len(lines))
        time.sleep(1.0)
        if any("Success Rate" in l or "Total Failures" in l for l in lines[baseline:]):
            break
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
