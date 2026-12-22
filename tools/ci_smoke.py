#!/usr/bin/env python3
"""Deterministic local/CI smoke checks for Aurion (Aurion V1).

Default mode runs without Roblox or network access:
  - version/toolset consistency across module_info.hpp, Aurion.vcxproj, README, release.yml
  - supported client version/tag consistency with offsets/client.hpp and README
  - every built src/**/*.cpp is registered in Aurion.vcxproj
  - local smoke suite exists and contains no network calls
  - send_script.py wire protocol roundtrip against a local mock listener

Optional --live mode sends tests/local_smoke.lua through the module's legacy
port 6969 listener to a running Roblox instance and reads the JSON result from
the Aurion workspace.
"""

from __future__ import annotations

import argparse
import importlib.util
import json
import os
import re
import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
SRC = ROOT / "src"
VCXPROJ = ROOT / "Aurion.vcxproj"
RELEASE_YML = ROOT / ".github" / "workflows" / "release.yml"
README = ROOT / "README.md"
MODULE_INFO = SRC / "core" / "module_info.hpp"
CLIENT_OFFSETS = SRC / "core" / "roblox" / "offsets" / "client.hpp"
LOCAL_SMOKE = ROOT / "tests" / "local_smoke.lua"

# Optional upstream components intentionally not built in this local snapshot.
UNREGISTERED_LOCAL_EXCLUSIONS = {
    "src/core/mcp/mcp_server.cpp",
    "src/core/trust/build_identity.cpp",
    "src/core/trust/pe_marker.cpp",
    "src/core/trust/signature.cpp",
    "src/renderer/ui/monaco_host.cpp",
}

results: list[tuple[bool, str, str]] = []


def record(ok: bool, name: str, detail: str = "") -> None:
    results.append((ok, name, detail))
    label = "PASS" if ok else "FAIL"
    line = f"[{label}] {name}"
    if detail and not ok:
        line += f": {detail}"
    print(line, flush=True)


def check(name: str, condition: bool, detail: str = "") -> bool:
    record(bool(condition), name, "" if condition else detail)
    return bool(condition)


def read_text(path: Path) -> str:
    return path.read_text(encoding="utf-8", errors="replace")


def parse_module_info() -> dict[str, str]:
    text = read_text(MODULE_INFO)
    patterns = {
        "version": r'#define\s+AURION_VERSION\s+"([^"]+)"',
        "client_version": r'SupportedClientVersion\s*=\s*"([^"]+)"',
        "client_tag": r'SupportedClientTag\s*=\s*"([^"]+)"',
    }
    found: dict[str, str] = {}
    for key, pattern in patterns.items():
        match = re.search(pattern, text)
        if match:
            found[key] = match.group(1).strip()
    return found


