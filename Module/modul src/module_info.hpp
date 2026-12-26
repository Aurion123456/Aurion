#pragma once

#include "xorstr.hpp"

#ifndef AURION_VERSION
#define AURION_VERSION "1.6.3"
#endif

namespace ModuleInfo
{

inline const char* ExecutorName = XORSTR_STATIC("Aurion");
inline constexpr const wchar_t* ExecutorNameW = L"Aurion";
inline const char* IdentifyExecutorName = XORSTR_STATIC("");
inline const char* BrandTitle = XORSTR_STATIC("AURION");
inline constexpr const char* Version = AURION_VERSION;
inline constexpr const char* VersionLabel = "v" AURION_VERSION;




inline constexpr const char* SupportedClientVersion = "0.751.0.7511605";
inline constexpr const char* SupportedClientTag = "version-52ce6b53b208434f";


inline constexpr const char* ModuleAssetName = "Module.dll";
inline constexpr const wchar_t* ModuleFileNameW = L"Module.dll";
inline constexpr const char* ChecksumsAssetName = "SHA256SUMS.txt";


inline const char* RepoSlug = XORSTR_STATIC("llevel/dihh");
inline const char* AutoUpdateUrl = XORSTR_STATIC("https://api.github.com/repos/llevel/dihh/releases/latest");
inline const char* UpdaterUserAgent = XORSTR_STATIC("Updater");


inline const char* ExecutorUserAgent = XORSTR_STATIC("1.0");
inline const char* FingerprintHeader = XORSTR_STATIC("Aurion-Fingerprint");
inline const char* UserIdentifierHeader = XORSTR_STATIC("Aurion-User-Identifier");


inline constexpr const char* CommHost = "127.0.0.1";
inline constexpr const char* CommPort = "7799";


inline const char* HiddenGuiName = XORSTR_STATIC("HiddenGui");
inline constexpr const char* WorkspaceSubdir = "workspace";
inline constexpr const char* AutoExecSubdir = "autoexec";
}
