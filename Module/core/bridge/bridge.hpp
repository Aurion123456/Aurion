#pragma once

// Loopback JSON bridge used by the external AurionUI.
//
// The module listens on a free port in 6970..6984 (127.0.0.1 only) with a
// random per-process bearer token and writes %LOCALAPPDATA%\Aurion\bridge-<pid>.json
// so the external UI can discover and authenticate against it.
namespace Bridge
{
void Initialize();
bool IsRunning();
unsigned short Port();
} // namespace Bridge
