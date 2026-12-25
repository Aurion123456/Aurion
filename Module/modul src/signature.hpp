#pragma once

#include <string>

namespace Signature
{
inline constexpr const char* SidecarAssetName = "Module.dll.sig";

struct VerificationResult
{
    bool configured = false;
    bool sidecarFound = false;
    bool valid = false;
    std::string sha256;
    std::string buildId;
    std::string brandId;
    std::string reason;
};


bool ParseSidecar(const std::string& jsonText, std::string& outSha256, std::string& outSignatureHex,
                  std::string& outBuildId, std::string& outBrandId, std::string& outError);



bool VerifyDigestHex(const std::string& sha256Hex, const std::string& signatureHex);


VerificationResult VerifyFileWithSidecar(const std::string& fileBytes, const std::string& sidecarText);



void StartBackgroundVerify();
}
