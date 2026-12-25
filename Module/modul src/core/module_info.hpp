#pragma once

#include "core/roblox/security/xorstr.hpp"

#ifndef ORION_VERSION
#define ORION_VERSION "1.6.3"
#endif

namespace ModuleInfo
{
// Executor & branding identity
inline const char* ExecutorName = XORSTR_STATIC("Aurion");
inline constexpr const wchar_t* ExecutorNameW = L"Aurion";
inline const char* BrandTitle = XORSTR_STATIC("AURION");
inline constexpr const char* Version = ORION_VERSION;
inline constexpr const char* VersionLabel = "v" ORION_VERSION;

// Roblox client this offset set was dumped against (see offsets/client.hpp).
// VersionGuard compares RobloxPlayerBeta.exe's file version against this value
// before the scheduler initializes the game environment.
inline constexpr const char* SupportedClientVersion = "0.751.0.7511605";
inline constexpr const char* SupportedClientTag = "version-52ce6b53b208434f";

// Build & release artifacts
inline constexpr const char* ModuleAssetName = "Module.dll";
inline constexpr const wchar_t* ModuleFileNameW = L"Module.dll";
inline constexpr const char* ChecksumsAssetName = "SHA256SUMS.txt";

// Auto-update configuration
inline const char* RepoSlug = XORSTR_STATIC("llevel/dihh");
inline const char* AutoUpdateUrl = XORSTR_STATIC("https://api.github.com/repos/llevel/dihh/releases/latest");
inline const char* UpdaterUserAgent = XORSTR_STATIC("Aurion-Updater");

// HTTP identity headers
inline const char* ExecutorUserAgent = XORSTR_STATIC("Aurion/1.0");
inline const char* FingerprintHeader = XORSTR_STATIC("Aurion-Fingerprint");
inline const char* UserIdentifierHeader = XORSTR_STATIC("Aurion-User-Identifier");

// Local services & endpoints
inline constexpr const char* CommHost = "localhost";
inline constexpr const char* CommPort = "9999";

// Environment & paths
inline const char* HiddenGuiName = XORSTR_STATIC("AurionHiddenGui");
inline constexpr const char* WorkspaceSubdir = "workspace";
inline constexpr const char* AutoExecSubdir = "autoexec";
} // namespace ModuleInfo
