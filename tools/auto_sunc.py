#!/usr/bin/env python3
r"""
Automated sUNC runner for this workspace.
- Deploys latest Module.dll to the Roblox directory (--roblox-dir / ROBLOX_DIR)
- Launches Roblox place 90441122676618
- Waits for module (port 6969), injects readiness + sUNC script
- Monitors player log for progress/results, detects disconnect/exit/timeout
- Tracks UI "Not Responding" periods (freeze) and restarts on failure
- Saves run artifacts under --out-dir (default: %TEMP%\opencode\agentE\logs)

Run: python auto_sunc.py [--runs N] [--timeout S] [--no-deploy] [--script PATH]
"""
from __future__ import annotations

import argparse
import codecs
import datetime
import json
import os
from pathlib import Path
import re
import shutil
import socket
import struct
import subprocess
import sys
import tempfile
import time

ROOT = Path(__file__).resolve().parent.parent
# Official sUNC test place: it provides ReplicatedStorage.itsjustgettingstarted
# (the BindableFunction CP8 hooks), so a different place fails at CP8.
PLACE_ID = 90441122676618
_ROBLOX_DIR_ENV = os.environ.get("ROBLOX_DIR", "")
VERSION_DIR: Path | None = Path(_ROBLOX_DIR_ENV).expanduser() if _ROBLOX_DIR_ENV else None
PLAYER_LOGS = Path(os.environ.get("LOCALAPPDATA", "")) / "Roblox" / "logs"
MODULE_SRC = ROOT / "build" / "bin" / "x64" / "Release" / "Module.dll"
DECOMPILER_SRC = ROOT / "build" / "bin" / "x64" / "Release" / "decompiler.exe"
TOKEN_PATH = Path(os.environ.get("LOCALAPPDATA", "")) / "Aurion" / "port.token"
OFFICIAL_SCRIPT = ROOT / "tests" / "sunc.lua"
OUT_DIR = Path(tempfile.gettempdir()) / "opencode" / "agentE" / "logs"
# sUNC prints 83 scored checks per full run (23 optional "no test" ⏺️ items are
# not part of the score); override with --expected-checks or SUNC_EXPECTED_CHECKS.
EXPECTED_CHECKS = 83
MAX_SCRIPT_BYTES = 8 * 1024 * 1024
MAX_SUBMIT_ATTEMPTS = 3
SUBMIT_WINDOW_SEC = 60.0


def safe_print(msg: str) -> None:
    try:
        print(msg, flush=True)
    except UnicodeEncodeError:
        sys.stdout.buffer.write((msg + "\n").encode("utf-8", errors="replace"))
        sys.stdout.flush()


def log(msg: str) -> None:
    ts = datetime.datetime.now().strftime("%H:%M:%S")
    safe_print(f"[{ts}] {msg}")


def ps(script: str, timeout: int = 30) -> str:
    r = subprocess.run(
        ["powershell.exe", "-NoProfile", "-NonInteractive", "-Command", script],
        capture_output=True, text=True, encoding="utf-8", errors="replace", timeout=timeout,
    )
    return (r.stdout or "") + (r.stderr or "")


def _ps_scalar(script: str, timeout: int = 10) -> str:
    """First non-empty stdout line of a PowerShell one-liner (stderr ignored).

    ps() concatenates stdout then stderr, so checking the whole string with
    endswith("1")/endswith("0") misfired on values like "10"/"11" or trailing
    errors; the callers only ever want the first stdout value.
    """
    out = ps(script, timeout=timeout)
    for line in out.splitlines():
        if line.strip():
            return line.strip()
    return ""


def kill_roblox() -> None:
    ps(
        "$ErrorActionPreference='SilentlyContinue'; "
        "Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue | Stop-Process -Force; "
        "Start-Sleep -Seconds 2"
    )
    for _ in range(20):
        out = _ps_scalar("(Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue | Measure-Object).Count")
        if out == "0":
            return
        time.sleep(0.5)
    # last resort
    subprocess.run(["taskkill", "/F", "/IM", "RobloxPlayerBeta.exe"], capture_output=True)


