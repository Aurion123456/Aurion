# Changelog

All notable changes to Aurion are documented here. Release binaries are published on the [GitHub releases page](https://github.com/Aurion123456/Aurion/releases).

## v1.1.0 — 2026-12-24

### sUNC / executor

- Fixed identity capability handling and CoreGui access at thread identity 6 while preserving capability separation (`gethui`, `setthreadidentity`, `getthreadidentity`, `checkcaller`).
- Repaired sUNC environment and closure checks: `getrenv`, bytecode header validation, debug stack level remapping, `replicatesignal` CastArgs handling, and closure hook/restore paths.
- Stabilized namecall and `require` continuation handling so computed returns and game module loads no longer corrupt results.
- Reduced Instance metamethod hot-path locking and smoothed GC pause cleanup for faster script execution.
- Fixed games that failed to load or hung during instance/module streaming.
- Fixed local decompiler requests so HTTP 400 validation or parse errors retry the remaining key/version candidates instead of stopping early.
- Fixed debug stack level mapping under `hookfunction` dispatchers and `replicatesignal` Instance argument publishing (ProximityPrompt `TriggerEndedActionReplicated` now reaches the server).
- Added diagnostic logging around `getscriptbytecode` and the bytecode fetch paths (offset source, length, header bytes) to isolate the remaining sUNC failures.

### Loader / release

- Updated the Loader, Launcher, manifest, and Module version to `v1.1.0`.
- Pinned Loader payload URLs and the rebuilt `Module.dll` hash to the `v1.1.0` release assets.
- Added existing-thread hijack retry/fallback for `0xC000071C`, staged `Module.dll` error 126 handling, manual-map fallback, and missing-import resilience.
- Updated `SHA256SUMS.txt` with hashes for `Module.dll`, `decompiler.exe`, `AurionLoader.exe`, and `AurionLauncher.exe`.