def static_checks() -> None:
    info = parse_module_info()
    check("module_info.hpp exposes AURION_VERSION", "version" in info, "missing #define AURION_VERSION")
    check("module_info.hpp exposes SupportedClientVersion", "client_version" in info)
    check("module_info.hpp exposes SupportedClientTag", "client_tag" in info)

    vcxproj = read_text(VCXPROJ)
    release = read_text(RELEASE_YML)
    readme = read_text(README)

    toolsets = re.findall(r"<PlatformToolset>([^<]+)</PlatformToolset>", vcxproj)
    unique_toolsets = sorted(set(t.strip() for t in toolsets))
    check(
        "project declares one default toolset",
        len(unique_toolsets) == 1,
        f"found {unique_toolsets}",
    )
    default_toolset = unique_toolsets[0] if len(unique_toolsets) == 1 else ""

    check(
        "project toolset is documented in README",
        bool(default_toolset) and f"Default: `{default_toolset}`" in readme,
        f"expected 'Default: `{default_toolset}`' in README",
    )
    check(
        "release workflow pins v143 toolset for CI",
        "/p:PlatformToolset=v143" in release,
        "release.yml should pass /p:PlatformToolset=v143 for VS 2022 runners",
    )
    check(
        "README documents v143/v145 toolset matrix",
        "`v143`" in readme and "`v145`" in readme,
        "README should list both supported toolsets",
    )

    literal_version = re.search(r"<AurionVersion[^>]*>\s*\d+\.\d+", vcxproj)
    check(
        "project derives AurionVersion from module_info.hpp",
        "module_info.hpp" in vcxproj
        and "AURION_VERSION" in vcxproj
        and literal_version is None,
        "Aurion.vcxproj still contains a hardcoded AurionVersion default",
    )
    if "version" in info:
        version_step = release.split("Resolve dynamic version", 1)[-1].split("Setup Python", 1)[0]
        check(
            "release workflow resolves default version from module_info.hpp",
            "module_info.hpp" in version_step
            and "AURION_VERSION" in version_step
            and 'Get-Content "Aurion.vcxproj"' not in version_step
            and "Get-Content 'Aurion.vcxproj'" not in version_step,
            "release.yml version resolution must read module_info.hpp, not Aurion.vcxproj",
        )
        check(
            "release workflow passes resolved version to MSBuild",
            '/p:AurionVersion="$ver"' in release,
            'release.yml should pass /p:AurionVersion="$ver"',
        )
    check(
        "release workflow runs deterministic smoke checks",
        "python tools/ci_smoke.py" in release,
        "release.yml should run tools/ci_smoke.py before building",
    )

    if "client_version" in info and "client_tag" in info:
        client_text = read_text(CLIENT_OFFSETS)
        head = "\n".join(client_text.splitlines()[:10])
        match = re.search(r"version-([0-9a-fA-F]+)\s*\(([0-9.]+)\)", head)
        check(
            "offsets/client.hpp version matches module_info.hpp",
            bool(match)
            and f"version-{match.group(1)}" == info["client_tag"]
            and match.group(2) == info["client_version"],
            f"client.hpp header did not match {info['client_tag']} ({info['client_version']})",
        )
        check(
            "README advertises supported client tag",
            f"{info['client_tag']} supported" in readme,
            f"README should mention '{info['client_tag']} supported'",
        )

    registered_cpp = {
        match.replace("\\", "/").lower()
        for match in re.findall(r'<Cl(?:Compile|Include) Include="([^"]+)"', vcxproj)
    }
    all_cpp = sorted(
        p.relative_to(ROOT).as_posix()
        for p in SRC.rglob("*.cpp")
        if p.relative_to(ROOT).as_posix() not in UNREGISTERED_LOCAL_EXCLUSIONS
    )
    missing_cpp = [p for p in all_cpp if p.lower() not in registered_cpp]
    check(
        "all built src/**/*.cpp files are registered in Aurion.vcxproj",
        not missing_cpp,
        ", ".join(missing_cpp[:12]),
    )

    diagnostics_dir = SRC / "core" / "diagnostics"
    crash_text = read_text(diagnostics_dir / "crash_handler.cpp")
    check(
        "crash handler writes version and active offset header",
        "ModuleInfo::Version" in crash_text
        and "SupportedClientVersion" in crash_text
        and "active_offsets_rva" in crash_text,
        "crash_handler.cpp should log version, target client and active offsets",
    )
    check(
        "crash handler lists loaded modules",
        "CreateToolhelp32Snapshot" in crash_text and "Module32FirstW" in crash_text,
        "crash_handler.cpp should include a concise module map / DLL list",
    )
    log_text = read_text(diagnostics_dir / "log.cpp")
    check(
        "structured EventLog emitter exists",
        "namespace EventLog" in log_text and "void Emit(" in log_text and "ts_ms" in log_text,
        "log.cpp should emit JSON lifecycle events",
    )
    event_sources = {
        "Loaded": read_text(SRC / "entry.cpp"),
        "GameInit": read_text(SRC / "core" / "scheduler" / "scheduler.cpp"),
        "Reset": read_text(SRC / "core" / "scheduler" / "scheduler.cpp"),
        "Update": read_text(SRC / "core" / "updater" / "updater.cpp"),
    }
    missing_events = [name for name, text in event_sources.items() if f'EventLog::Emit("{name}"' not in text]
    check(
        "lifecycle events emit for Loaded/GameInit/Reset/Update",
        not missing_events,
        "missing EventLog::Emit: " + ", ".join(missing_events),
    )
    ui_text = read_text(SRC / "renderer" / "ui" / "ui.cpp")
    check(
        "Output viewer filters by level and source",
        "##log_level" in ui_text and "##log_source" in ui_text and "matches_log_filter" in ui_text,
        "ui.cpp should filter log entries by level and source",
    )
    check(
        "Output viewer exports .log files",
        "##log_export" in ui_text and "aurion_log_" in ui_text and "Log Files (*.log)" in ui_text,
        "ui.cpp should export filtered output to a .log file",
    )

    execution_text = read_text(SRC / "core" / "execution" / "execution.cpp")
    misc_text = read_text(SRC / "client" / "env" / "libs" / "misc" / "misc.cpp")
    check(
        "Lua surface exposes getperf with timing/memory fields",
        "LuaGetPerf" in execution_text
        and "LuaGetPerfHistory" in execution_text
        and "getperf" in misc_text
        and "getperf_history" in misc_text
        and all(
            field in execution_text
            for field in ("compile_ms", "bytecode_bytes", "execute_ms", "yields", "memory_bytes", "cache_hit")
        ),
        "execution.cpp/misc.cpp should instrument and expose getperf()/getperf_history()",
    )
    check(
        "API metadata table includes signatures and descriptions",
        "__aurion_api_meta" in misc_text
        and "kApiMeta" in misc_text
        and "__orion_api_meta" not in misc_text
        and "signature" in misc_text
        and "description" in misc_text,
        "misc.cpp should expose __aurion_api_meta with signature/description metadata",
    )
    check(
        "API manifest documents library tables",
        all(
            marker in misc_text
            for marker in (
                '{"crypt.hash"',
                '{"cache.replace"',
                '{"debug.getupvalues"',
                '{"Regex.Escape"',
                '{"http.http_request"',
                '{"oth.replace_hook"',
                '{"raknet.add_send_hook"',
                '{"bit.bswap"',
            )
        ),
        "metadata should cover crypt/cache/debug/Regex/http/oth/raknet/bit members",
    )
    serializer_text = read_text(SRC / "client" / "env" / "libs" / "misc" / "rbxl_serializer.inl")
    config_text = read_text(SRC / "core" / "saveinstance_config.hpp")
    check(
        "saveinstance supports explicit rbxl/rbxmx format",
        "outputFormat" in misc_text
        and "rbxmx" in misc_text
        and "normalize_output_extension" in misc_text
        and "outputFormat" in config_text
        and "Model format" in ui_text,
        "saveinstance should honor OutputFormat and UI config",
    )
    check(
        "saveinstance has root checkpoint resume",
        "checkpointPath" in serializer_text
        and "rbxl_try_resume" in serializer_text
        and "rbxl_write_checkpoint" in serializer_text
        and "checkpoint.json" in serializer_text
        and "checkpoint_key" in serializer_text
        and "checkpointKey" in misc_text
        and "checkpointRelativePath" in misc_text
        and "Resume checkpoint" in ui_text
        and "g_saveActive" in misc_text,
        "serializer should persist and restore root-level checkpoints with a stable key",
    )
    execution_text = read_text(SRC / "core" / "execution" / "execution.cpp")
    check(
        "getperf cleans up completed and failed runs",
        "xpcall" in execution_text
        and "DiscardPendingCompile" in execution_text
        and "ResetPerfState" in execution_text
        and "ResetPerfState" in read_text(SRC / "core" / "scheduler" / "scheduler.cpp"),
        "perf wrapper should end on error and reset state cleanly",
    )

    check("local smoke Lua test exists", LOCAL_SMOKE.is_file(), str(LOCAL_SMOKE))
    if LOCAL_SMOKE.is_file():
        smoke_text = read_text(LOCAL_SMOKE)
        check(
            "local smoke Lua test has no network calls",
            "HttpGet" not in smoke_text
            and "http://" not in smoke_text
            and "https://" not in smoke_text
            and "request(" not in smoke_text,
            "local_smoke.lua must stay deterministic and offline",
        )
        for needle in ("crypt.hash", "base64encode", "writefile", "hookfunction", "getinstances"):
            check(f"local smoke covers {needle}", needle in smoke_text)

    protocol_roundtrip()