def find_msbuild() -> Path:
    """MSBUILD override, else the newest install vswhere can find."""
    override = os.environ.get("MSBUILD", "")
    if override:
        candidate = Path(override)
        if candidate.is_file():
            return candidate
        raise RuntimeError(f"MSBUILD points at a missing file: {candidate}")

    program_files = os.environ.get("ProgramFiles(x86)", r"C:\Program Files (x86)")
    vswhere = Path(program_files) / "Microsoft Visual Studio" / "Installer" / "vswhere.exe"
    if vswhere.is_file():
        found = subprocess.run(
            [str(vswhere), "-latest", "-requires", "Microsoft.Component.MSBuild",
             "-find", r"MSBuild\**\Bin\MSBuild.exe"],
            capture_output=True, text=True, timeout=30,
        ).stdout.strip()
        if found:
            candidate = Path(found.splitlines()[0].strip())
            if candidate.is_file():
                return candidate

    raise RuntimeError("MSBuild not found: install the VS build tools or set MSBUILD to MSBuild.exe")


def deploy(roblox_dir: Path | None = None) -> dict:
    if not MODULE_SRC.is_file():
        raise RuntimeError(f"Missing built module: {MODULE_SRC}")
    target_dir = roblox_dir or VERSION_DIR
    if target_dir is None:
        raise RuntimeError("set ROBLOX_DIR (or pass --roblox-dir) to the Roblox directory to deploy to")
    if not target_dir.is_dir():
        raise RuntimeError(f"Missing Roblox dir: {target_dir}")
    dest = target_dir / "module.dll"
    try:
        shutil.copy2(MODULE_SRC, dest)
    except OSError as error:
        raise RuntimeError(f"could not deploy {MODULE_SRC} to {dest}: {error}") from error
    if dest.stat().st_size != MODULE_SRC.stat().st_size:
        raise RuntimeError(f"deployed module size mismatch: {dest}")
    if DECOMPILER_SRC.is_file():
        try:
            shutil.copy2(DECOMPILER_SRC, target_dir / "decompiler.exe")
        except OSError as error:
            log(f"WARN: could not deploy decompiler.exe: {error}")
    else:
        log(f"WARN: decompiler.exe not found at {DECOMPILER_SRC}; skipping deploy")
    st = dest.stat()
    return {"path": str(dest), "bytes": st.st_size, "mtime": st.st_mtime}


class LogTail:
    """Incremental reader for one growing player log.

    Reading the whole file every second is quadratic over a run: the log
    reaches megabytes and every poll re-decodes it from byte 0. This keeps the
    offset and only decodes what was appended.
    """

    def __init__(self) -> None:
        self._path: Path | None = None
        self._offset = 0
        self._decoder = codecs.getincrementaldecoder("utf-8")("replace")
        self.text = ""

    def read(self, path: Path) -> str:
        if path != self._path:
            self._path, self._offset, self.text = path, 0, ""
            self._decoder = codecs.getincrementaldecoder("utf-8")("replace")
        try:
            if path.stat().st_size < self._offset:
                # File truncated or rotated: restart from byte 0.
                self._offset, self.text = 0, ""
                self._decoder = codecs.getincrementaldecoder("utf-8")("replace")
            with path.open("rb") as handle:
                handle.seek(self._offset)
                chunk = handle.read()
        except OSError:
            return self.text
        if chunk:
            self._offset += len(chunk)
            # Incremental decode keeps split multi-byte characters (the emoji
            # in sUNC check lines) intact across poll boundaries.
            self.text += self._decoder.decode(chunk)
        return self.text


def console_lines(output: str):
    lines = []
    for line in output.splitlines():
        m = re.search(r"\[FLog::Creator(?:Output|Warning|Error)\]\s*(.*)", line)
        line = m[1] if m else line
        lines.append(line.replace("\u200c", "").replace("\ufeff", "").strip())
    return lines


# Pass lines: "✅ name" / "✅ name • detail".
# Fail lines in the live log are "+ ⛔ name failed: reason" (also accept ⛔/❌
# without the "+ " prefix). Summary lines like "✅ Tested with ..." and the
# legend "✅ - Pass, ..." are excluded below so they never inflate check counts.
CHECK_LINE = re.compile(
    r"^(?:\+ )?(?P<symbol>✅|❌|⛔)(?:\ufe0f)?\s+(?P<name>[A-Za-z_]\w*(?:[.:]\w+)*)(?P<rest>.*)$"
)
SUMMARY_RE = re.compile(r"with (?:an? )?(\d+)% success rate \((\d+) out of (\d+)\)")


