#pragma once

#include <lua.h>

namespace Script
{
// disassemble(func [, "raw"]) -> array of decoded bytecode instructions.
// The default form is "<pc>\t<OPCODE>\t<operands>" strings; "raw" returns
// {op, a, b, c, aux} tables. Only Luau closures are accepted.
int disassemble(lua_State* L);
} // namespace Script
