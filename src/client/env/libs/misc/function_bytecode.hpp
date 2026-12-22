#pragma once

#include <lua.h>

#include <string>

namespace Miscellaneous
{
// Serialises the live Lua closure at stack index into a standalone Luau
// bytecode chunk (version 14, typesversion 3) whose opcodes are plain real
// Luau opcodes, ready for Tovek's key-1 decoder. C closures and unreadable
// prototype trees are rejected with a message instead of a partial chunk.
bool SerializeFunctionBytecode(lua_State* L, int index, std::string& out, std::string& error);
} // namespace Miscellaneous
