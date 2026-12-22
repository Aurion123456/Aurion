#include "core/trust/signature.hpp"

#include "core/diagnostics/health.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/trust/aurion_pubkey.hpp"
#include "core/trust/build_identity.hpp"

#include <Windows.h>

#include <bcrypt.h>
#include <mbedtls/md.h>
#include <mbedtls/pk.h>
#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <thread>

// mbedtls_pk_verify lives in mbedcrypto; the release build links it statically.
#pragma comment(lib, "mbedtls.lib")
#pragma comment(lib, "mbedcrypto.lib")
#pragma comment(lib, "bcrypt.lib")

namespace Signature
{
namespace
{
// Refuse absurd sidecars before handing them to the JSON parser; the real
// sidecar is a few hundred bytes.
constexpr size_t kMaxSidecarBytes = 64 * 1024;
// Refuse modules larger than any real build (current release is ~7.3 MB) so a
// fabricated path/reparse point cannot make verification read unbounded data.
constexpr size_t kMaxModuleBytes = 128ull * 1024ull * 1024ull;

bool HexToBytes(const std::string& hex, std::string& out)
{
    if (hex.empty() || (hex.size() % 2) != 0 || hex.size() > 16 * 1024)
        return false;
    out.clear();
    out.reserve(hex.size() / 2);
    auto nibble = [](char c) -> int
    {
        if (c >= '0' && c <= '9')
            return c - '0';
        if (c >= 'a' && c <= 'f')
            return c - 'a' + 10;
        if (c >= 'A' && c <= 'F')
            return c - 'A' + 10;
        return -1;
    };
    for (size_t i = 0; i < hex.size(); i += 2)
    {
        const int hi = nibble(hex[i]);
        const int lo = nibble(hex[i + 1]);
        if (hi < 0 || lo < 0)
            return false;
        out.push_back(static_cast<char>((hi << 4) | lo));
    }
    return true;
}

std::string BytesToLowerHex(const unsigned char* data, size_t size)
{
    static constexpr char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(size * 2);
    for (size_t i = 0; i < size; ++i)
    {
        out.push_back(kHex[(data[i] >> 4) & 0xF]);
        out.push_back(kHex[data[i] & 0xF]);
    }
    return out;
}

bool Sha256Hex(const std::string& bytes, std::string& outHex)
{
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) != 0)
        return false;

    bool ok = false;
    DWORD hashLen = 0;
    DWORD cbData = 0;
    if (BCryptGetProperty(alg, BCRYPT_HASH_LENGTH, reinterpret_cast<PUCHAR>(&hashLen), sizeof(hashLen), &cbData, 0) == 0 &&
        hashLen == 32 && BCryptCreateHash(alg, &hash, nullptr, 0, nullptr, 0, 0) == 0)
    {
        std::array<unsigned char, 32> digest{};
        // BCryptHashData takes ULONG lengths; bound the input so a huge file
        // fails cleanly instead of truncating the length.
        if (bytes.size() <= 0xFFFFFFFFull &&
            BCryptHashData(hash, reinterpret_cast<PUCHAR>(const_cast<char*>(bytes.data())),
                           static_cast<ULONG>(bytes.size()), 0) == 0 &&
            BCryptFinishHash(hash, digest.data(), static_cast<ULONG>(digest.size()), 0) == 0)
        {
            outHex = BytesToLowerHex(digest.data(), digest.size());
            ok = true;
        }
        BCryptDestroyHash(hash);
    }
    BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

bool ReadWholeFile(const std::filesystem::path& path, std::string& out, size_t maxBytes)
{
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &attr))
        return false;
    // Reject reparse points: a junction could redirect verification to a file
    // an attacker controls while the module runs from elsewhere.
    if ((attr.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0)
        return false;
    const uint64_t size = (static_cast<uint64_t>(attr.nFileSizeHigh) << 32) | attr.nFileSizeLow;
    if (size > maxBytes)
        return false;

    std::ifstream in(path, std::ios::binary);
    if (!in)
        return false;
    out.clear();
    out.resize(static_cast<size_t>(size));
    if (size != 0 && !in.read(out.data(), static_cast<std::streamsize>(size)))
    {
        out.clear();
        return false;
    }
    return true;
}

