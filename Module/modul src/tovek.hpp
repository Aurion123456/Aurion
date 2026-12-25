#pragma once

#include <string>
#include <unordered_map>

namespace Miscellaneous
{
namespace Tovek
{


inline constexpr unsigned kEncodeKey = 203;

inline constexpr unsigned char kMinVersion = 4;
inline constexpr unsigned char kMaxVersion = 14;








std::string Request(const std::string& bytecode, const std::string& scriptName, int& status,
                    const std::unordered_map<std::string, std::string>& extraHeaders = {});
}
}
