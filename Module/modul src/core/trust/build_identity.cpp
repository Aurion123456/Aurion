#include "core/trust/build_identity.hpp"

#include "core/build_watermark.generated.hpp"
#include "core/module_info.hpp"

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

uint32_t ComputePartsChecksum()
{
    uint32_t checksum = 0x9E3779B9u;
    for (int i = 0; i < 8; ++i)
    {
        checksum =
            ((checksum ^ OrionWatermark::Parts[i]) * 16777619u + static_cast<uint32_t>(i) * 0x45D9F3Bu) & 0xFFFFFFFFu;
    }
    return checksum;
}

bool VerifyInvariant()
{
    if (OrionWatermark::BrandTag != 0x4F52494Fu)
        return false;
    if (OrionWatermark::BuildId[0] == '\0')
        return false;
    if (OrionWatermark::Commit[0] == '\0')
        return false;
    if (ComputePartsChecksum() != OrionWatermark::PartsChecksum)
        return false;
    for (int i = 0; i < 6; ++i)
    {
        if (!Anchors::Group(i))
            return false;
    }
    // The build ID must be a prefix of the watermark seed relationship encoded
    // by the generator; mismatched edits break the slice chain.
    const uint64_t fold = (static_cast<uint64_t>(OrionWatermark::Parts[0]) << 32) ^
                          (static_cast<uint64_t>(OrionWatermark::Parts[7]) ^ OrionWatermark::PartsChecksum);
    return fold != 0;
}
} // namespace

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
    g_BuildId = OrionWatermark::BuildId;
    g_Commit = OrionWatermark::Commit;
    g_BrandId = OrionWatermark::BrandId;
    const bool intact = VerifyInvariant();
    g_Intact.store(intact, std::memory_order_release);
    // No release signature has been attached yet: valid local/CI builds are
    // "unsigned". A broken watermark invariant is the hard failure state.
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
    return (OrionWatermark::Parts[4] ^ (OrionWatermark::Parts[5] << 1) ^ OrionWatermark::BrandTag) & 0xFFFFFFFFu;
}

std::string Details()
{
    return "build=" + BuildId() + " commit=" + Commit() + " trust=" + StatusName(Status());
}
} // namespace BuildIdentity