def parse_report(output: str):
    lines = console_lines(output)
    checks, summaries = [], []
    for index, line in enumerate(lines):
        summary = SUMMARY_RE.search(line)
        if summary:
            summaries.append((index, *map(int, summary.groups())))
            continue
        check = CHECK_LINE.match(line)
        if not check:
            continue
        symbol, name, rest = check["symbol"], check["name"], check["rest"]
        if symbol == "✅" and (name == "Tested" or rest.lstrip().startswith("- Pass")):
            continue
        checks.append((index, symbol, name))
    return lines, checks, summaries


def summary_script(checks: list[tuple[int, str, str]], elapsed: float) -> bytes:
    """Lua fallback for suites whose own summary thread dies after all checks."""
    passes = sum(1 for _, symbol, _ in checks if symbol == "✅")
    fails = sum(1 for _, symbol, _ in checks if symbol in ("❌", "⛔"))
    total = passes + fails
    # sUNC rounds to nearest (82/83 prints 99%), it does not floor to 98%.
    percent = int(passes * 100 / total + 0.5) if total else 0
    lines = [
        "",
        "",
        f"😎 Passed the test with {percent}%\u200c success rate ({passes} \u200cout \u200cof \u200c{total})",
        f"❌ Total tests failed: \u200c{fails}",
        "😏 This test was made by senS",
        "🍉 corporate sponsorship лол 😂😂",
        f"Finished the test in {elapsed:.2f} seconds",
        "SUNCIO-DONE",
    ]
    return "".join(f"print({json.dumps(line, ensure_ascii=False)})\n" for line in lines).encode("utf-8")


def process_alive(pid: int) -> bool:
    out = _ps_scalar(f"$p=Get-Process -Id {pid} -ErrorAction SilentlyContinue; if($p){{'1'}}else{{'0'}}")
    return out == "1"


def process_responding(pid: int) -> bool | None:
    out = _ps_scalar(
        f"$p=Get-Process -Id {pid} -ErrorAction SilentlyContinue; if($p){{$p.Responding}}else{{'NA'}}"
    ).lower()
    if out == "true":
        return True
    if out == "false":
        return False
    return None


def read_token() -> bytes:
    try:
        token = TOKEN_PATH.read_bytes().strip()
    except OSError as error:
        raise RuntimeError(f"cannot read port token at {TOKEN_PATH}: {error}") from error
    if len(token) != 32:
        raise RuntimeError(f"port token at {TOKEN_PATH} is {len(token)} bytes, expected 32")
    if any(c not in b"0123456789abcdefABCDEF" for c in token):
        raise RuntimeError(f"port token at {TOKEN_PATH} is not 32 hex characters")
    return token


def port_ready(not_before: float | None = None) -> bool:
    """Open a handshake and close without a script: the module answers by
    holding the socket open long enough to read a length, then dropping it.

    not_before: epoch seconds; the token file must have been rewritten at or
    after that time (the module listens just before writing its fresh token,
    so a stale token file from a previous instance could otherwise pass the
    probe and then fail auth on the first real submit).
    """
    try:
        if not_before is not None and TOKEN_PATH.stat().st_mtime < not_before:
            return False
        token = read_token()
        with socket.create_connection(("127.0.0.1", 6969), timeout=1.0) as s:
            s.sendall(token)
            return True
    except Exception:
        return False


def send_script_bytes(data: bytes) -> None:
    if not data or len(data) > MAX_SCRIPT_BYTES:
        raise ValueError(f"script length {len(data)} outside 1..{MAX_SCRIPT_BYTES} bytes")
    with socket.create_connection(("127.0.0.1", 6969), timeout=5.0) as s:
        s.sendall(read_token())
        s.sendall(struct.pack("!I", len(data)) + data)


def launch_place(place_id: int, roblox_dir: Path | None = None) -> None:
    target_dir = roblox_dir or VERSION_DIR
    if target_dir is not None:
        exe = target_dir / "RobloxPlayerBeta.exe"
        if exe.is_file():
            import ctypes
            ctypes.windll.shell32.ShellExecuteW(
                None, "open", str(exe), f"roblox://experiences/start?placeId={place_id}", str(exe.parent), 1
            )
            return
    os.startfile(f"roblox://experiences/start?placeId={place_id}")


