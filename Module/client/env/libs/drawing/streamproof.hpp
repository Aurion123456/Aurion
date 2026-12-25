#pragma once

#include <Windows.h>

#include <atomic>
#include <cstdint>
#include <vector>

namespace Drawing
{
struct Object;

std::atomic<bool>& StreamproofGlobal();

void SetStreamproofEnabled(bool enabled);
bool IsStreamproofEnabled();
void RenderStreamproofOverlay(const std::vector<Object*>& objects, int width, int height, float dpiScale);
void HideStreamproofOverlay();
} // namespace Drawing
