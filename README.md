# Aurion
version-c1f9d027352b4852 supported (thanks again again to angek0870 :3)

credit : nil(nildadev), 27km(32mms), vinyx(rqxcq), angek(angek0870), Liveplayer19(liveplayer19_yt) and skidding hq server and etc and more and more

Requirements OS: Windows 10 / 11 (x64) IDE / Build Tools: Visual Studio 2022 or 2026 (with Desktop development with C++ workload) Platform Toolset: Default: v143 (Visual Studio 2022, or VS 2026 with the v143 toolset installed). Optional VS 2026 toolset: v145 via /p:PlatformToolset=v145. Version: src/core/module_info.hpp (Aurion_VERSION) is the single source of truth; Aurion.vcxproj and .github/workflows/release.yml read it from there. Override locally with /p:AurionVersion=x.y.z. Windows SDK: 10.0 C++ Standard: C++20 (/std:c++20) Dependencies: All third-party libraries (cpr, curl, imgui, ixwebsocket, luau, mbedtls, nlohmann, psa, tovek, zstd) are already vendored under third_party/ — no separate vcpkg install needed. Build Visual Studio Open Aurion.sln. Select configuration Release and platform x64. Build the solution (Ctrl+Shift+B). MSBuild CLI (Developer PowerShell for VS) msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /m /v:minimal Override the toolset or version when needed:

VS 2026 toolset
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /p:PlatformToolset=v145 /m /v:minimal

Custom version (default comes from module_info.hpp)
msbuild Aurion.sln /p:Configuration=Release /p:Platform=x64 /p:AurionVersion=1.0.0 /m /v:minimal Toolset matrix Environment Toolset Notes Default (Aurion.vcxproj) v143 Visual Studio 2022 and 2026 Build Tools with v143 installed; CI uses this Optional v145 Visual Studio 2026 Build Tools; pass /p:PlatformToolset=v145 Output build/bin/x64/Release/Module.dll build/bin/x64/Release/decompiler.exe Local smoke tests Deterministic checks that need no Roblox process or network access (also run in CI before the build):

python tools/ci_smoke.py Optional live local suite against a running injected client (uses the legacy 127.0.0.1:6969 listener and tests/local_smoke.lua, no external downloads):

python tools/ci_smoke.py --live Live mode writes Aurion_smoke_result.json into the Aurion workspace and prints the JSON report.

Diagnostics & logs The Output tab supports text search, minimum level filtering (Debug+, Info+, Warn+, Error+, Fatal), source filtering, copy, and Export to a timestamped .log file. Logs.log / Logs.prev.log live next to Module.dll (or fall back to %LOCALAPPDATA%\Aurion) when diagnostic logs are enabled. Lifecycle events are written as parseable JSON lines prefixed with [Event] (Loaded, GameInit, Reset, MCP start, MCP stop, Update) with ts_ms, pid, event and detail. Crash logs under %LOCALAPPDATA%\Aurion\Crashlogs include the Aurion version, target client version/tag, active offset RVAs, a concise loaded-module map, registers, exception details and a module-symbolized stack. MCP server (optional) A local Model Context Protocol server lets AI tools such as Claude Code use the running client. It is off by default; turn it on in Settings → General → "MCP server".

Streamable HTTP on 127.0.0.1:38210/mcp (next free port up to 38229), loopback only, bearer-token auth. The token lives in %LOCALAPPDATA%\Aurion\mcp.token and is rotated once per module process; token, info and instance registry files get a current-user-only DACL. Requests are rate limited to 120/sec. Recent requests (method, tool, outcome, status, duration) are kept in a 256-entry audit ring and mirrored to the Output log; read it with get_mcp_audit. "Copy command" in the same settings card copies a ready-made claude mcp add --transport http ... command. Tools: execute_luau, get_console, explorer_get_children, explorer_find, explorer_get_properties, decompile_script, get_game_info, get_api_manifest, set_property, set_attributes, get_health, list_instances, get_dispatch_status, get_mcp_audit, execute_on_instances. Game tools run on the game thread and only answer while a game is loaded; get_health, list_instances, get_dispatch_status and get_mcp_audit work without one. set_property uses a write whitelist and requires confirm=true for sensitive properties; set_attributes requires confirm=true when replacing existing attributes or using reserved names. get_api_manifest lists the executor's Lua functions and library tables, and execute_on_instances dispatches scripts through the multi-instance manager. 






Discord Orion https://discord.gg/jnfH7j5nZS
Discord Aurion https://discord.gg/McSwy6qcc
