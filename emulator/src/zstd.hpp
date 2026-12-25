#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace zstd {



bool decompress(const uint8_t* src, size_t src_len, std::vector<uint8_t>& out, size_t expected_size = 0);

}