std::filesystem::path CurrentModulePath()
{
    HMODULE mod = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&CurrentModulePath), &mod) ||
        !mod)
        return {};
    wchar_t buf[MAX_PATH] = {};
    const DWORD len = GetModuleFileNameW(mod, buf, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
        return {};
    return std::filesystem::path(std::wstring(buf, len));
}

bool PublicKeyConfigured()
{
    return AurionTrust::PublicKeyPem[0] != '\0' &&
           std::string(AurionTrust::PublicKeyPem).find("BEGIN PUBLIC KEY") != std::string::npos;
}

std::atomic<bool> g_VerifyStarted{false};

bool Unloading()
{
    return Shared::ModuleUnloading.load(std::memory_order_acquire);
}
} // namespace

bool ParseSidecar(const std::string& jsonText, std::string& outSha256, std::string& outSignatureHex,
                  std::string& outBuildId, std::string& outBrandId, std::string& outError)
{
    if (jsonText.size() > kMaxSidecarBytes)
    {
        outError = "sidecar too large";
        return false;
    }
    try
    {
        const auto doc = nlohmann::json::parse(jsonText);
        if (!doc.is_object())
        {
            outError = "sidecar is not an object";
            return false;
        }
        const std::string algorithm = doc.value("algorithm", "");
        if (algorithm != "ecdsa-p256-sha256")
        {
            outError = "unsupported signature algorithm";
            return false;
        }
        outSha256 = doc.value("sha256", "");
        outSignatureHex = doc.value("signature", "");
        outBuildId = doc.value("build_id", "");
        outBrandId = doc.value("brand_id", "");
        if (outSha256.size() != 64 || outSignatureHex.empty())
        {
            outError = "sidecar missing sha256/signature";
            return false;
        }
        for (char& c : outSha256)
            c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
        return true;
    }
    catch (const std::exception& ex)
    {
        outError = ex.what();
        return false;
    }
}

bool VerifyDigestHex(const std::string& sha256Hex, const std::string& signatureHex)
{
    std::string hashBytes;
    std::string sigBytes;
    if (!HexToBytes(sha256Hex, hashBytes) || hashBytes.size() != 32)
        return false;
    if (!HexToBytes(signatureHex, sigBytes) || sigBytes.empty())
        return false;
    if (!PublicKeyConfigured())
        return false;

    mbedtls_pk_context pk;
    mbedtls_pk_init(&pk);
    const int parseResult = mbedtls_pk_parse_public_key(&pk, reinterpret_cast<const unsigned char*>(AurionTrust::PublicKeyPem),
                                                        std::strlen(AurionTrust::PublicKeyPem) + 1);
    bool ok = false;
    if (parseResult == 0)
    {
        ok = mbedtls_pk_verify(&pk, MBEDTLS_MD_SHA256, reinterpret_cast<const unsigned char*>(hashBytes.data()),
                               hashBytes.size(), reinterpret_cast<const unsigned char*>(sigBytes.data()),
                               sigBytes.size()) == 0;
    }
    mbedtls_pk_free(&pk);
    return ok;
}

VerificationResult VerifyFileWithSidecar(const std::string& fileBytes, const std::string& sidecarText)
{
    VerificationResult result;
    result.configured = PublicKeyConfigured();
    if (!result.configured)
    {
        result.reason = "public key not configured";
        return result;
    }
    if (sidecarText.empty())
    {
        result.reason = "sidecar not found";
        return result;
    }
    result.sidecarFound = true;

    std::string sidecarSha;
    std::string sidecarSig;
    std::string sidecarBuildId;
    std::string sidecarBrandId;
    std::string error;
    if (!ParseSidecar(sidecarText, sidecarSha, sidecarSig, sidecarBuildId, sidecarBrandId, error))
    {
        result.reason = error;
        return result;
    }
    result.buildId = sidecarBuildId;
    result.brandId = sidecarBrandId;
    if (!sidecarBrandId.empty() && sidecarBrandId != BuildIdentity::BrandId())
    {
        result.reason = "brand mismatch";
        return result;
    }

    std::string actualSha;
    if (!Sha256Hex(fileBytes, actualSha))
    {
        result.reason = "sha256 failed";
        return result;
    }
    result.sha256 = actualSha;
    if (actualSha != sidecarSha)
    {
        result.reason = "sha256 mismatch";
        return result;
    }
    if (!VerifyDigestHex(actualSha, sidecarSig))
    {
        result.reason = "signature invalid";
        return result;
    }
    result.valid = true;
    result.reason = "ok";
    return result;
}

