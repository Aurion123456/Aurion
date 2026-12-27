#pragma once

#include "emu_api.hpp"

namespace emu_control {



const runtime::emu_api::Api* api();




bool attach(void* module);

}
