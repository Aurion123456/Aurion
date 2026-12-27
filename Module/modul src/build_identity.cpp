#include "build_identity.hpp"

#include "build_watermark.generated.hpp"
#include "module_info.hpp"

#include <atomic>
#include <mutex>
#include <string>

namespace BuildIdentity
{
namespace
{
std::atomic<bool> g_Initialized{false};
std::atomic<bool> g_Intact{false};
TrustStatus g_Status = TrustStatus::Unsigned;
std::string g_BuildId;
std::string g_Commit;
std::string g_BrandId;
std::mutex g_Mutex;

std::string DecodeMark(const unsigned char* data)
{
    std::string out;
    if (!data)
        return out;
    constexpr size_t kMaxMarkLength = 256;
    for (size_t i = 0; i < kMaxMarkLength; ++i)
    {
        const unsigned char encoded = data[i];
        if (encoded == BuildMark::kKey)
            break;
        out.push_back(static_cast<char>(encoded ^ BuildMark::kKey));
    }
    return out;
}

uint32_t ComputePartsChecksum()
{
    uint32_t checksum = 0x9E3779B9u;
    for (int i = 0; i < 8; ++i)
    {
        checksum =
            ((checksum ^ BuildMark::Parts[i]) * 16777619u + static_cast<uint32_t>(i) * 0x45D9F3Bu) & 0xFFFFFFFFu;
    }
    return checksum;
}

bool VerifyInvariant()
{
    if (BuildMark::BrandTag != 0x6D2F91C4u)
        return false;
    if (DecodeMark(BuildMark::BuildId).empty())
        return false;
    if (DecodeMark(BuildMark::Commit).empty())
        return false;
    if (ComputePartsChecksum() != BuildMark::PartsChecksum)
        return false;
    for (int i = 0; i < 6; ++i)
    {
        if (!Anchors::Group(i))
            return false;
    }


    const uint64_t fold = (static_cast<uint64_t>(BuildMark::Parts[0]) << 32) ^
                          (static_cast<uint64_t>(BuildMark::Parts[7]) ^ BuildMark::PartsChecksum);
    return fold != 0;
}
}

const char* StatusName(TrustStatus status)
{
    switch (status)
    {
    case TrustStatus::Official:
        return "official";
    case TrustStatus::Unsigned:
        return "unsigned";
    case TrustStatus::Tampered:
        return "tampered";
    case TrustStatus::Degraded:
        return "degraded";
    }
    return "unknown";
}

void Initialize()
{
    std::lock_guard<std::mutex> lock(g_Mutex);
    g_Initialized.store(true, std::memory_order_release);
    g_BuildId = DecodeMark(BuildMark::BuildId);
    g_Commit = DecodeMark(BuildMark::Commit);
    g_BrandId = DecodeMark(BuildMark::BrandId);
    const bool intact = VerifyInvariant();
    g_Intact.store(intact, std::memory_order_release);


    g_Status = intact ? TrustStatus::Unsigned : TrustStatus::Degraded;
}

bool IsIntact()
{
    if (!g_Initialized.load(std::memory_order_acquire))
        Initialize();
    return g_Intact.load(std::memory_order_acquire);
}

TrustStatus Status()
{
    if (!g_Initialized.load(std::memory_order_acquire))
        Initialize();
    std::lock_guard<std::mutex> lock(g_Mutex);
    return g_Status;
}

bool IsOfficial()
{
    return Status() == TrustStatus::Official;
}

bool IsTrusted()
{
    const TrustStatus status = Status();
    return IsIntact() && status != TrustStatus::Tampered && status != TrustStatus::Degraded;
}

void SetSignatureStatus(TrustStatus status)
{
    if (status != TrustStatus::Official && status != TrustStatus::Unsigned && status != TrustStatus::Tampered &&
        status != TrustStatus::Degraded)
        return;
    if (!IsIntact())
    {
        std::lock_guard<std::mutex> lock(g_Mutex);
        g_Status = TrustStatus::Degraded;
        return;
    }
    std::lock_guard<std::mutex> lock(g_Mutex);
    if (g_Status == TrustStatus::Degraded || g_Status == TrustStatus::Tampered)
        return;
    g_Status = status;
}

const std::string& BuildId()
{
    if (!g_Initialized.load(std::memory_order_acquire))
        Initialize();
    std::lock_guard<std::mutex> lock(g_Mutex);
    return g_BuildId;
}

const std::string& Commit()
{
    if (!g_Initialized.load(std::memory_order_acquire))
        Initialize();
    std::lock_guard<std::mutex> lock(g_Mutex);
    return g_Commit;
}

const std::string& BrandId()
{
    if (!g_Initialized.load(std::memory_order_acquire))
        Initialize();
    std::lock_guard<std::mutex> lock(g_Mutex);
    return g_BrandId;
}

std::string VersionWithBuild()
{
    return std::string(ModuleInfo::Version) + "+" + BuildId();
}

uint32_t ProtocolSalt()
{
    return (BuildMark::Parts[4] ^ (BuildMark::Parts[5] << 1) ^ BuildMark::BrandTag) & 0xFFFFFFFFu;
}

std::string Details()
{
    return "build=" + BuildId() + " commit=" + Commit() + " trust=" + StatusName(Status());
}
}
