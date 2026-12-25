#pragma once

#include "emu_api.hpp"

namespace EmuBridge
{



void Attach(const aurion::emu_api::Api* api);


const aurion::emu_api::Api* Api();

}