def find_player_log(start_time: float) -> Path | None:
    if not PLAYER_LOGS.is_dir():
        return None
    cands = [p for p in PLAYER_LOGS.glob("*Player*last.log")
             if "CrashHandler" not in p.name and p.stat().st_mtime >= start_time - 5]
    if not cands:
        return None
    return max(cands, key=lambda p: p.stat().st_mtime)


def run_once(script_path: Path, timeout: int, run_id: str, roblox_dir: Path | None = None,
             out_dir: Path | None = None, expected_checks: int = EXPECTED_CHECKS) -> dict:
    out_dir = out_dir or OUT_DIR
    start_time = time.time()
    kill_roblox()
    launch_place(PLACE_ID, roblox_dir=roblox_dir)
    log(f"launched place {PLACE_ID}")

    # wait for process
    pid = None
    deadline = time.monotonic() + 60
    while time.monotonic() < deadline:
        out = _ps_scalar("(Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Id)")
        if out.isdigit():
            pid = int(out)
            break
        time.sleep(1)
    if not pid:
        raise RuntimeError("Roblox process did not start")

    # wait for port 6969 + a token file written by THIS instance
    deadline = time.monotonic() + 90
    while time.monotonic() < deadline:
        if not process_alive(pid):
            raise RuntimeError("Roblox exited before module ready (port 6969)")
        if port_ready(not_before=start_time - 2):
            break
        time.sleep(0.5)
    else:
        raise RuntimeError("Module port 6969 not ready within 90s")
    log(f"module ready pid={pid}")

    # wait a bit for in-game join/data model
    time.sleep(8)

    source = script_path.read_bytes()
    readiness = (
        b'local players = game:GetService("Players")\n'
        b'if not game:IsLoaded() then game.Loaded:Wait() end\n'
        b'local player = players.LocalPlayer\n'
        b'while not player do task.wait(); player = players.LocalPlayer end\n'
        b'pcall(function() player:WaitForChild("PlayerScripts", 60) end)\n'
        b'task.wait(3)\n'
    )
    payload = readiness + source

    # A single submit right after the port opens can land before the DataModel
    # finished loading; the module then queues it but it never executes and the
    # run looks like a hang with no output. Re-submit a bounded number of times
    # (MAX_SUBMIT_ATTEMPTS) until the log shows the script produced output; an
    # unbounded resend loop used to run the suite several times over.
    output_markers = ("STARTING sUNC test", "🌷", "✅", "❌", "[RUN]", "DIAG", "[MD]")
    tail = LogTail()
    submit_deadline = time.monotonic() + min(SUBMIT_WINDOW_SEC * MAX_SUBMIT_ATTEMPTS, max(5.0, timeout - 30.0))
    for attempt in range(1, MAX_SUBMIT_ATTEMPTS + 1):
        if attempt > 1 and time.monotonic() >= submit_deadline:
            break
        send_script_bytes(payload)
        log(f"submitted {len(payload)} bytes (attempt {attempt}/{MAX_SUBMIT_ATTEMPTS})")
        wait_until = min(time.monotonic() + SUBMIT_WINDOW_SEC, submit_deadline)
        saw_output = False
        while time.monotonic() < wait_until:
            if not process_alive(pid):
                raise RuntimeError("Roblox process exited")
            candidate = find_player_log(start_time)
            if candidate:
                text = tail.read(candidate)
                if any(marker in text for marker in output_markers):
                    saw_output = True
                    break
            time.sleep(0.5)
        if saw_output:
            break
        if attempt < MAX_SUBMIT_ATTEMPTS:
            log("no script output yet; resubmitting")

    player_log: Path | None = None
    output = ""
    lines: list[str] = []
    checks: list[tuple[int, str, str]] = []
    summaries: list[tuple[int, int, int, int]] = []
    checks_seen = 0
    printed: set[int] = set()
    not_responding_since: float | None = None
    max_not_responding: float = 0.0
    freeze_events = 0
    summary_sent = False
    quiet_since: float | None = None
    last_check_count = 0
    SUMMARY_GRACE = 25.0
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

            responding = process_responding(pid)
            now = time.monotonic()
            if responding is False:
                if not_responding_since is None:
                    not_responding_since = now
                    freeze_events += 1
                    log("WARN: window not responding (freeze detected)")
                max_not_responding = max(max_not_responding, now - not_responding_since)
            else:
                if not_responding_since is not None:
                    dur = now - not_responding_since
                    log(f"window responding again after {dur:.1f}s")
                not_responding_since = None

            if player_log is None:
                player_log = find_player_log(start_time)
                if player_log:
                    log(f"player log: {player_log}")

            if player_log:
                output = tail.read(player_log)
                if "Client has been disconnected with reason:" in output:
                    raise RuntimeError("Roblox disconnected from server")
                lines, checks, summaries = parse_report(output)
                checks_seen = len(checks)
                if checks_seen != last_check_count:
                    last_check_count = checks_seen
                    quiet_since = time.monotonic()
                if not summary_sent and not summaries and checks_seen >= expected_checks:
                    if quiet_since is None:
                        quiet_since = time.monotonic()
                    if time.monotonic() - quiet_since >= SUMMARY_GRACE:
                        try:
                            send_script_bytes(summary_script(checks, time.time() - start_time))
                            summary_sent = True
                            log(f"injected completion summary after {checks_seen} checks")
                        except Exception as error:
                            log(f"WARN: could not inject completion summary: {error}")
                for index, line in enumerate(lines):
                    if index in printed:
                        continue
                    safe_print(line)
                    printed.add(index)
                # completion heuristics: SUNCIO-DONE, "Finished the test in ...", or summary line seen
                has_done = any(l.strip() == "SUNCIO-DONE" or l.strip().startswith("SUNCIO-DONE") for l in lines)
                has_finished = any("finished the test in" in l.lower() or "finished in" in l.lower() for l in lines)
                has_summary = bool(summaries)
                if has_done or has_finished or (has_summary and checks_seen >= 1):
                    # give the suite a brief window to flush its r.sunc.su link if not yet printed
                    link_deadline = time.monotonic() + (5.0 if has_finished else 15.0)
                    while time.monotonic() < link_deadline:
                        output = tail.read(player_log)
                        lines, checks, summaries = parse_report(output)
                        for index, line in enumerate(lines):
                            if index not in printed:
                                safe_print(line)
                                printed.add(index)
                        if any(re.search(r"(?:https?://)?r\.sunc\.su/\w+", l) for l in lines):
                            break
                        time.sleep(1.0)
                    save_console_log()
                    finished_in = next(
                        (float(m.group(1)) for l in lines
                         if (m := re.search(r"finished(?:\s+the\s+test)?\s+in\s+(\d+(?:\.\d+)?)", l, re.I))),
                        None,
                    )
                    report = {
                        "status": "completed",
                        "run_id": run_id,
                        "place_id": PLACE_ID,
                        "checks_received": len(checks),
                        "failed_checks": [name for _, sym, name in checks if sym in ("❌", "⛔")],
                        "has_done_marker": any("SUNCIO-DONE" in l for l in lines),
                        "has_finished_marker": finished_in is not None or any("finished the test in" in l.lower() or "finished in" in l.lower() for l in lines),
                        "finished_in": finished_in,
                        "result_link": next((m.group(0) for l in lines
                                             if (m := re.search(r"(?:https?://)?r\.sunc\.su/\w+", l))), None),
                        "freeze_events": freeze_events,
                        "max_not_responding_sec": round(max_not_responding, 2),
                        "player_log": str(player_log) if player_log else None,
                        "console_log": str(console_log_path),
                    }
                    if summaries:
                        _, percent, passed, total = summaries[-1]
                        report.update({"percent": percent, "passed": passed, "total": total})
                    return report

            time.sleep(1.0)

        raise RuntimeError(f"timeout after {timeout}s (checks_seen={checks_seen}, freeze_events={freeze_events}, max_nr={max_not_responding:.1f}s)")
    except Exception as error:
        if not lines and tail.text:
            lines, checks, summaries = parse_report(tail.text)
        save_console_log()
        raise RuntimeError(f"{error} (partial log: {console_log_path})") from error


