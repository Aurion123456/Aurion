#pragma once

#include <cstddef>
#include <cstdint>

namespace hwid {

bool seed();
bool selftest(uint8_t* base);
uintptr_t wrap_import(const char* symbol, uintptr_t real);
bool is_guid_key_a(const char* name);
bool is_guid_key_w(const wchar_t* name);


bool store_profile_seed(uint32_t value);


const char* seed_mode();


uint32_t derive_seed(const uint8_t* tag, size_t tag_len, const uint8_t* material, size_t mat_len);

void machine_name(uint32_t seed_val, wchar_t* out, size_t cap);

uint32_t volume_serial_for(uint32_t seed_val, const wchar_t* root);


void adapter_mac(uint32_t seed_val, uint32_t if_index, uint8_t* out, size_t len);

uint32_t guid_salt_w(const wchar_t* name);

void spoof_smbios(uint8_t* buf, size_t len, uint32_t seed_val);


void spoof_edid(uint8_t* buf, size_t len, uint32_t seed_val, uint32_t idx);

}
