#!/usr/bin/env python3
"""Run debUNC with the module TCP bridge and report its real score.

Usage: python auto_debunc.py [--runs N] [--timeout S] [--script PATH]
"""
from __future__ import annotations

import argparse
import datetime
import json
from pathlib import Path
import re
import time

from auto_sunc import (
    LogTail,
    MAX_SUBMIT_ATTEMPTS,
    OUT_DIR,
    ROOT,
    SUBMIT_WINDOW_SEC,
    _ps_scalar,
    console_lines,
    deploy,
    find_player_log,
    kill_roblox,
    launch_place,
    port_ready,
    process_alive,
    safe_print,
    send_script_bytes,
)

SCRIPT = ROOT / "tests" / "debunc.lua"
PLACE_ID = 90441122676618

READINESS = (
    b'local players = game:GetService("Players")\n'
    b'if not game:IsLoaded() then game.Loaded:Wait() end\n'
    b'local player = players.LocalPlayer\n'
    b'while not player do task.wait(); player = players.LocalPlayer end\n'
    b'pcall(function() player:WaitForChild("PlayerScripts", 60) end)\n'
    b'task.wait(3)\n'
)


def log(msg: str) -> None:
    safe_print(f"[{datetime.datetime.now():%H:%M:%S}] {msg}")


PASSED_RE = re.compile("\U0001f7e2 (\\w[\\w.]*)")
FAILED_RE = re.compile("(?:\\U0001f534|\\u26d4) (\\w[\\w.]*): ([^\\n]+)")


def parse(output: str) -> dict:
    text = "\n".join(console_lines(output))
    passed = PASSED_RE.findall(text)
    failed: list[dict[str, str]] = []
    seen: set[tuple[str, str]] = set()
    for name, reason in FAILED_RE.findall(text):
        entry = (name, reason.strip())
        if entry in seen:
            continue
        seen.add(entry)
        failed.append({"name": entry[0], "reason": entry[1]})
    percent = re.search(r"debUNC v[\d.]+ Score for [^:]+: (\d+)%", text)
    total = re.search(r"Total tests: (\d+)", text)
    skipped = re.search(r"Skipped tests: (\d+)", text)
    missing = re.search(r"Missing functions: (\d+)", text)
    return {
        "passed_checks": len(set(passed)),
        "failed_checks": failed,
        "percent": int(percent[1]) if percent else None,
        "total": int(total[1]) if total else None,
        "skipped": int(skipped[1]) if skipped else None,
        "missing": int(missing[1]) if missing else None,
        "finished": (percent is not None and total is not None) or "Missing functions:" in text,
    }


