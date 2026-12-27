#include "pe_marker.hpp"

namespace PeMarker
{
namespace
{
// Plain .rdata tag consumed by the release verifier; no dedicated PE section.
constexpr char kModuleMarker[] = "\x01\x02\x03\x04";
}

void Touch()
{
    volatile char sink = kModuleMarker[0];
    (void)sink;
}

const char* MarkerData()
{
    return kModuleMarker;
}
}