def protocol_roundtrip() -> None:
    send_script_path = ROOT / "tools" / "send_script.py"
    if not send_script_path.is_file():
        record(False, "send_script.py present", str(send_script_path))
        return
    spec = importlib.util.spec_from_file_location("Aurion_send_script", send_script_path)
    module = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(module)

    token = b"0123456789abcdef0123456789abcdef"
    payload = b"print('Aurion-smoke')"
    server = socket.socket(socket.AF_INET, socket.SOCK_STREAM)
    server.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
    server.bind(("127.0.0.1", 0))
    server.listen(1)
    port = server.getsockname()[1]
    received = bytearray()
    errors: list[str] = []

    def accept_and_read() -> None:
        try:
            server.settimeout(3.0)
            conn, _ = server.accept()
            with conn:
                while len(received) < 32 + 4 + len(payload):
                    chunk = conn.recv(4096)
                    if not chunk:
                        break
                    received.extend(chunk)
        except OSError as error:
            errors.append(str(error))
        finally:
            server.close()

    thread = threading.Thread(target=accept_and_read, daemon=True)
    thread.start()
    try:
        module.send(payload.decode("utf-8"), port=port, timeout=2.0, token=token)
    except SystemExit as error:
        errors.append(str(error))
    thread.join(timeout=4.0)

    expected = token + len(payload).to_bytes(4, "big") + payload
    check(
        "send_script protocol roundtrip",
        not errors and bytes(received) == expected,
        errors[0] if errors else f"received {len(received)}/{len(expected)} bytes",
    )


