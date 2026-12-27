#pragma once

#include "emu_api.hpp"

namespace EmuBridge
{



void Attach(const runtime::emu_api::Api* api);


const runtime::emu_api::Api* Api();

}
