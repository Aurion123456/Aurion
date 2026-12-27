



#pragma once

#include <string>
#include <vector>

namespace RuntimeInstall
{

std::wstring RootDirectory();

std::wstring LoaderExePath();
std::wstring ModulePath();
std::wstring DecompilerPath();
std::wstring WorkspaceDirectory();
std::wstring AutoExecuteDirectory();
std::wstring ScriptDirectory();
std::wstring LibraryDirectory();
std::wstring ThemesDirectory();
std::wstring LogsDirectory();
std::wstring PayloadsDirectory();
std::wstring CustomCssPath();




bool EnsureLayout(std::wstring* error = nullptr);



void MigrateLegacy(const std::wstring& legacyExeDir);


std::vector<std::wstring> ListLuaFiles(const std::wstring& directory, size_t limit = 24);
}
