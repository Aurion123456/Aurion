#pragma once

#include <cstddef>
#include <cstdint>

namespace module_trust {

constexpr uint32_t MAX_SLOTS = 8;


bool try_claim(uint32_t count);
uint32_t claimed();
void reset();



bool allowed(const wchar_t* path);


void watch(void* module, const wchar_t* path);


void stop();


bool parse_pins(const wchar_t* text, size_t len, uint8_t (*out)[32], size_t cap, size_t& count);


bool hash_module_memory(uintptr_t base, size_t size, uint8_t out[32]);
bool module_permissions_clean(uintptr_t base, size_t size);

}
