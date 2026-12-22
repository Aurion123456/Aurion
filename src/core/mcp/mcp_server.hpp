#pragma once

#include <cstdint>
#include <string>

// Local Model Context Protocol server (streamable HTTP, JSON-RPC over POST).
//
// Off by default. It follows FeatureGates::McpEnabled(): a watcher thread
// starts the listener when the setting turns on and stops it when it turns
// off. The listener only binds 127.0.0.1, requires a bearer token, and
// rejects requests whose Host header is not a loopback name.
namespace Mcp
{
// Starts the watcher thread. Idempotent.
void Initialize();

// Signals the watcher to stop, joins it, and stops the listener thread.
void Shutdown();

// Stops the listener thread if it is running. Safe to call when already stopped.
void StopServer();

bool IsRunning();
uint16_t Port();
std::string Url();
// Ready-to-paste "claude mcp add ..." command for the running server, or an
// empty string while the server is off.
std::string ClientCommand();
} // namespace Mcp
