
#pragma once
#include <windows.h>






namespace WindowAnim {
inline constexpr UINT_PTR kAnimTimerId = 2;



bool Active();



bool Minimize(HWND hwnd);



bool OnRestore(HWND hwnd);


void OnMinimized(HWND hwnd);

void Tick(HWND hwnd);

void Shutdown(HWND hwnd);
}
