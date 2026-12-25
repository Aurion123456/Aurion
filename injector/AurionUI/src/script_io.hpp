#pragma once

#include <Windows.h>

#include <string>

enum class FileKind
{
    LuaScript,
    Dll,
};


bool PickOpenFile(HWND owner, FileKind kind, std::wstring& path);
bool PickSaveFile(HWND owner, FileKind kind, std::wstring& path, const std::wstring& suggested_name);



bool ReadTextFileUtf8(const std::wstring& path, std::string& out, std::string& error);
bool WriteTextFileUtf8(const std::wstring& path, const std::string& text, std::string& error);
