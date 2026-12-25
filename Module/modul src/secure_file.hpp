#pragma once

#include <filesystem>
#include <string>




namespace SecureFile
{
bool ApplyCurrentUserOnlyAcl(const std::filesystem::path& path);
bool WritePrivateFile(const std::filesystem::path& path, const std::string& content);
bool WritePrivateFileAtomic(const std::filesystem::path& path, const std::string& content);
}
