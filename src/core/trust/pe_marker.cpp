#include "core/trust/pe_marker.hpp"

#include "core/build_watermark.generated.hpp"

#pragma section(".aurion", read)
extern "C" __declspec(allocate(".aurion")) const char kAurionSectionMarker[] =
    "AURION|brand=" AURION_BRAND_ID_STR "|build=" AURION_BUILD_ID_STR "|commit=" AURION_COMMIT_STR
    "|src=" AURION_SOURCE_HASH_STR;

namespace PeMarker
{
void Touch()
{
    volatile char sink = kAurionSectionMarker[0];
    (void)sink;
}

const char* MarkerData()
{
    return kAurionSectionMarker;
}
} // namespace PeMarker
