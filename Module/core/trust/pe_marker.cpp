#include "core/trust/pe_marker.hpp"

#include "core/build_watermark.generated.hpp"

#pragma section(".orion", read)
extern "C" __declspec(allocate(".orion")) const char kOrionSectionMarker[] =
    "ORION|brand=" ORION_BRAND_ID_STR "|build=" ORION_BUILD_ID_STR "|commit=" ORION_COMMIT_STR
    "|src=" ORION_SOURCE_HASH_STR;

namespace PeMarker
{
void Touch()
{
    volatile char sink = kOrionSectionMarker[0];
    (void)sink;
}

const char* MarkerData()
{
    return kOrionSectionMarker;
}
} // namespace PeMarker