void StartBackgroundVerify()
{
    if (g_VerifyStarted.exchange(true, std::memory_order_acq_rel))
        return;
    if (!PublicKeyConfigured())
    {
        BuildIdentity::SetSignatureStatus(BuildIdentity::TrustStatus::Unsigned);
        Health::SetComponent("Signature", true, "unsigned (no public key configured)");
        return;
    }

    try
    {
        std::thread(
            []()
            {
                try
                {
                    if (Unloading())
                        return;
                    if (!BuildIdentity::Anchors::Signature())
                    {
                        LOG_ERROR("Signature", "Watermark signature anchor failed; marking build tampered");
                        BuildIdentity::SetSignatureStatus(BuildIdentity::TrustStatus::Tampered);
                        Health::SetComponent("Signature", false, "watermark signature anchor failed");
                        Health::SetState(Health::State::Degraded, "watermark signature anchor failed");
                        return;
                    }
                    const std::filesystem::path dllPath = CurrentModulePath();
                    if (dllPath.empty())
                    {
                        LOG_WARN("Signature", "Could not resolve active module path for verification");
                        Health::SetComponent("Signature", false, "module path unavailable");
                        return;
                    }
                    if (Unloading())
                        return;

                    // The loader stages Module.dll in its payload cache and renames
                    // it right after injection; the sidecar is not renamed, so the
                    // lookup accepts either name in the same directory.
                    std::string sidecarText;
                    const std::filesystem::path primarySidecar(dllPath.wstring() + L".sig");
                    const std::filesystem::path stagedSidecar = dllPath.parent_path() / L"Module.dll.sig";
                    bool hasSidecar = ReadWholeFile(primarySidecar, sidecarText, kMaxSidecarBytes);
                    if (!hasSidecar && stagedSidecar != primarySidecar)
                        hasSidecar = ReadWholeFile(stagedSidecar, sidecarText, kMaxSidecarBytes);
                    if (Unloading())
                        return;
                    if (!hasSidecar)
                    {
                        LOG_INFO("Signature", "No sidecar signature beside %s; running unsigned",
                                 dllPath.string().c_str());
                        Health::SetComponent("Signature", true, "unsigned (no sidecar)");
                        return;
                    }

                    std::string dllBytes;
                    if (!ReadWholeFile(dllPath, dllBytes, kMaxModuleBytes))
                    {
                        LOG_WARN("Signature", "Could not read module file for verification");
                        Health::SetComponent("Signature", false, "module read failed");
                        return;
                    }
                    if (Unloading())
                        return;

                    const VerificationResult result = VerifyFileWithSidecar(dllBytes, sidecarText);
                    if (Unloading())
                        return;
                    if (!result.valid)
                    {
                        LOG_ERROR("Signature", "Module signature verification failed: %s", result.reason.c_str());
                        BuildIdentity::SetSignatureStatus(BuildIdentity::TrustStatus::Tampered);
                        Health::SetComponent("Signature", false, result.reason);
                        Health::SetState(Health::State::Degraded, "module signature invalid");
                        return;
                    }
                    if (!result.buildId.empty() && result.buildId != BuildIdentity::BuildId())
                    {
                        LOG_ERROR("Signature", "Signature build_id mismatch (sidecar=%s local=%s)", result.buildId.c_str(),
                                  BuildIdentity::BuildId().c_str());
                        BuildIdentity::SetSignatureStatus(BuildIdentity::TrustStatus::Tampered);
                        Health::SetComponent("Signature", false, "signature build id mismatch");
                        Health::SetState(Health::State::Degraded, "signature build id mismatch");
                        return;
                    }
                    LOG_INFO("Signature", "Module release signature verified; official build");
                    BuildIdentity::SetSignatureStatus(BuildIdentity::TrustStatus::Official);
                    Health::SetComponent("Signature", true, "official signature verified");
                }
                catch (...)
                {
                    LOG_ERROR("Signature", "Unhandled exception during module verification");
                    Health::SetComponent("Signature", false, "verification exception");
                }
            })
            .detach();
    }
    catch (...)
    {
        g_VerifyStarted.store(false, std::memory_order_release);
        Health::SetComponent("Signature", false, "verification thread failed to start");
        LOG_ERROR("Signature", "Failed to start background verification thread");
    }
}
} // namespace Signature
