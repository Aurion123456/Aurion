// Custom-drawn pointer cursors for the loader: crisp rounded arrow, I-beam
// and pointing hand rasterised from signed-distance shapes at the system
// cursor size so they stay sharp at high DPI. Created lazily and cached for
// the lifetime of the process.
#pragma once
#include <windows.h>

HCURSOR StyledArrowCursor();
HCURSOR StyledIBeamCursor();
HCURSOR StyledHandCursor();
