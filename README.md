very thx to nil(nildadev), 27km(32mms), vinyx(rqxcq), angek(angek0870), Liveplayer19(liveplayer19_yt) and skidding hq server and etc and more and more

version-c1f9d027352b4852 supported (thanks again again to angek0870 :3)

credit : nil(nildadev), 27km(32mms), vinyx(rqxcq), angek(angek0870), Liveplayer19(liveplayer19_yt) and skidding hq server and etc and more and more

Requirements

- **OS:** Windows 10 / 11 (x64)
- **IDE / Build Tools:** Visual Studio 2022 or 2026 (with **Desktop development with C++** workload)
- **Platform Toolset:** Default: `v145` (Visual Studio 2026, default in `Aurion.vcxproj`). Optional VS 2022 toolset: `v143` via `/p:PlatformToolset=v143` (used by CI).
- **Version:** `src/core/module_info.hpp` (`AURION_VERSION`) is the single source of truth; `Aurion.vcxproj` and `.github/workflows/release.yml` read it from there. Override locally with `/p:AurionVersion=x.y.z`.
- **Windows SDK:** `10.0`
- **C++ Standard:** C++20 (`/std:c++20`)
- **Dependencies:** All third-party libraries (`cpr`, `curl`, `imgui`, `ixwebsocket`, `luau`, `mbedtls`, `nlohmann`, `psa`, `tovek`, `zstd`) are already vendored under `third_party/` — no separate `vcpkg` install needed.

Build

Visual Studio
1. Open `Aurion.sln`.
2. Select configuration **`Release`** and platform **`x64`**.
3. Build the solution (`Ctrl+Shift+B`).

MSBuild CLI (Developer PowerShell for VS)

```powershell
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /m /v:minimal
```

Override the toolset or version when needed:

VS 2022 toolset

```powershell
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v143 /m /v:minimal
```

Custom version (default comes from module_info.hpp)

```powershell
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /p:AurionVersion=1.0.4 /m /v:minimal
```

Toolset matrix

| Environment | Toolset | Notes |
|---|---|---|
| Default (`Aurion.vcxproj`) | `v145` | Visual Studio 2026 Build Tools |
| Optional | `v143` | Visual Studio 2022; CI passes `/p:PlatformToolset=v143` |

Output
- `build/bin/x64/Release/Module.dll`
- `build/bin/x64/Release/AurionLoader.exe`
- `build/bin/x64/Release/AurionLauncher.exe`
- `build/bin/x64/Release/decompiler.exe`

Install / launch

Run `AurionLauncher.exe` from the folder containing the release files. It installs the full layout into `%LOCALAPPDATA%\Aurion` (`workspace`, `autoexecute`, `script`, `library`, `themes`, `logs`, `payloads`, the app binaries, `custom.css`, seed scripts, and `install.json`), migrates an existing portable `workspace`/`custom.css`/`themes` without overwriting user data, and starts `AurionLoader.exe`. Pass `--install-only` to set up the files without launching; set `AURION_INSTALL_DIR` to override the install root.

Local smoke tests

Deterministic checks that need no Roblox process or network access (also run in CI before the build):

```powershell
python tools/ci_smoke.py
```

Optional live local suite against a running injected client (uses the legacy `127.0.0.1:6969` listener and `tests/local_smoke.lua`, no external downloads):

```powershell
python tools/ci_smoke.py --live
```

Live mode writes `Aurion_smoke_result.json` into the Aurion workspace and prints the JSON report.

Diagnostics & logs

- The Output tab supports text search, minimum level filtering (`Debug+`, `Info+`, `Warn+`, `Error+`, `Fatal`), source filtering, copy, and **Export** to a timestamped `.log` file.
- `Logs.log` / `Logs.prev.log` live next to `Module.dll` (or fall back to `%LOCALAPPDATA%\Aurion`) when diagnostic logs are enabled. Lifecycle events are written as parseable JSON lines prefixed with `[Event] ` (`Loaded`, `GameInit`, `Reset`, `Update`) with `ts_ms`, `pid`, `event` and `detail`.
- Crash logs under `%LOCALAPPDATA%\Aurion\Crashlogs` include the Aurion V1 version, target client version/tag, active offset RVAs, a concise loaded-module map, registers, exception details and a module-symbolized stack.




Discord:Aurion https://discord.gg/gqhpfQ75B

Discord:Aurion https://discord.gg/VhEgTNwH4
