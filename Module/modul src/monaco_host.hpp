#pragma once

#include <Windows.h>

#include <string>

namespace module::core::graphics::ui::monaco
{








void EnsureStarted();


bool Ready();



void SetEditorRect(bool active, int x, int y, int w, int h);



void OnWindowMessage(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);




void NotifyGameWindowChanged(HWND game);





bool ContainsScreenPoint(POINT screen);



bool PollText(std::string& out);


void PushText(const std::string& text);



void SetTheme(const std::string& theme_json);

void GetCursor(int& line, int& col);

void Shutdown();
}
