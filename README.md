<p align="center">
  <img src="assets/logo-mark.png" width="140" alt="Aurion logo">
</p>

<h1 align="center">Aurion Module</h1>

<p align="center">
  Native Luau execution environment, scripting API, overlay UI and diagnostics
  server for the Aurion executor. Ships as <code>Module.dll</code> plus the
  Aurion loader apps.
</p>

<p align="center">
  <a href="https://github.com/Aurion123456/Aurion"><img alt="Repository" src="https://img.shields.io/badge/repo-Aurion123456%2FAurion-2EA043"></a>
  <img alt="Windows" src="https://img.shields.io/badge/platform-Windows%20x64-0078D4">
  <img alt="C++" src="https://img.shields.io/badge/C%2B%2B-20-00599C">
  <img alt="Luau" src="https://img.shields.io/badge/runtime-Luau-1f6feb">
</p>

> **Target client:** `0.751.0.7511605` (`version-52ce6b53b208434f supported`)

---

## What it is

Aurion Module is the payload that runs inside the Roblox client:

- **Luau environment** — full executor API: closures/hooks, signals,
  instances, input, drawing/overlay, filesystem, HTTP, WebSocket, actors.
- **Execution pipeline** — compile off-thread, drain on the game thread,
  PDX1 per-instance control from the loaders, legacy TCP bridge on
  `127.0.0.1:6969` as fallback.
- **Internal UI** — in-game overlay (Insert key): editor with Monaco,
  console, explorer/property bridge, settings.
- **Diagnostics** — MCP HTTP server, structured logging, health checks,
  crash handling.

The loaders (`AurionUI.exe` / `AurionLoader.exe`) inject the local
`Module.dll` / `decompiler.exe` sitting next to the exe — no downloads
when the payloads are present.

## Repository layout

```text
Aurion Module/
├─ Module/                       Module.dll source (client, core, renderer)
│  ├─ client/env/                Environment bootstrap and library registration
│  ├─ core/                      Scheduler, bridge, instances, roblox offsets, trust
│  └─ renderer/                  ImGui renderer, internal UI and overlay
├─ injector/                     AurionUI, AurionLoader and Launcher apps
├─ decompiler/                   Standalone Tovek decompiler CLI
├─ not/                          Smoke checks, script sender, watermark/sign/verify tools + Lua test suites
├─ not/third_party/              Vendored native dependencies
├─ assets/                       README logo and documentation assets
├─ .github/workflows/            CI, clang-format and release workflows
├─ Aurion.vcxproj / Aurion.sln   Visual Studio project
└─ README.md
```

## Build

Requirements: Windows x64, Visual Studio with **Desktop development with C++**,
Python 3 for the build-time generators in `not/`.

| Environment | Toolset |
| --- | --- |
| Default: `v143` | Visual Studio 2022 (project default) |
| `v145` | Visual Studio 2026 — pass `/p:PlatformToolset=v145` |

```powershell
# Build everything (Module.dll + loaders + decompiler) into build\bin\x64\Release\
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64

# VS 2026 only:
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145

# Deterministic smoke checks (43 checks):
python not\ci_smoke.py
```

Outputs always land in the shared folder: `build\bin\x64\Release\`
(`Module.dll`, `AurionUI.exe`, `AurionLoader.exe`, `AurionLauncher.exe`,
`decompiler.exe`).

## Usage

1. Launch Roblox (client `0.751.0.7511605`).
2. Open `AurionUI.exe` (or `AurionLoader.exe`) from `build\bin\x64\Release\`,
   select the running client, **Inject**.
3. Run scripts from the editor (`Run` / `Ctrl+Enter`). Payloads next to the
   exe are used as-is; nothing is downloaded when they are present.

Data locations:

- `%LOCALAPPDATA%\Aurion\` — instance registry, bridge files, tokens, logs.
- `%APPDATA%\Aurion\` — feature gates (`logs.on`, `mcp.on`, `internal-ui.off`, …).
- In-game: **Insert** toggles the internal UI.

## Testing

```powershell
python not\ci_smoke.py            # static + protocol checks (43/43)
python not\auto_sunc.py           # drive the sUNC suite against a running instance
python not\auto_debunc.py         # same for debUNC
python not\send_script.py "print('hello')"
```

## Credits

Built with [OpenCode](https://opencode.ai).