def run_once(script: Path, timeout: int, run_id: str, roblox_dir: Path | None = None,
             out_dir: Path = OUT_DIR) -> dict:
    start = time.time()
    kill_roblox()
    launch_place(PLACE_ID, roblox_dir=roblox_dir)
    pid = None
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        out = _ps_scalar("(Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Id)")
        if out.isdigit():
            pid = int(out)
            break
        time.sleep(1)
    if not pid:
        raise RuntimeError("Roblox did not start")

    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        if not process_alive(pid):
            raise RuntimeError("Roblox exited before module ready")
        if port_ready(not_before=start - 2):
            break
        time.sleep(0.5)
    else:
        raise RuntimeError("module port 6969 not ready")
    log(f"module ready pid={pid}")
    time.sleep(8)

    payload = READINESS + script.read_bytes()
    tail = LogTail()
    submit_deadline = time.monotonic() + min(SUBMIT_WINDOW_SEC * MAX_SUBMIT_ATTEMPTS, max(5.0, timeout - 30.0))
    for attempt in range(1, MAX_SUBMIT_ATTEMPTS + 1):
        if attempt > 1 and time.monotonic() >= submit_deadline:
            break
        baseline = len(console_lines(tail.text))
        send_script_bytes(payload)
        log(f"submitted debUNC runner ({len(payload)} bytes, attempt {attempt}/{MAX_SUBMIT_ATTEMPTS})")
        wait_until = min(time.monotonic() + SUBMIT_WINDOW_SEC, submit_deadline)
        started = False
        while time.monotonic() < wait_until:
            if not process_alive(pid):
                raise RuntimeError("Roblox process exited")
            candidate = find_player_log(start)
            if candidate:
                tail.read(candidate)
                if len(console_lines(tail.text)) > baseline:
                    started = True
                    break
            time.sleep(0.5)
        if started:
            break
        if attempt < MAX_SUBMIT_ATTEMPTS:
            log("no debUNC output yet; resubmitting")

    player_log = None
    lines: list[str] = []
    printed: set[int] = set()
    console_log_path = out_dir / f"{run_id}.log"

    def save_console_log() -> None:
        try:
            out_dir.mkdir(parents=True, exist_ok=True)
            console_log_path.write_text("\n".join(lines) + "\n", encoding="utf-8")
        except OSError as error:
            log(f"WARN: could not save console log {console_log_path}: {error}")

    deadline = time.monotonic() + timeout
    try:
        while time.monotonic() < deadline:
            if not process_alive(pid):
                raise RuntimeError("Roblox process exited")
            if player_log is None:
                player_log = find_player_log(start)
                if player_log:
                    log(f"player log: {player_log}")
            if player_log:
                output = tail.read(player_log)
                lines = console_lines(output)
                for index, line in enumerate(lines):
                    if index not in printed:
                        safe_print(line)
                        printed.add(index)
                report = parse(output)
                has_finished = any("finished in" in l.lower() or "finished the test in" in l.lower() for l in lines)
                if report["finished"] or has_finished:
                    finished_in = next(
                        (float(m.group(1)) for l in lines
                         if (m := re.search(r"finished(?:\s+the\s+test)?\s+in\s+(\d+(?:\.\d+)?)", l, re.I))),
                        None,
                    )
                    save_console_log()
                    report.update({
                        "status": "completed",
                        "run_id": run_id,
                        "place_id": PLACE_ID,
                        "has_finished_marker": has_finished,
                        "finished_in": finished_in,
                        "player_log": str(player_log),
                        "console_log": str(console_log_path),
                    })
                    return report
            time.sleep(1)
        raise RuntimeError(f"debUNC did not finish within {timeout}s")
    except Exception as error:
        if not lines and tail.text:
            lines = console_lines(tail.text)
        save_console_log()
        raise RuntimeError(f"{error} (partial log: {console_log_path})") from error


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--timeout", type=int, default=300)
    ap.add_argument("--script", type=Path, default=SCRIPT)
    ap.add_argument("--roblox-dir", type=Path, default=None,
                    help="Directory containing RobloxPlayerBeta.exe (or set ROBLOX_DIR)")
    ap.add_argument("--out-dir", type=Path, default=OUT_DIR)
    ap.add_argument("--no-deploy", action="store_true", help="skip copying Module.dll into --roblox-dir")
    args = ap.parse_args()
    if args.runs < 1 or args.timeout < 1:
        ap.error("--runs and --timeout must be >= 1")
    if not args.script.is_file():
        log(f"missing test script: {args.script} - commit it or pass --script")
        return 2
    args.out_dir.mkdir(parents=True, exist_ok=True)
    results = []
    try:
        for index in range(1, args.runs + 1):
            run_id = datetime.datetime.now().strftime(f"auto-debunc-%Y%m%dT%H%M%SZ-r{index}")
            try:
                if not args.no_deploy:
                    info = deploy(args.roblox_dir)
                    log(f"deployed module: {info['bytes']} bytes -> {info['path']}")
                report = run_once(args.script, args.timeout, run_id, roblox_dir=args.roblox_dir,
                                  out_dir=args.out_dir)
                log(f"RESULT: {json.dumps(report, ensure_ascii=False)}")
            except Exception as error:
                report = {"status": "error", "run_id": run_id, "error": str(error)}
                log(f"ERROR: {error}")
            (args.out_dir / f"{run_id}.json").write_text(
                json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            results.append(report)
            if index < args.runs:
                time.sleep(3)
    finally:
        kill_roblox()
    return 0 if results and all(r["status"] == "completed" for r in results) else 1


if __name__ == "__main__":
    raise SystemExit(main())
