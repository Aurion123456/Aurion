#pragma once

#include <Windows.h>

#include <string>




std::string Utf8FromWide(const std::wstring& wide);
std::wstring WideFromUtf8(const std::string& utf8);



std::string Win32ErrorText(DWORD error_code);

std::string TrimCopy(const std::string& text);
std::wstring FileNameOf(const std::wstring& path);
bool EqualsIgnoreCase(const std::wstring& lhs, const std::wstring& rhs);
bool FileExistsW(const std::wstring& path);
std::wstring ExeDirectory();
bool FormatByteSize(uint64_t bytes, std::string& out);
