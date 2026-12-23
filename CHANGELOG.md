# Changelog

All notable changes to Aurion are documented here. Release binaries are published on the [GitHub releases page](https://github.com/Aurion123456/Aurion/releases).

## v1.1.0 — 2026-12-24

### sUNC / executor

- Fixed thread identity capability mapping (`setthreadidentity`/`getthreadidentity`): identity 8 keeps the full executor capability word used by `checkcaller`; lower identities get the engine capability set, with CoreGui bit 25 added at identity 6 so `gethui` and `game:GetService("CoreGui")` resolve while capability separation checks still reject forbidden operations; out-of-range/non-finite identities are clamped before use.
- Repaired sUNC environment and closure checks: `getrenv`, `checkclosure`, shared string metatable handling in `setrawmetatable` (stops overwriting global engine state and preserves hooked `__index`/`__namecall`/`__newindex`), inactive protos returned as non-callable ProtoProxy userdata, and `replicatesignal` CastArgs Instance publishing.
- Added debug stack level remapping so `debug.getstack`/`debug.setstack`/`debug.info` line up under `hookfunction` dispatchers, trampolines, and hidden closure frames; inactive prototypes stay introspectable but never execute.
- Fixed native `__namecall` continuation handling so hooked namecall calls no longer report their arguments as return values.
- Stabilized `require` through an executor-only wrapper in the sandbox globals, leaving the shared client `require` closure untouched so computed returns and game module loads no longer corrupt results.
- Repaired `getinstances` descendant collection and comm channel lookup/connect; fixed WebSocket `OnClose` delivery.
- Fixed `firesignal`/`firetouchinterest` touch dispatch so `Touched` connections run in the caller frame instead of a deferred queue, accepting boolean and numeric begin/end toggles.
- Restricted `replicatesignal` raises to client-raisable whitelisted classes; other classes raise.
- Reduced Instance metamethod hot-path locking: scriptable override/callback tracking skips registry and mutex work until a script stores one, `ExecutorClosures` membership is TLS-cached with epoch invalidation, and thread identity reads reuse a validated region cache.
- Smoothed GC pause cleanup: the watchdog sleeps until the earliest pause entry expires and uses a shorter grace/cap so deferred steps stay small on slower machines.
- Fixed games that failed to load or hung during instance/module streaming.
- Fixed local decompiler requests so HTTP 400 parse or validation errors retry the remaining key/version candidates instead of stopping early.
- Added diagnostic logging around `getscriptbytecode` and the bytecode fetch paths (offset source, length, header bytes) to isolate the remaining sUNC failures.

### UI / editor

- Disabled the internal overlay by default: `InternalUI()` is now opt-in via `%APPDATA%\Aurion\internal-ui.on`, so Insert/End/F2 no longer open the panel unless that marker exists.
- Removed the 11 pre-seeded built-in scripts (Infinite Yield, UNC Check, Vuln Test, Unnamed ESP, Myriad, sUNC, Cobalt, Dex, Executor Tester, debUNC, Thoroughtest) that were auto-created in the `Scripts` folder and listed in the Editor's Scripts panel; the panel now lists only scripts saved by the user.

### Loader / release

- Startup now always opens on the Home view; restored script tabs remain available in the tab strip without being focused.
- Moved the Delete/Download Roblox button from the tab toolbar to the Home action row (Launch/Close Roblox stays in the toolbar), and let the Home action row wrap to a second line on narrow windows, giving open tabs more room in the strip.
- Updated the Loader, Launcher, manifest, and Module version to `v1.1.0`.
- Pinned exact `v1.1.0` GitHub release asset URLs for the Loader payloads and the Roblox client archive instead of `latest`, with the rebuilt `Module.dll` size/SHA-256 pin and matching validation for every candidate.
- Switched the Roblox client archive download to the pinned Discord CDN mirror of `version-c1f9d027352b4852.rar` (251 956 237 bytes, SHA-256 `69bd416b72adf1e02a5b2c108e7284b6c4e29ced50b0546cdeb95ac46c2a2671`).
- Added Roblox console redirect: the Loader tails the active player log (`%LOCALAPPDATA%\Roblox\logs\*_Player_*_last.log`, excluding CrashHandler) and mirrors `print`/`warn`/`error` (`[FLog::CreatorOutput|CreatorWarning|CreatorError]`) plus stack traces into the TERMINALS panel with Info/Warn/Error tags, preserving multi-line continuations; pre-existing log history is skipped on startup and the tailer polls every 250 ms without blocking the UI.
- Added existing-thread hijack retry/fallback for `0xC000071C`, exe-directory retry for `ERROR_MOD_NOT_FOUND`, staged `Module.dll` error 126 handling, manual-map fallback, missing-import resilience, and target LastError reporting.
- Updated `SHA256SUMS.txt` with hashes for `Module.dll`, `decompiler.exe`, `AurionLoader.exe`, and `AurionLauncher.exe`.
