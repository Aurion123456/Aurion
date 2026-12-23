#pragma once

namespace FeatureGates
{

// Marker files live under %APPDATA%\Aurion. Disabled libraries are skipped when
// an environment is created; changing a marker takes effect on next inject /
// teleport, not by unloading an already-running script's library.
bool OthEnabled();
bool RaknetEnabled();
// Opt-in packet API: enabled only when %APPDATA%\Aurion\net.on exists.
// Checked when the environment is created; toggling requires a rejoin.
bool NetEnabled();

// Runtime gates polled from a cached marker check (at most twice a second):
// Logs() follows %APPDATA%\Aurion\logs.on, AutoUpdateEnabled() follows
// auto-update.on, AutoExecEnabled() is on by default unless autoexec.off is
// present, while InternalUI() is off by default and enabled only when
// %APPDATA%\Aurion\internal-ui.on is present (Insert/End/F2 stay inert).
bool Logs();
bool InternalUI();
bool AutoUpdateEnabled();
bool AutoExecEnabled();
// Off by default; enabled by %APPDATA%\Aurion\mcp.on written by the Loader.
bool McpEnabled();

void SetOthEnabled(bool enabled);
void SetRaknetEnabled(bool enabled);
void SetLogsEnabled(bool enabled);
void SetInternalUIEnabled(bool enabled);
void SetAutoUpdateEnabled(bool enabled);
void SetAutoExecEnabled(bool enabled);
void SetMcpEnabled(bool enabled);
} // namespace FeatureGates
