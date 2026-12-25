// Installed layout under %LOCALAPPDATA%\Aurion.
// The launcher installs every app file and folder here; the loader reads and
// writes user data (sessions, scripts, autoexecute, themes, logs, payloads)
// from the same tree so running from the zip or the install dir behaves alike.
#pragma once

#include <string>
#include <vector>

namespace AurionInstall
{
// %LOCALAPPDATA%\Aurion, or AURION_INSTALL_DIR when set (tests / portable runs).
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

// Creates the folder tree, seeds first-run sample files without overwriting
// user files, and ensures custom.css exists. Returns false and fills error on
// the first failing directory/file operation.
bool EnsureLayout(std::wstring* error = nullptr);

// Copies legacy session/theme files from the old exe-adjacent workspace into
// the install tree when the destination file does not already exist.
void MigrateLegacy(const std::wstring& legacyExeDir);

// Lists *.lua files directly inside directory, sorted by name, bounded by limit.
std::vector<std::wstring> ListLuaFiles(const std::wstring& directory, size_t limit = 24);
} // namespace AurionInstall
