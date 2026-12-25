#pragma once

namespace FeatureGates
{




bool OthEnabled();

bool RaknetEnabled();


bool NetEnabled();







bool Logs();
bool InternalUI();
bool AutoUpdateEnabled();
bool AutoExecEnabled();

bool McpEnabled();
bool FpsOverlayEnabled();

void SetOthEnabled(bool enabled);
void SetRaknetEnabled(bool enabled);
void SetNetEnabled(bool enabled);
void SetLogsEnabled(bool enabled);
void SetInternalUIEnabled(bool enabled);
void SetAutoUpdateEnabled(bool enabled);
void SetAutoExecEnabled(bool enabled);
void SetMcpEnabled(bool enabled);
void SetFpsOverlayEnabled(bool enabled);
}
