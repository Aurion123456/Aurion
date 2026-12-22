#pragma once

#include <Windows.h>

#include <string>

// UTF-8 (std::string, what ImGui and the logs speak) and UTF-16 (std::wstring,
// what Win32 path APIs speak) conversions. Invalid input degrades to an empty
// string rather than throwing.
std::string Utf8FromWide(const std::wstring& wide);
std::wstring WideFromUtf8(const std::string& utf8);

// "Access is denied. (error 5)" - system message plus the numeric code so the
// log stays useful on machines with a non-English system locale.
std::string Win32ErrorText(DWORD error_code);

std::string TrimCopy(const std::string& text);
std::wstring FileNameOf(const std::wstring& path);
bool EqualsIgnoreCase(const std::wstring& lhs, const std::wstring& rhs);
bool FileExistsW(const std::wstring& path);
std::wstring ExeDirectory();
bool FormatByteSize(uint64_t bytes, std::string& out);
