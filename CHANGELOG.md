# Changelog

All notable changes to Aurion are documented here. Release binaries for `v1.0.9` are published on the [GitHub release page](https://github.com/Aurion123456/Aurion/releases/tag/v1.0.9).

## v1.0.9 — 2026-12-23

### sUNC / executor fixes

- Fixed identity capability handling and CoreGui access at thread identity 6 while preserving capability separation (`gethui`, `setthreadidentity`, `getthreadidentity`, `checkcaller`).
- Repaired sUNC environment and closure checks: `getrenv`, bytecode header validation, debug stack level remapping, `replicatesignal` CastArgs handling, and closure hook/restore paths.
- Stabilized namecall and `require` continuation handling so computed returns and game module loads no longer corrupt results.
- Reduced Instance metamethod hot-path locking and smoothed GC pause cleanup for faster script execution.

### Loader / release

- Loader pins updated to the rebuilt `Module.dll` artifact and exact `v1.0.9` release asset URLs.
- Added existing-thread hijack retry/fallback for `0xC000071C`, staged `Module.dll` error 126 handling, manual-map fallback, and missing-import resilience.
- Updated `SHA256SUMS.txt` with hashes for `Module.dll`, `decompiler.exe`, `AurionLoader.exe`, and `AurionLauncher.exe`.

### Earlier v1.0.9 changes

- API compatibility update, net hooks, loader Discord button.
- Loader shell and UI polish: rounded shell borders, Lucide window controls, corrected Discord mark, 120Hz startup frames, centered Aurion mark, minimal flat-grey loader, opaque simple-grey shell and menus.
- Removed Auto Execute and Files sections from the Explorer sidebar.
- Launcher installs itself into the Aurion root; launcher button label and tilted Roblox mark fixes.
- Tovek v3-beta integration and runtime cleanup.
- Loader UI audit fixes for themes, versions, accounts, and shell polish.

## v1.0.7 — 2026-12-21

- Release v1.0.7: audit fixes across loader, MCP, trust, and scheduler.

## v1.0.6 — 2026-12-20

- Release v1.0.6: MCP initialization, messagebox, and loader corner fixes.
