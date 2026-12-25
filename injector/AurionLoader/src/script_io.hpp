#pragma once

#include <Windows.h>

#include <string>

enum class FileKind
{
    LuaScript,
    Dll,
};

// Modal Win32 file pickers. Return false on cancel or dialog error.
bool PickOpenFile(HWND owner, FileKind kind, std::wstring& path);
bool PickSaveFile(HWND owner, FileKind kind, std::wstring& path, const std::wstring& suggested_name);

// UTF-8 text I/O for Lua scripts. Reading strips a UTF-8 BOM; files above
// kMaxScriptReadBytes are refused instead of exhausting memory.
bool ReadTextFileUtf8(const std::wstring& path, std::string& out, std::string& error);
bool WriteTextFileUtf8(const std::wstring& path, const std::string& text, std::string& error);
