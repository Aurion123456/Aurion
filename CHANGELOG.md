sUNC / executor
Fixed yielding builtins (game:HttpGet, wait, GetObjects...) failing with "attempt to yield across metamethod/C-call boundary": the perf wrapper ran every chunk inside xpcall, a non-yieldable C-call boundary; the wrapper now calls the chunk directly and both execution paths use lua_pcallyieldable.
Fixed thread identity capability mapping (setthreadidentity/getthreadidentity): identity 8 keeps the full executor capability word used by checkcaller; lower identities get the engine capability set, with CoreGui bit 25 added at identity 6 so gethui and game:GetService("CoreGui") resolve while capability separation checks still reject forbidden operations; out-of-range/non-finite identities are clamped before use.
Repaired sUNC environment and closure checks: getrenv, checkclosure, shared string metatable handling in setrawmetatable (stops overwriting global engine state and preserves hooked __index/__namecall/__newindex), inactive protos returned as non-callable ProtoProxy userdata, and replicatesignal CastArgs Instance publishing.
Added debug stack level remapping so debug.getstack/debug.setstack/debug.info line up under hookfunction dispatchers, trampolines, and hidden closure frames; inactive prototypes stay introspectable but never execute.
Fixed native __namecall continuation handling so hooked namecall calls no longer report their arguments as return values.
Stabilized require through an executor-only wrapper in the sandbox globals, leaving the shared client require closure untouched so computed returns and game module loads no longer corrupt results.
Repaired getinstances descendant collection and comm channel lookup/connect; fixed WebSocket OnClose delivery.
Fixed firesignal/firetouchinterest touch dispatch so Touched connections run in the caller frame instead of a deferred queue, accepting boolean and numeric begin/end toggles.
Restricted replicatesignal raises to client-raisable whitelisted classes; other classes raise.
Reduced Instance metamethod hot-path locking: scriptable override/callback tracking skips registry and mutex work until a script stores one, ExecutorClosures membership is TLS-cached with epoch invalidation, and thread identity reads reuse a validated region cache.
Smoothed GC pause cleanup: the watchdog sleeps until the earliest pause entry expires and uses a shorter grace/cap so deferred steps stay small on slower machines.
Fixed games that failed to load or hung during instance/module streaming.
Fixed local decompiler requests so HTTP 400 parse or validation errors retry the remaining key/version candidates instead of stopping early.
Added diagnostic logging around getscriptbytecode and the bytecode fetch paths (offset source, length, header bytes) to isolate the remaining sUNC failures.
Fixed getscriptbytecode (and its dumpstring alias) to export the Luau bytecode format version byte as 6, the legacy version expected by the sUNC 2.1.5 check ("Didn't return the correct byte[1]"); Luau accepts versions 3..14 and the payload bytes are untouched, so getscriptclosure and the decompiler keep consuming the raw fetch. sUNC now passes 86/86.
UI / editor
Disabled the internal overlay by default: InternalUI() is now opt-in via %APPDATA%\Aurion\internal-ui.on, so Insert/End/F2 no longer open the panel unless that marker exists.