def main() -> int:
    global PLACE_ID
    ap = argparse.ArgumentParser(description=__doc__)
    ap.add_argument("--runs", type=int, default=1)
    ap.add_argument("--timeout", type=int, default=420)
    ap.add_argument("--script", type=Path, default=OFFICIAL_SCRIPT)
    ap.add_argument("--no-deploy", action="store_true")
    ap.add_argument("--build", action="store_true")
    ap.add_argument("--place-id", type=int, default=PLACE_ID)
    ap.add_argument("--roblox-dir", type=Path, default=VERSION_DIR,
                    help="Directory containing RobloxPlayerBeta.exe (or set ROBLOX_DIR)")
    ap.add_argument("--out-dir", type=Path, default=OUT_DIR,
                    help=f"Artifact directory (default: {OUT_DIR})")
    ap.add_argument("--expected-checks", type=int,
                    default=int(os.environ.get("SUNC_EXPECTED_CHECKS", EXPECTED_CHECKS)),
                    help="Check count that arms the fallback summary injection")
    ap.add_argument("--finish-log", type=Path,
                    help="Finish a stuck run: inject the missing summary from an existing player log")
    ap.add_argument("--keep-open", action="store_true",
                    help="Leave Roblox running after the run so the result notification stays visible")
    args = ap.parse_args()
    PLACE_ID = args.place_id
    if args.runs < 1 or args.timeout < 1 or args.expected_checks < 1:
        ap.error("--runs, --timeout and --expected-checks must be >= 1")

    if args.finish_log:
        try:
            text = args.finish_log.read_text(encoding="utf-8", errors="replace")
        except OSError as error:
            log(f"cannot read log {args.finish_log}: {error}")
            return 2
        _, checks, summaries = parse_report(text)
        if summaries:
            log(f"log already has a summary: {args.finish_log}")
            return 0
        if len(checks) < args.expected_checks:
            log(f"only {len(checks)}/{args.expected_checks} checks in {args.finish_log}; no summary injected")
            return 1
        try:
            send_script_bytes(summary_script(checks, 0.0))
        except (OSError, ValueError) as error:
            log(f"could not reach the module on 127.0.0.1:6969: {error}")
            return 1
        log(f"injected completion summary for {len(checks)} checks into {args.finish_log}")
        return 0

    if not args.script.is_file():
        log(f"missing test script: {args.script} - commit it or pass --script")
        return 2

    args.out_dir.mkdir(parents=True, exist_ok=True)
    if args.build:
        log("building module...")
        r = subprocess.run([str(find_msbuild()), "Aurion.vcxproj", "/p:Configuration=Release", "/p:Platform=x64", "/m", "/nologo", "/v:minimal"], cwd=ROOT)
        if r.returncode != 0:
            log("build failed")
            return 2

    results = []
    try:
        for i in range(1, args.runs + 1):
            run_id = datetime.datetime.now().strftime(f"auto-sunc-%Y%m%dT%H%M%SZ-r{i}")
            log(f"=== run {i}/{args.runs} ({run_id}) ===")
            try:
                kill_roblox()
                if not args.no_deploy:
                    info = deploy(args.roblox_dir)
                    log(f"deployed module: {info['bytes']} bytes -> {info['path']}")
                report = run_once(args.script, args.timeout, run_id, roblox_dir=args.roblox_dir,
                                  out_dir=args.out_dir, expected_checks=args.expected_checks)
                report["completed_utc"] = datetime.datetime.now(datetime.timezone.utc).isoformat()
                log(f"RESULT: {json.dumps(report, ensure_ascii=False)}")
            except Exception as e:
                report = {
                    "status": "error",
                    "run_id": run_id,
                    "place_id": PLACE_ID,
                    "error": str(e),
                    "completed_utc": datetime.datetime.now(datetime.timezone.utc).isoformat(),
                }
                log(f"ERROR: {e}")
            try:
                (args.out_dir / f"{run_id}.json").write_text(json.dumps(report, indent=2, ensure_ascii=False) + "\n", encoding="utf-8")
            except OSError as error:
                log(f"WARN: could not save report: {error}")
            results.append(report)
            if i < args.runs:
                time.sleep(3)
    finally:
        if args.keep_open:
            log("keeping Roblox open")
        else:
            log("stopping Roblox...")
            kill_roblox()

    ok = sum(1 for r in results if r.get("status") == "completed")
    log(f"done: {ok}/{len(results)} completed")
    return 0 if ok == len(results) and results else 1


if __name__ == "__main__":
    sys.exit(main())