def find_workspace_candidates() -> list[Path]:
    candidates: list[Path] = []
    override = os.environ.get("AURION_WORKSPACE", "").strip()
    if override:
        candidates.append(Path(override).expanduser())
    local = os.environ.get("LOCALAPPDATA", "")
    if local:
        candidates.append(Path(local) / "Roblox" / "Versions" / "RobloxStudioBetadata" / "Workspace")
    try:
        completed = subprocess.run(
            [
                "powershell.exe",
                "-NoProfile",
                "-NonInteractive",
                "-Command",
                "(Get-Process RobloxPlayerBeta -ErrorAction SilentlyContinue | Select-Object -First 1 -ExpandProperty Path)",
            ],
            capture_output=True,
            text=True,
            timeout=10,
        )
        exe = completed.stdout.strip()
        if exe:
            # entry.cpp: module dir is the Roblox version dir; root is its parent
            # Versions folder plus RobloxStudioBetadata, then Workspace.
            roblox_dir = Path(exe).parent
            candidates.append(roblox_dir.parent / "RobloxStudioBetadata" / "Workspace")
    except (OSError, subprocess.SubprocessError):
        pass
    unique: list[Path] = []
    for path in candidates:
        if path not in unique:
            unique.append(path)
    return unique


def live_smoke(timeout: float) -> int:
    if not LOCAL_SMOKE.is_file():
        print(f"local smoke script missing: {LOCAL_SMOKE}", file=sys.stderr)
        return 1
    send_script_path = ROOT / "tools" / "send_script.py"
    spec = importlib.util.spec_from_file_location("Aurion_send_script", send_script_path)
    module = importlib.util.module_from_spec(spec)
    assert spec and spec.loader
    spec.loader.exec_module(module)

    workspaces = find_workspace_candidates()
    for workspace in workspaces:
        result_path = workspace / "Aurion_smoke_result.json"
        try:
            result_path.unlink()
        except OSError:
            pass

    try:
        module.send(read_text(LOCAL_SMOKE), timeout=5.0)
    except SystemExit as error:
        print(f"failed to send smoke script: {error}", file=sys.stderr)
        return 1
    print("sent tests/local_smoke.lua; waiting for result...", flush=True)

    deadline = time.time() + timeout
    result_path: Path | None = None
    while time.time() < deadline:
        for workspace in workspaces:
            candidate = workspace / "Aurion_smoke_result.json"
            if candidate.is_file():
                result_path = candidate
                break
        if result_path:
            break
        time.sleep(0.25)

    if not result_path:
        checked = ", ".join(str(w) for w in workspaces) or "(no workspace candidates)"
        print(f"timed out waiting for Aurion_smoke_result.json; checked: {checked}", file=sys.stderr)
        return 1

    report = json.loads(read_text(result_path))
    print(json.dumps(report, indent=2))
    return 0 if report.get("ok") else 1


def main() -> int:
    parser = argparse.ArgumentParser(description="Aurion deterministic smoke checks")
    parser.add_argument("--live", action="store_true", help="send tests/local_smoke.lua to a running instance")
    parser.add_argument("--timeout", type=float, default=30.0, help="live result timeout in seconds")
    args = parser.parse_args()

    if args.live:
        return live_smoke(args.timeout)

    static_checks()
    failed = [item for item in results if not item[0]]
    print(f"\n{len(results) - len(failed)}/{len(results)} checks passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
