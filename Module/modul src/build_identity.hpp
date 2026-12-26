#pragma once

#include "build_watermark.generated.hpp"

#include <cstdint>
#include <string>

namespace BuildIdentity
{
namespace Anchors
{


inline bool Group(int index)
{
    if (index < 0 || index >= 6)
        return false;
    const uint32_t i = static_cast<uint32_t>(index);
    uint32_t value = 0xA5A5F00Du ^ (i * 0x9E3779B9u);
    value = (value ^ AurionWatermark::Parts[index % 8]) * 16777619u + i * 0x45D9F3Bu;
    value = (value ^ AurionWatermark::Parts[(index + 3) % 8]) * 16777619u + (i ^ 0x5A5Au);
    return value == AurionWatermark::GroupChecksum[index];
}

inline bool Entry()
{
    return Group(0) && AurionWatermark::BrandTag == 0x41555249u && AurionWatermark::BuildId[0] != '\0';
}

inline bool Protocol()
{
    return Group(1) && Group(4);
}

inline bool Lua()
{
    return Group(2) && AurionWatermark::BrandId[0] != '\0';
}

inline bool Updater()
{
    return Group(3) && Group(1);
}

inline bool Signature()
{
    return Group(4) && Group(0);
}

inline bool Execution()
{
    return Group(5) && Group(2);
}
}

enum class TrustStatus
{
    Official,
    Unsigned,
    Tampered,
    Degraded,
};

const char* StatusName(TrustStatus status);


void Initialize();



bool IsIntact();

TrustStatus Status();
bool IsOfficial();
bool IsTrusted();



void SetSignatureStatus(TrustStatus status);

const std::string& BuildId();
const std::string& Commit();
const std::string& BrandId();



std::string VersionWithBuild();


uint32_t ProtocolSalt();


std::string Details();
}
