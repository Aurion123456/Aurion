#include "pe_marker.hpp"

#include "build_watermark.generated.hpp"

#pragma section(".aurion", read)
extern "C" __declspec(allocate(".aurion")) const char kAurionSectionMarker[] =
    "\x01\x02\x03\x04";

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
}
