#include "client/env/libs/misc/function_bytecode.hpp"

#include "core/roblox/offsets/update.hpp"

#include <Luau/Bytecode.h>
#include <Luau/BytecodeUtils.h>
#include <lapi.h>
#include <lobject.h>

#include <Windows.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <limits>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace Miscellaneous
{
namespace
{
// Live prototype trees are far below these; the ceilings only stop a
// corrupted header from turning the walk into an unbounded read.
constexpr size_t kMaxProtos = 4096;
constexpr int kMaxCodeWords = 1 << 22;
constexpr int kMaxConstants = 1 << 20;
constexpr int kMaxLocals = 1 << 20;
constexpr int kMaxUpvalues = 1 << 16;
constexpr size_t kMaxStringBytes = 16u << 20;
constexpr size_t kMaxTotalStringBytes = 64u << 20;
constexpr unsigned kMaxStrings = 1u << 20;
constexpr unsigned kMaxTableNodes = 32;
constexpr unsigned char kEmitVersion = 14;
constexpr unsigned char kEmitTypesVersion = 3;
// Tovek v3-beta understands opcodes 0..=89 (through LOP_FASTPCALL). The live
// Luau header also defines experimental class opcodes above that range.
constexpr uint8_t kMaxTovekOpcode = 90;
constexpr uint32_t kInvalidProtoId = (std::numeric_limits<uint32_t>::max)();

bool ReadableRange(const void* ptr, size_t size)
{
    if (size == 0)
        return true;
    if (!ptr)
        return false;
    const uintptr_t start = reinterpret_cast<uintptr_t>(ptr);
    if (start < 0x10000 || start > 0x7FFFFFFFFFFF)
        return false;
    if (start + size < start)
        return false;
    uintptr_t cursor = start;
    uintptr_t remaining = size;
    while (remaining > 0)
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<void*>(cursor), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
            return false;
        const uintptr_t regionStart = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        if (cursor < regionStart || cursor >= regionStart + mbi.RegionSize)
            return false;
        const uintptr_t available = regionStart + mbi.RegionSize - cursor;
        if (available >= remaining)
            break;
        cursor += available;
        remaining -= available;
    }
    return true;
}

bool SafeCopy(const void* src, void* dst, size_t size)
{
    if (size == 0)
        return true;
    if (!ReadableRange(src, size) || !dst)
        return false;
    __try
    {
        std::memcpy(dst, src, size);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

struct ProtoHeader
{
    uint8_t is_vararg = 0;
    uint8_t maxstacksize = 0;
    uint8_t nups = 0;
    uint8_t flags = 0;
    uint8_t numparams = 0;
    Proto** children = nullptr;
    TValue* constants = nullptr;
    Instruction* code = nullptr;
    TString* debugname = nullptr;
    LocVar* locvars = nullptr;
    TString** upvalues = nullptr;
    int sizecode = 0;
    int sizek = 0;
    int sizep = 0;
    int sizelocvars = 0;
    int sizeupvalues = 0;
    int linedefined = 0;
    uint64_t cost = 0;
};

bool ReadProtoHeader(const Proto* proto, ProtoHeader& out)
{
    if (!proto || !ReadableRange(proto, sizeof(Proto)))
        return false;
    __try
    {
        out.is_vararg = proto->is_vararg;
        out.maxstacksize = proto->maxstacksize;
        out.nups = proto->nups;
        out.flags = proto->flags;
        out.numparams = proto->numparams;
        out.children = proto->p;
        out.constants = proto->k;
        out.code = proto->code;
        out.debugname = proto->debugname;
        out.locvars = proto->locvars;
        out.upvalues = proto->upvalues;
        out.sizecode = proto->sizecode;
        out.sizek = proto->sizek;
        out.sizep = proto->sizep;
        out.sizelocvars = proto->sizelocvars;
        out.sizeupvalues = proto->sizeupvalues;
        out.linedefined = proto->linedefined;
        out.cost = proto->cost;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

struct ClosureHeader
{
    uint8_t isC = 0;
    Proto* proto = nullptr;
};

bool ReadClosureHeader(const Closure* closure, ClosureHeader& out)
{
    if (!closure || !ReadableRange(closure, sizeof(Closure)))
        return false;
    __try
    {
        out.isC = closure->isC;
        out.proto = closure->isC ? nullptr : closure->l.p;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool ReadTStringRaw(const TString* str, const char*& data, uint32_t& length)
{
    data = nullptr;
    length = 0;
    // TString header ends at data[1]; checking data after reading length
    // covers the tail bytes too.
    if (!str || !ReadableRange(str, offsetof(TString, data)))
        return false;
    __try
    {
        length = str->len;
        data = str->data;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
    if (length > kMaxStringBytes || !ReadableRange(data, length))
        return false;
    return true;
}

bool ReadTableHeader(const LuaTable* table, uint8_t& lsizenode, int& sizearray, LuaNode*& node)
{
    lsizenode = 0;
    sizearray = 0;
    node = nullptr;
    if (!table || !ReadableRange(table, sizeof(LuaTable)))
        return false;
    __try
    {
        lsizenode = table->lsizenode;
        sizearray = table->sizearray;
        node = table->node;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
    return true;
}

struct WireOpcodeTable
{
    bool valid = false;
    uint8_t reverse[256] = {};
};

bool BuildWireOpcodeTable(WireOpcodeTable& out)
{
    uint8_t table[256];
    if (!SafeCopy(reinterpret_cast<const void*>(Offsets::OpcodeLookupTable), table, sizeof(table)))
        return false;

    // The client's BytecodeEncoder indexes this table with (op * 227), so the
    // table itself must be a complete permutation of 0..255 for the encoding
    // to be reversible for every opcode byte.
    bool seen[256] = {};
    for (unsigned i = 0; i < 256; ++i)
    {
        const uint8_t encoded = table[i];
        if (seen[encoded])
            return false;
        seen[encoded] = true;
    }
    for (unsigned i = 0; i < 256; ++i)
    {
        if (!seen[i])
            return false;
    }

    std::memset(out.reverse, 0xFF, sizeof(out.reverse));
    for (unsigned op = 0; op < kMaxTovekOpcode; ++op)
    {
        const uint8_t encoded =
            table[static_cast<uint8_t>((op * ClientOffsets::Bytecode::OpcodeWireMultiplier) & 0xFFu)];
        if (out.reverse[encoded] != 0xFF)
            return false;
        out.reverse[encoded] = static_cast<uint8_t>(op);
    }
    out.valid = true;
    return true;
}

const WireOpcodeTable* GetWireOpcodeTable(std::string& error)
{
    static std::mutex mutex;
    static std::once_flag initFlag;
    static WireOpcodeTable table;
    static bool failed = false;
    std::call_once(initFlag,
                   []()
                   {
                       if (!BuildWireOpcodeTable(table))
                       {
                           table = {};
                           failed = true;
                       }
                   });
    if (failed || !table.valid)
    {
        error = "opcode lookup table is unavailable or malformed";
        return nullptr;
    }
    return &table;
}

bool DecodeWireOpcode(uint8_t wire, uint8_t& real, std::string& error)
{
    const WireOpcodeTable* table = GetWireOpcodeTable(error);
    if (!table)
        return false;
    const uint8_t decoded = table->reverse[wire];
    if (decoded == 0xFF || decoded >= kMaxTovekOpcode)
    {
        error = "function contains an unknown wire opcode";
        return false;
    }
    real = decoded;
    return true;
}

void WriteVarInt(std::string& out, uint32_t value)
{
    do
    {
        uint8_t byte = static_cast<uint8_t>(value & 0x7F);
        value >>= 7;
        if (value)
            byte |= 0x80;
        out.push_back(static_cast<char>(byte));
    } while (value);
}

void WriteVarInt64(std::string& out, uint64_t value)
{
    do
    {
        uint8_t byte = static_cast<uint8_t>(value & 0x7F);
        value >>= 7;
        if (value)
            byte |= 0x80;
        out.push_back(static_cast<char>(byte));
    } while (value);
}

void WriteU8(std::string& out, uint8_t value)
{
    out.push_back(static_cast<char>(value));
}

void WriteU32(std::string& out, uint32_t value)
{
    char bytes[4];
    std::memcpy(bytes, &value, sizeof(bytes));
    out.append(bytes, sizeof(bytes));
}

void WriteI32(std::string& out, int32_t value)
{
    char bytes[4];
    std::memcpy(bytes, &value, sizeof(bytes));
    out.append(bytes, sizeof(bytes));
}

void WriteF32(std::string& out, float value)
{
    char bytes[4];
    std::memcpy(bytes, &value, sizeof(bytes));
    out.append(bytes, sizeof(bytes));
}

void WriteF64(std::string& out, double value)
{
    char bytes[8];
    std::memcpy(bytes, &value, sizeof(bytes));
    out.append(bytes, sizeof(bytes));
}

struct ScalarValue
{
    int type = LUA_TNIL;
    bool boolean = false;
    double number = 0.0;
    float vector[4] = {};
    std::string text;
};

bool ScalarFromTValue(const TValue& value, ScalarValue& out, bool& isScalar)
{
    isScalar = true;
    switch (value.tt)
    {
    case LUA_TNIL:
        out.type = LUA_TNIL;
        return true;
    case LUA_TBOOLEAN:
        out.type = LUA_TBOOLEAN;
        out.boolean = value.value.b != 0;
        return true;
    case LUA_TNUMBER:
        out.type = LUA_TNUMBER;
        out.number = value.value.n;
        return true;
    case LUA_TSTRING:
    {
        out.type = LUA_TSTRING;
        const char* data = nullptr;
        uint32_t length = 0;
        if (!ReadTStringRaw(reinterpret_cast<const TString*>(value.value.gc), data, length))
            return false;
        out.text.assign(data, length);
        return true;
    }
    case LUA_TVECTOR:
    {
        out.type = LUA_TVECTOR;
        out.vector[0] = value.value.v[0];
        out.vector[1] = value.value.v[1];
        float components[4] = {out.vector[0], out.vector[1], 0.0f, 0.0f};
        std::memcpy(&components[2], &value.extra[0], sizeof(float));
#if LUA_VECTOR_SIZE == 4
        std::memcpy(&components[3], &value.extra[1], sizeof(float));
#endif
        std::memcpy(out.vector, components, sizeof(out.vector));
        return true;
    }
    default:
        isScalar = false;
        return true;
    }
}

struct ConstantSnapshot
{
    uint8_t tag = LBC_CONSTANT_NIL;
    bool boolean = false;
    double number = 0.0;
    float vector[4] = {};
    uint32_t stringId = 0;
    uint32_t closureId = 0;
    uint32_t importAux = 0;
    std::vector<std::pair<uint32_t, int32_t>> tablePairs; // key constant index, value index (-1 waiting)
    std::string text;                                     // scalar match cache for string
};

struct LocalSnapshot
{
    uint32_t nameId = 0;
    uint32_t startpc = 0;
    uint32_t endpc = 0;
    uint8_t reg = 0;
};

struct ProtoSnapshot
{
    uint8_t maxstacksize = 0;
    uint8_t numparams = 0;
    uint8_t nups = 0;
    uint8_t is_vararg = 0;
    uint8_t flags = 0;
    std::vector<uint32_t> code;
    std::vector<ConstantSnapshot> constants;
    std::vector<uint32_t> children;
    uint32_t linedefined = 0;
    uint32_t debugnameId = 0;
    bool hasDebug = false;
    std::vector<LocalSnapshot> locals;
    std::vector<uint32_t> upvalueNames;
    uint64_t cost = 0;
};

// Tovek's deserializer expands an AUX-bearing instruction into the real
// instruction followed by a synthetic BC LOP_NOP, so expanded indices equal
// raw word indices. The class is selected by the opcode's numeric parse form.
struct ExpandedInstruction
{
    enum : uint8_t
    {
        kBC = 0,
        kAD = 1,
        kE = 2,
    };

    uint8_t cls = kBC;
    uint8_t op = LOP_NOP;
    uint8_t a = 0;
    uint8_t b = 0;
    uint8_t c = 0;
    int16_t d = 0;
    int32_t e = 0;
    uint32_t aux = 0;
    bool start = false;
};

bool SameScalar(const ConstantSnapshot& constant, const ScalarValue& value)
{
    if (constant.tag == LBC_CONSTANT_NIL)
        return value.type == LUA_TNIL;
    if (constant.tag == LBC_CONSTANT_BOOLEAN)
        return value.type == LUA_TBOOLEAN && constant.boolean == value.boolean;
    if (constant.tag == LBC_CONSTANT_NUMBER)
        return value.type == LUA_TNUMBER && std::memcmp(&constant.number, &value.number, sizeof(double)) == 0;
    if (constant.tag == LBC_CONSTANT_STRING)
        return value.type == LUA_TSTRING && constant.text == value.text;
    if (constant.tag == LBC_CONSTANT_VECTOR)
        return value.type == LUA_TVECTOR && std::memcmp(constant.vector, value.vector, sizeof(value.vector)) == 0;
    return false;
}

bool IsScalarConstant(const ConstantSnapshot& constant)
{
    switch (constant.tag)
    {
    case LBC_CONSTANT_BOOLEAN:
    case LBC_CONSTANT_NUMBER:
    case LBC_CONSTANT_STRING:
    case LBC_CONSTANT_VECTOR:
        return true;
    default:
        return false;
    }
}

bool IsLiteralConstant(const ConstantSnapshot& constant)
{
    return constant.tag == LBC_CONSTANT_NIL || IsScalarConstant(constant);
}

bool ReservedIdentifier(const std::string& name)
{
    return name == "and" || name == "break" || name == "do" || name == "else" || name == "elseif" ||
           name == "end" || name == "false" || name == "for" || name == "function" || name == "goto" ||
           name == "if" || name == "in" || name == "local" || name == "nil" || name == "not" ||
           name == "or" || name == "repeat" || name == "return" || name == "then" || name == "true" ||
           name == "until" || name == "while";
}

bool ValidSourceName(const std::string& name)
{
    if (name.empty() || ReservedIdentifier(name))
        return false;
    const auto isAlpha = [](unsigned char ch)
    { return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_'; };
    const auto isDigit = [](unsigned char ch) { return ch >= '0' && ch <= '9'; };
    if (!isAlpha(static_cast<unsigned char>(name[0])))
        return false;
    for (size_t i = 1; i < name.size(); ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(name[i]);
        if (!isAlpha(ch) && !isDigit(ch))
            return false;
    }
    return true;
}

// Tovek v3-beta builtins::builtin_paths, ids 1..=134. Unknown ids and the
// compile-option-named vector constructor return no path list.
struct BuiltinPathList
{
    const char* paths[2] = {nullptr, nullptr};
    uint8_t count = 0;
};

const BuiltinPathList* LookupBuiltinPaths(uint8_t id)
{
    static const std::array<BuiltinPathList, 135> table = []()
    {
        std::array<BuiltinPathList, 135> result{};
        const auto set = [&](uint8_t index, const char* first, const char* second = nullptr)
        {
            result[index].paths[0] = first;
            result[index].paths[1] = second;
            result[index].count = second ? 2 : 1;
        };
        set(1, "assert");
        set(2, "math.abs");
        set(3, "math.acos");
        set(4, "math.asin");
        set(5, "math.atan2");
        set(6, "math.atan");
        set(7, "math.ceil");
        set(8, "math.cosh");
        set(9, "math.cos");
        set(10, "math.deg");
        set(11, "math.exp");
        set(12, "math.floor");
        set(13, "math.fmod");
        set(14, "math.frexp");
        set(15, "math.ldexp");
        set(16, "math.log10");
        set(17, "math.log");
        set(18, "math.max");
        set(19, "math.min");
        set(20, "math.modf");
        set(21, "math.pow");
        set(22, "math.rad");
        set(23, "math.sinh");
        set(24, "math.sin");
        set(25, "math.sqrt");
        set(26, "math.tanh");
        set(27, "math.tan");
        set(28, "bit32.arshift");
        set(29, "bit32.band");
        set(30, "bit32.bnot");
        set(31, "bit32.bor");
        set(32, "bit32.bxor");
        set(33, "bit32.btest");
        set(34, "bit32.extract");
        set(35, "bit32.lrotate");
        set(36, "bit32.lshift");
        set(37, "bit32.replace");
        set(38, "bit32.rrotate");
        set(39, "bit32.rshift");
        set(40, "type");
        set(41, "string.byte");
        set(42, "string.char");
        set(43, "string.len");
        set(44, "typeof");
        set(45, "string.sub");
        set(46, "math.clamp");
        set(47, "math.sign");
        set(48, "math.round");
        set(49, "rawset");
        set(50, "rawget");
        set(51, "rawequal");
        set(52, "table.insert");
        set(53, "unpack", "table.unpack");
        set(55, "bit32.countlz");
        set(56, "bit32.countrz");
        set(57, "select");
        set(58, "rawlen");
        set(60, "getmetatable");
        set(61, "setmetatable");
        set(62, "tonumber");
        set(63, "tostring");
        set(64, "bit32.byteswap");
        set(65, "buffer.readi8");
        set(66, "buffer.readu8");
        set(67, "buffer.writei8", "buffer.writeu8");
        set(68, "buffer.readi16");
        set(69, "buffer.readu16");
        set(70, "buffer.writei16", "buffer.writeu16");
        set(71, "buffer.readi32");
        set(72, "buffer.readu32");
        set(73, "buffer.writei32", "buffer.writeu32");
        set(74, "buffer.readf32");
        set(75, "buffer.writef32");
        set(76, "buffer.readf64");
        set(77, "buffer.writef64");
        set(78, "vector.magnitude");
        set(79, "vector.normalize");
        set(80, "vector.cross");
        set(81, "vector.dot");
        set(82, "vector.floor");
        set(83, "vector.ceil");
        set(84, "vector.abs");
        set(85, "vector.sign");
        set(86, "vector.clamp");
        set(87, "vector.min");
        set(88, "vector.max");
        set(89, "math.lerp");
        set(90, "vector.lerp");
        set(91, "math.isnan");
        set(92, "math.isinf");
        set(93, "math.isfinite");
        set(94, "integer.create");
        set(95, "integer.tonumber");
        set(96, "integer.neg");
        set(97, "integer.add");
        set(98, "integer.sub");
        set(99, "integer.mul");
        set(100, "integer.div");
        set(101, "integer.min");
        set(102, "integer.max");
        set(103, "integer.rem");
        set(104, "integer.idiv");
        set(105, "integer.udiv");
        set(106, "integer.urem");
        set(107, "integer.mod");
        set(108, "integer.clamp");
        set(109, "integer.band");
        set(110, "integer.bor");
        set(111, "integer.bnot");
        set(112, "integer.bxor");
        set(113, "integer.lt");
        set(114, "integer.le");
        set(115, "integer.ult");
        set(116, "integer.ule");
        set(117, "integer.gt");
        set(118, "integer.ge");
        set(119, "integer.ugt");
        set(120, "integer.uge");
        set(121, "integer.lshift");
        set(122, "integer.rshift");
        set(123, "integer.arshift");
        set(124, "integer.lrotate");
        set(125, "integer.rrotate");
        set(126, "integer.extract");
        set(127, "integer.btest");
        set(128, "integer.countrz");
        set(129, "integer.countlz");
        set(130, "integer.bswap");
        set(131, "buffer.readinteger");
        set(132, "buffer.writeinteger");
        set(133, "table.create");
        set(134, "table.clear");
        return result;
    }();
    if (id >= table.size() || table[id].count == 0)
        return nullptr;
    return &table[id];
}

bool NamesPath(const std::vector<std::string>& names, const char* path)
{
    if (!path)
        return false;
    size_t start = 0;
    size_t index = 0;
    const std::string dotted(path);
    for (;;)
    {
        const size_t dot = dotted.find('.', start);
        const std::string piece = dotted.substr(start, dot == std::string::npos ? std::string::npos : dot - start);
        if (index >= names.size() || names[index] != piece)
            return false;
        ++index;
        if (dot == std::string::npos)
            break;
        start = dot + 1;
    }
    return index == names.size();
}

class FunctionBytecodeBuilder
{
  public:
    bool Build(Proto* root, std::string& out, std::string& error)
    {
        if (!root)
        {
            error = "function has no prototype";
            return false;
        }
        const uint32_t rootId = AddProto(root);
        if (rootId == kInvalidProtoId)
        {
            error = error_.empty() ? "function has too many nested prototypes" : error_;
            return false;
        }
        for (size_t index = 0; index < protos_.size(); ++index)
        {
            ProtoSnapshot snapshot;
            if (!SnapshotProto(protos_[index], snapshot))
            {
                error = error_.empty() ? "could not read function bytecode" : error_;
                return false;
            }
            snapshots_.push_back(std::move(snapshot));
        }
        if (protos_.size() != snapshots_.size())
        {
            error = "function prototype tree changed while serialising";
            return false;
        }
        if (!ValidateGraphAndExpansion())
        {
            error = error_.empty() ? "function prototype graph is malformed" : error_;
            return false;
        }

        std::string chunk;
        WriteU8(chunk, kEmitVersion);
        WriteU8(chunk, kEmitTypesVersion);
        WriteVarInt(chunk, static_cast<uint32_t>(strings_.size()));
        for (const std::string& text : strings_)
        {
            WriteVarInt(chunk, static_cast<uint32_t>(text.size()));
            chunk.append(text);
        }
        WriteU8(chunk, 0); // empty userdata remapping table
        WriteVarInt(chunk, static_cast<uint32_t>(snapshots_.size()));
        for (const ProtoSnapshot& snapshot : snapshots_)
        {
            std::string body;
            SerializeProto(snapshot, body);
            WriteVarInt(chunk, static_cast<uint32_t>(body.size()));
            chunk.append(body);
        }
        WriteVarInt(chunk, 0); // root is proto 0
        out = std::move(chunk);
        return true;
    }

  private:
    uint32_t AddProto(Proto* proto)
    {
        if (!proto)
            return kInvalidProtoId;
        const auto found = protoIds_.find(proto);
        if (found != protoIds_.end())
            return found->second;
        if (protos_.size() >= kMaxProtos)
        {
            error_ = "function has too many nested prototypes";
            return kInvalidProtoId;
        }
        const uint32_t id = static_cast<uint32_t>(protos_.size());
        protos_.push_back(proto);
        protoIds_.emplace(proto, id);
        return id;
    }

    uint32_t AddString(const std::string& text)
    {
        const auto found = stringIds_.find(text);
        if (found != stringIds_.end())
            return found->second;
        if (text.size() > kMaxStringBytes || strings_.size() >= kMaxStrings ||
            totalStringBytes_ + text.size() > kMaxTotalStringBytes)
        {
            error_ = "function string table is too large";
            return 0;
        }
        strings_.push_back(text);
        totalStringBytes_ += text.size();
        const uint32_t id = static_cast<uint32_t>(strings_.size()); // 1-based
        stringIds_.emplace(text, id);
        return id;
    }

    bool AddTString(const TString* str, uint32_t& id)
    {
        id = 0;
        if (!str)
            return true;
        const char* data = nullptr;
        uint32_t length = 0;
        if (!ReadTStringRaw(str, data, length))
        {
            error_ = "could not read function string";
            return false;
        }
        id = AddString(std::string(data, length));
        return id != 0;
    }

    bool SnapshotProto(Proto* proto, ProtoSnapshot& out)
    {
        ProtoHeader header;
        if (!ReadProtoHeader(proto, header))
        {
            error_ = "could not read function prototype";
            return false;
        }
        if (header.sizecode <= 0)
        {
            error_ = "function has no bytecode";
            return false;
        }
        if (header.sizecode > kMaxCodeWords || header.sizek < 0 || header.sizek > kMaxConstants ||
            header.sizep < 0 || header.sizep > static_cast<int>(kMaxProtos) || header.sizelocvars < 0 ||
            header.sizelocvars > kMaxLocals || header.sizeupvalues < 0 || header.sizeupvalues > kMaxUpvalues)
        {
            error_ = "function prototype is too large";
            return false;
        }
        if (header.numparams > header.maxstacksize)
        {
            error_ = "function parameters exceed register stack";
            return false;
        }
        if (header.linedefined < 0)
        {
            error_ = "function has a negative line definition";
            return false;
        }
        if (header.sizep > 0 && !header.children)
        {
            error_ = "function has a missing child prototype table";
            return false;
        }
        if (header.sizek > 0 && !header.constants)
        {
            error_ = "function has a missing constant table";
            return false;
        }

        out.maxstacksize = header.maxstacksize;
        out.numparams = header.numparams;
        out.nups = header.nups;
        out.is_vararg = header.is_vararg;
        out.flags = header.flags;
        out.linedefined = header.linedefined > 0 ? static_cast<uint32_t>(header.linedefined) : 0u;
        out.cost = header.cost;

        std::vector<uint32_t> words(static_cast<size_t>(header.sizecode));
        if (!SafeCopy(header.code, words.data(), words.size() * sizeof(Instruction)))
        {
            error_ = "could not read function instructions";
            return false;
        }
        if (!DecodeCode(words, out))
            return false;

        std::unordered_map<int, uint32_t> importAuxBySlot;
        std::unordered_set<int> dupClosureSlots;
        std::unordered_set<int> dupTableSlots;
        for (size_t pc = 0; pc < out.code.size();)
        {
            const uint32_t word = out.code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(word & 0xFFu);
            if (static_cast<uint8_t>(op) >= kMaxTovekOpcode)
            {
                error_ = "function contains an unsupported opcode";
                return false;
            }
            if (op == LOP_BREAK)
            {
                error_ = "function contains a debugger BREAK";
                return false;
            }
            const int length = Luau::getOpLength(op);
            if (length != 1 && length != 2)
            {
                error_ = "function contains an invalid instruction";
                return false;
            }
            if (length == 2 && pc + 1 >= out.code.size())
            {
                error_ = "function instruction stream ends on an AUX word";
                return false;
            }
            const int d = LUAU_INSN_D(word);
            if (op == LOP_GETIMPORT)
            {
                if (d < 0 || d >= header.sizek)
                {
                    error_ = "function import references an invalid constant slot";
                    return false;
                }
                const uint32_t aux = out.code[pc + 1];
                const auto existing = importAuxBySlot.find(d);
                if (existing != importAuxBySlot.end())
                {
                    if (existing->second != aux)
                    {
                        error_ = "function reuses an import constant slot with a different path";
                        return false;
                    }
                }
                else
                {
                    importAuxBySlot.emplace(d, aux);
                }
            }
            else if (op == LOP_DUPCLOSURE)
            {
                if (d < 0 || d >= header.sizek)
                {
                    error_ = "function closure references an invalid constant slot";
                    return false;
                }
                dupClosureSlots.insert(d);
            }
            else if (op == LOP_DUPTABLE)
            {
                if (d < 0 || d >= header.sizek)
                {
                    error_ = "function table template references an invalid constant slot";
                    return false;
                }
                dupTableSlots.insert(d);
            }
            pc += static_cast<size_t>(length);
        }
        for (const auto& [slot, ignored] : importAuxBySlot)
        {
            (void)ignored;
            if (dupClosureSlots.count(slot) != 0 || dupTableSlots.count(slot) != 0)
            {
                error_ = "function constant slot has conflicting roles";
                return false;
            }
        }
        for (int slot : dupClosureSlots)
        {
            if (dupTableSlots.count(slot) != 0)
            {
                error_ = "function constant slot has conflicting roles";
                return false;
            }
        }

        if (!AddTString(header.debugname, out.debugnameId))
            return false;

        if (header.sizep > 0)
        {
            std::vector<Proto*> childPointers(static_cast<size_t>(header.sizep));
            if (!SafeCopy(header.children, childPointers.data(), childPointers.size() * sizeof(Proto*)))
            {
                error_ = "could not read child prototypes";
                return false;
            }
            out.children.reserve(childPointers.size());
            for (Proto* child : childPointers)
            {
                if (!child)
                {
                    error_ = "function has a null child prototype";
                    return false;
                }
                const uint32_t childId = AddProto(child);
                if (childId == kInvalidProtoId)
                    return false;
                out.children.push_back(childId);
            }
        }

        // Debug locals and upvalue names are optional metadata, but malformed
        // or unreadable metadata fails closed instead of being silently dropped.
        out.hasDebug = false;
        out.locals.clear();
        out.upvalueNames.clear();
        if (header.sizelocvars > 0 || header.nups > 0)
        {
            if (!SnapshotDebug(header, out))
                return false;
            bool anyName = !out.locals.empty();
            for (uint32_t nameId : out.upvalueNames)
                anyName = anyName || nameId != 0;
            if (anyName)
            {
                out.hasDebug = true;
                if (out.upvalueNames.size() != header.nups)
                    out.upvalueNames.resize(header.nups, 0);
            }
            else
            {
                out.locals.clear();
                out.upvalueNames.clear();
            }
        }

        if (header.sizek > 0)
        {
            std::vector<TValue> constants(static_cast<size_t>(header.sizek));
            if (!SafeCopy(header.constants, constants.data(), constants.size() * sizeof(TValue)))
            {
                error_ = "could not read function constants";
                return false;
            }
            out.constants.reserve(constants.size());
            for (int index = 0; index < header.sizek; ++index)
            {
                ConstantSnapshot snapshot;
                const auto importIt = importAuxBySlot.find(index);
                const bool importSlot = importIt != importAuxBySlot.end();
                if (!SnapshotConstant(constants[static_cast<size_t>(index)], index, out.constants, importSlot,
                                      importSlot ? importIt->second : 0u, dupClosureSlots.count(index) != 0,
                                      dupTableSlots.count(index) != 0, snapshot))
                {
                    error_ = error_.empty() ? "function contains an unsupported constant" : error_;
                    return false;
                }
                out.constants.push_back(std::move(snapshot));
            }
        }

        // GETIMPORT AUX words name string constants by one-based slot index.
        for (const auto& [slot, aux] : importAuxBySlot)
        {
            const uint32_t count = aux >> 30;
            if (count == 0 || count > 3)
            {
                error_ = "function import path has an invalid length";
                return false;
            }
            for (uint32_t i = 0; i < count; ++i)
            {
                const uint32_t idx = (aux >> (20 - i * 10)) & 1023u;
                if (idx >= out.constants.size() || out.constants[idx].tag != LBC_CONSTANT_STRING)
                {
                    error_ = "function import path does not reference a string constant";
                    return false;
                }
            }
            if (slot < 0 || static_cast<size_t>(slot) >= out.constants.size() ||
                out.constants[static_cast<size_t>(slot)].tag != LBC_CONSTANT_IMPORT)
            {
                error_ = "function import constant was not serialised";
                return false;
            }
        }

        if (!ValidateProtoSnapshot(out))
            return false;
        return true;
    }

    bool DecodeCode(const std::vector<uint32_t>& words, ProtoSnapshot& out)
    {
        out.code.reserve(words.size());
        for (size_t pc = 0; pc < words.size();)
        {
            const uint32_t raw = words[pc];
            uint8_t real = 0;
            if (!DecodeWireOpcode(static_cast<uint8_t>(raw & 0xFFu), real, error_))
                return false;
            if (real >= kMaxTovekOpcode)
            {
                error_ = "function contains an unsupported opcode";
                return false;
            }
            const LuauOpcode op = static_cast<LuauOpcode>(real);
            if (op == LOP_BREAK)
            {
                error_ = "function contains a debugger BREAK";
                return false;
            }
            const int length = Luau::getOpLength(op);
            if (length != 1 && length != 2)
            {
                error_ = "function contains an invalid instruction";
                return false;
            }
            if (length == 2 && pc + 1 >= words.size())
            {
                error_ = "function instruction stream ends on an AUX word";
                return false;
            }
            out.code.push_back((raw & ~0xFFu) | static_cast<uint32_t>(real));
            if (length == 2)
                out.code.push_back(words[pc + 1]);
            pc += static_cast<size_t>(length);
        }
        return true;
    }

    bool SnapshotDebug(const ProtoHeader& header, ProtoSnapshot& out)
    {
        if (header.sizelocvars > 0)
        {
            if (!header.locvars)
            {
                error_ = "function has a missing local variable table";
                return false;
            }
            if (!ReadableRange(header.locvars,
                               sizeof(LocVar) * static_cast<size_t>(header.sizelocvars)))
            {
                error_ = "could not read function local variables";
                return false;
            }
            out.locals.reserve(static_cast<size_t>(header.sizelocvars));
            for (int i = 0; i < header.sizelocvars; ++i)
            {
                LocVar local{};
                if (!SafeCopy(&header.locvars[i], &local, sizeof(LocVar)))
                {
                    error_ = "could not read function local variable";
                    return false;
                }
                LocalSnapshot snapshot;
                if (local.varname)
                {
                    if (!AddTString(local.varname, snapshot.nameId))
                        return false;
                }
                if (local.startpc < 0 || local.endpc < 0)
                {
                    error_ = "function local variable has a negative program counter";
                    return false;
                }
                snapshot.startpc = static_cast<uint32_t>(local.startpc);
                snapshot.endpc = static_cast<uint32_t>(local.endpc);
                snapshot.reg = local.reg;
                if (local.reg >= header.maxstacksize)
                {
                    error_ = "function local variable uses an invalid register";
                    return false;
                }
                if (local.startpc > local.endpc || local.endpc > header.sizecode ||
                    (local.startpc == local.endpc && local.startpc >= header.sizecode))
                {
                    error_ = "function local variable has an invalid lifetime";
                    return false;
                }
                out.locals.push_back(snapshot);
            }
        }
        if (header.nups > 0)
        {
            out.upvalueNames.assign(static_cast<size_t>(header.nups), 0);
            if (header.upvalues)
            {
                if (header.sizeupvalues < header.nups)
                {
                    error_ = "function upvalue name table is truncated";
                    return false;
                }
                if (!ReadableRange(header.upvalues,
                                   sizeof(TString*) * static_cast<size_t>(header.nups)))
                {
                    error_ = "could not read function upvalue names";
                    return false;
                }
                for (int i = 0; i < header.nups; ++i)
                {
                    const TString* name = nullptr;
                    if (!SafeCopy(&header.upvalues[i], &name, sizeof(TString*)))
                    {
                        error_ = "could not read function upvalue name";
                        return false;
                    }
                    if (!name)
                        continue;
                    uint32_t nameId = 0;
                    if (!AddTString(name, nameId))
                        return false;
                    out.upvalueNames[static_cast<size_t>(i)] = nameId;
                }
            }
        }
        return true;
    }

    bool SnapshotConstant(const TValue& value, int index, const std::vector<ConstantSnapshot>& previous,
                          bool importSlot, uint32_t importAux, bool dupClosureSlot, bool dupTableSlot,
                          ConstantSnapshot& out)
    {
        if (importSlot)
        {
            // GETIMPORT resolves the import at load time, so the live slot
            // holds the resolved value; Tovek reads the path from the AUX
            // string constants and requires an Import constant here.
            out.tag = LBC_CONSTANT_IMPORT;
            out.importAux = importAux;
            return true;
        }
        if (dupClosureSlot)
        {
            if (value.tt != LUA_TFUNCTION || !value.value.gc)
            {
                error_ = "DUPCLOSURE constant is not a closure";
                return false;
            }
            ClosureHeader closure;
            if (!ReadClosureHeader(reinterpret_cast<const Closure*>(value.value.gc), closure) || closure.isC ||
                !closure.proto)
            {
                error_ = "cannot serialise a C closure constant";
                return false;
            }
            const uint32_t childId = AddProto(closure.proto);
            if (childId == kInvalidProtoId)
                return false;
            out.tag = LBC_CONSTANT_CLOSURE;
            out.closureId = childId;
            return true;
        }
        if (dupTableSlot)
        {
            if (value.tt != LUA_TTABLE || !value.value.gc)
            {
                error_ = "DUPTABLE template is not a table";
                return false;
            }
            if (!ReconstructTable(reinterpret_cast<const LuaTable*>(value.value.gc), index, previous, out))
            {
                if (error_.empty())
                    error_ = "DUPTABLE template contains an unsupported table entry";
                return false;
            }
            return true;
        }

        ScalarValue scalar;
        bool isScalar = false;
        if (!ScalarFromTValue(value, scalar, isScalar))
        {
            error_ = "could not read function constant";
            return false;
        }
        if (!isScalar)
        {
            error_ = "function contains a non-literal constant";
            return false;
        }
        switch (scalar.type)
        {
        case LUA_TNIL:
            out.tag = LBC_CONSTANT_NIL;
            return true;
        case LUA_TBOOLEAN:
            out.tag = LBC_CONSTANT_BOOLEAN;
            out.boolean = scalar.boolean;
            return true;
        case LUA_TNUMBER:
            out.tag = LBC_CONSTANT_NUMBER;
            out.number = scalar.number;
            return true;
        case LUA_TSTRING:
            out.tag = LBC_CONSTANT_STRING;
            out.text = scalar.text;
            out.stringId = AddString(scalar.text);
            return out.stringId != 0;
        case LUA_TVECTOR:
            out.tag = LBC_CONSTANT_VECTOR;
            std::memcpy(out.vector, scalar.vector, sizeof(out.vector));
            return true;
        default:
            error_ = "function contains an unsupported constant";
            return false;
        }
    }

    static int FindMatchingConstant(const std::vector<ConstantSnapshot>& previous, const ScalarValue& value,
                                    bool treatZeroNumberAsWaiting, bool& waiting)
    {
        waiting = false;
        if (value.type == LUA_TNUMBER && value.number == 0.0 && treatZeroNumberAsWaiting)
        {
            // A table template stores 0.0 both for a literal 0 value and for
            // a field filled later by SETTABLEKS. Marking it negative lets
            // Tovek's template analysis recover the assignment; a real 0
            // with no assignment still renders as 0.
            waiting = true;
            return -1;
        }
        for (int i = static_cast<int>(previous.size()) - 1; i >= 0; --i)
        {
            if (SameScalar(previous[static_cast<size_t>(i)], value))
                return i;
        }
        return -1;
    }

    bool ReconstructTable(const LuaTable* table, int templateIndex, const std::vector<ConstantSnapshot>& previous,
                          ConstantSnapshot& out)
    {
        uint8_t lsizenode = 0;
        int sizearray = 0;
        LuaNode* node = nullptr;
        if (!ReadTableHeader(table, lsizenode, sizearray, node))
            return false;
        if (sizearray != 0 || lsizenode > 6)
            return false;
        if (lsizenode == 0)
        {
            out.tag = LBC_CONSTANT_TABLE;
            out.tablePairs.clear();
            return true;
        }
        const uintptr_t dummy = Offsets::Luau::LuaH_DummyNode;
        if (!node || reinterpret_cast<uintptr_t>(node) == dummy)
            return false;
        const size_t nodeCount = static_cast<size_t>(1) << lsizenode;
        if (nodeCount > kMaxTableNodes)
            return false;
        if (!ReadableRange(node, nodeCount * sizeof(LuaNode)))
            return false;
        std::vector<std::pair<uint32_t, int32_t>> pairs;
        for (size_t i = 0; i < nodeCount; ++i)
        {
            LuaNode entry{};
            if (!SafeCopy(&node[i], &entry, sizeof(LuaNode)))
                return false;
            const int keyType = static_cast<int>(entry.key.tt);
            if (keyType == LUA_TNIL || keyType == LUA_TDEADKEY)
                continue;
            TValue keyValue{};
            keyValue.value = entry.key.value;
            std::memcpy(keyValue.extra, entry.key.extra, sizeof(keyValue.extra));
            keyValue.tt = keyType;
            ScalarValue keyScalar;
            bool keyIsScalar = false;
            if (!ScalarFromTValue(keyValue, keyScalar, keyIsScalar) || !keyIsScalar ||
                keyScalar.type == LUA_TNIL)
                return false;
            bool keyWaiting = false;
            const int keyIndex = FindMatchingConstant(previous, keyScalar, false, keyWaiting);
            if (keyIndex < 0 || keyIndex >= templateIndex)
                return false;

            int32_t valueIndex = -1;
            if (entry.val.tt != LUA_TNIL)
            {
                ScalarValue valScalar;
                bool valIsScalar = false;
                if (!ScalarFromTValue(entry.val, valScalar, valIsScalar) || !valIsScalar)
                    return false;
                bool valueWaiting = false;
                valueIndex = FindMatchingConstant(previous, valScalar, true, valueWaiting);
                if (!valueWaiting && valueIndex < 0)
                    return false;
            }
            else
            {
                // A nil field needs an explicit preceding Nil constant; a
                // negative waiting sentinel would load as 0.0 instead.
                for (int j = static_cast<int>(previous.size()) - 1; j >= 0; --j)
                {
                    if (previous[static_cast<size_t>(j)].tag == LBC_CONSTANT_NIL)
                    {
                        valueIndex = j;
                        break;
                    }
                }
                if (valueIndex < 0)
                {
                    error_ = "DUPTABLE nil value has no preceding nil constant";
                    return false;
                }
            }
            pairs.emplace_back(static_cast<uint32_t>(keyIndex), valueIndex);
        }
        out.tag = LBC_CONSTANT_TABLE_WITH_CONSTANTS;
        out.tablePairs = std::move(pairs);
        return true;
    }

    // Tovek's OpCode::has_aux matches Luau::getOpLength for opcodes 0..=89.
    static bool HasAux(uint8_t op)
    {
        return Luau::getOpLength(static_cast<LuauOpcode>(op)) == 2;
    }

    static bool ClassifyOpcode(uint8_t op, uint8_t& cls)
    {
        if (op <= 3 || (op >= 6 && op <= 11) || (op >= 13 && op <= 18) || (op >= 20 && op <= 22) ||
            (op >= 33 && op <= 53) || op == 55 || op == 60 || op == 62 || op == 63 || op == 65 ||
            op == 66 || op == 68 || op == 70 || (op >= 71 && op <= 75) || (op >= 81 && op <= 87) ||
            op == 89)
        {
            cls = ExpandedInstruction::kBC;
            return true;
        }
        if (op == 4 || op == 5 || op == 12 || op == 19 || (op >= 23 && op <= 32) || op == 54 ||
            (op >= 56 && op <= 59) || op == 61 || op == 64 || (op >= 76 && op <= 80) || op == 88)
        {
            cls = ExpandedInstruction::kAD;
            return true;
        }
        if (op == 67 || op == 69)
        {
            cls = ExpandedInstruction::kE;
            return true;
        }
        return false;
    }

    bool BuildExpandedInstructions(const std::vector<uint32_t>& words,
                                  std::vector<ExpandedInstruction>& out)
    {
        const size_t count = words.size();
        out.assign(count, ExpandedInstruction{});
        for (size_t pc = 0; pc < count;)
        {
            const uint32_t word = words[pc];
            const uint8_t op = static_cast<uint8_t>(word & 0xFFu);
            if (op >= kMaxTovekOpcode)
            {
                error_ = "function contains an unsupported opcode";
                return false;
            }
            uint8_t cls = 0;
            if (!ClassifyOpcode(op, cls))
            {
                error_ = "function contains an unsupported opcode";
                return false;
            }
            ExpandedInstruction insn;
            insn.cls = cls;
            insn.op = op;
            insn.start = true;
            if (cls == ExpandedInstruction::kBC)
            {
                insn.a = static_cast<uint8_t>((word >> 8) & 0xFFu);
                insn.b = static_cast<uint8_t>((word >> 16) & 0xFFu);
                insn.c = static_cast<uint8_t>((word >> 24) & 0xFFu);
            }
            else if (cls == ExpandedInstruction::kAD)
            {
                insn.a = static_cast<uint8_t>((word >> 8) & 0xFFu);
                insn.d = static_cast<int16_t>((word >> 16) & 0xFFFFu);
            }
            else
            {
                insn.e = static_cast<int32_t>(word) >> 8;
            }
            const int length = Luau::getOpLength(static_cast<LuauOpcode>(op));
            if (length != 1 && length != 2)
            {
                error_ = "function contains an invalid instruction";
                return false;
            }
            out[pc] = insn;
            if (length == 2)
            {
                if (pc + 1 >= count)
                {
                    error_ = "function instruction stream ends on an AUX word";
                    return false;
                }
                out[pc].aux = words[pc + 1];
                ExpandedInstruction synthetic;
                synthetic.cls = ExpandedInstruction::kBC;
                synthetic.op = LOP_NOP;
                synthetic.start = false;
                out[pc + 1] = synthetic;
                pc += 2;
            }
            else
            {
                ++pc;
            }
        }
        return true;
    }

    // Mirrors Tovek lifter::loop_jump_target on expanded instructions.
    static size_t LoopJumpTarget(const std::vector<ExpandedInstruction>& code, size_t pc, int16_t offset)
    {
        const size_t count = code.size();
        const int64_t signedTarget = static_cast<int64_t>(pc) + 1 + static_cast<int64_t>(offset);
        const size_t target = static_cast<size_t>(signedTarget);
        bool trampoline = false;
        if (target + 1 == pc && target >= 1 && target - 1 < count)
        {
            const ExpandedInstruction& skip = code[target - 1];
            trampoline = skip.cls == ExpandedInstruction::kAD && skip.op == LOP_JUMP && skip.d == 1;
        }
        if (trampoline && target < count)
        {
            const ExpandedInstruction& landed = code[target];
            if (landed.cls == ExpandedInstruction::kE && landed.op == LOP_JUMPX)
            {
                const int64_t result = static_cast<int64_t>(target + 1) + static_cast<int64_t>(landed.e);
                return static_cast<size_t>(result);
            }
        }
        return target;
    }

    std::optional<std::string> StringConstantAt(const ProtoSnapshot& proto, uint32_t index) const
    {
        if (index >= proto.constants.size())
            return std::nullopt;
        const ConstantSnapshot& constant = proto.constants[index];
        if (constant.tag != LBC_CONSTANT_STRING || constant.stringId == 0 ||
            constant.stringId > strings_.size())
            return std::nullopt;
        return strings_[constant.stringId - 1];
    }

    bool ImportNames(const ProtoSnapshot& proto, uint32_t aux, std::vector<std::string>& names) const
    {
        names.clear();
        const uint32_t ids[3] = {(aux >> 20) & 1023u, (aux >> 10) & 1023u, aux & 1023u};
        uint32_t count = aux >> 30;
        if (count > 3)
            count = 3;
        for (uint32_t i = 0; i < count; ++i)
        {
            std::optional<std::string> name = StringConstantAt(proto, ids[i]);
            if (!name)
                return false;
            names.push_back(std::move(*name));
        }
        return true;
    }

    bool FallbackImport(const std::vector<ExpandedInstruction>& code, size_t pc, uint32_t skip,
                        uint32_t& importAux, std::vector<uint32_t>& fieldIndices) const
    {
        const size_t call = pc + 1 + static_cast<size_t>(skip);
        if (call >= code.size())
            return false;
        const ExpandedInstruction& callInsn = code[call];
        if (!callInsn.start || callInsn.cls != ExpandedInstruction::kBC)
            return false;
        const LuauOpcode callOp = static_cast<LuauOpcode>(callInsn.op);
        if (callOp != LOP_CALL && callOp != LOP_CALLFB)
            return false;
        const uint8_t base = callInsn.a;
        bool haveImport = false;
        importAux = 0;
        fieldIndices.clear();
        size_t at = pc + 1;
        while (at < call)
        {
            const ExpandedInstruction& insn = code[at];
            if (insn.cls == ExpandedInstruction::kAD && static_cast<LuauOpcode>(insn.op) == LOP_GETIMPORT &&
                insn.a == base)
            {
                importAux = insn.aux;
                fieldIndices.clear();
                haveImport = true;
            }
            else if (insn.cls == ExpandedInstruction::kBC && static_cast<LuauOpcode>(insn.op) == LOP_GETTABLEKS &&
                     insn.a == base && insn.b == base && haveImport)
            {
                fieldIndices.push_back(insn.aux);
            }
            at += 1 + (HasAux(insn.op) ? 1 : 0);
        }
        return haveImport;
    }

    static std::vector<uint8_t> JumpTargets(const std::vector<ExpandedInstruction>& code)
    {
        std::vector<uint8_t> targets(code.size(), 0);
        const auto mark = [&](size_t pc, int64_t offset)
        {
            const int64_t to = static_cast<int64_t>(pc) + 1 + offset;
            if (to >= 0 && static_cast<size_t>(to) < code.size())
                targets[static_cast<size_t>(to)] = 1;
        };
        for (size_t pc = 0; pc < code.size(); ++pc)
        {
            if (!code[pc].start)
                continue;
            const ExpandedInstruction& insn = code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
            if (insn.cls == ExpandedInstruction::kAD)
            {
                switch (op)
                {
                case LOP_JUMP:
                case LOP_JUMPBACK:
                case LOP_JUMPIF:
                case LOP_JUMPIFNOT:
                case LOP_JUMPIFEQ:
                case LOP_JUMPIFLE:
                case LOP_JUMPIFLT:
                case LOP_JUMPIFNOTEQ:
                case LOP_JUMPIFNOTLE:
                case LOP_JUMPIFNOTLT:
                case LOP_FORNPREP:
                case LOP_FORNLOOP:
                case LOP_FORGPREP:
                case LOP_FORGPREP_INEXT:
                case LOP_FORGPREP_NEXT:
                case LOP_FORGLOOP:
                case LOP_JUMPXEQKNIL:
                case LOP_JUMPXEQKB:
                case LOP_JUMPXEQKN:
                case LOP_JUMPXEQKS:
                case LOP_CMPPROTO:
                    mark(pc, static_cast<int64_t>(insn.d));
                    break;
                default:
                    break;
                }
            }
            else if (insn.cls == ExpandedInstruction::kE)
            {
                if (op == LOP_JUMPX)
                    mark(pc, static_cast<int64_t>(insn.e));
            }
            else
            {
                switch (op)
                {
                case LOP_LOADB:
                case LOP_FASTCALL:
                case LOP_FASTCALL1:
                case LOP_FASTCALL2:
                case LOP_FASTCALL2K:
                case LOP_FASTCALL3:
                case LOP_FASTPCALL:
                    if (insn.c != 0)
                        mark(pc, static_cast<int64_t>(insn.c));
                    break;
                default:
                    break;
                }
            }
        }
        return targets;
    }

    static void ForgetGenerators(std::array<uint8_t, 256>& kinds, std::array<uint32_t, 256>& values,
                                 size_t from, size_t to)
    {
        if (from > 256)
            from = 256;
        if (to > 256)
            to = 256;
        for (size_t i = from; i < to; ++i)
        {
            kinds[i] = 0;
            values[i] = 0;
        }
    }

    static void TrackGenerators(std::array<uint8_t, 256>& kinds, std::array<uint32_t, 256>& values,
                                const ExpandedInstruction& insn)
    {
        const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
        const size_t a = static_cast<size_t>(insn.a);
        if (insn.cls == ExpandedInstruction::kAD)
        {
            if (op == LOP_GETIMPORT)
            {
                kinds[a] = 1;
                values[a] = insn.aux;
                return;
            }
            switch (op)
            {
            case LOP_FORNPREP:
            case LOP_FORNLOOP:
            case LOP_FORGPREP:
            case LOP_FORGPREP_INEXT:
            case LOP_FORGPREP_NEXT:
                ForgetGenerators(kinds, values, a, a + 3);
                return;
            case LOP_FORGLOOP:
                ForgetGenerators(kinds, values, a + 2, 256);
                return;
            case LOP_JUMP:
            case LOP_JUMPBACK:
            case LOP_JUMPIF:
            case LOP_JUMPIFNOT:
            case LOP_JUMPIFEQ:
            case LOP_JUMPIFLE:
            case LOP_JUMPIFLT:
            case LOP_JUMPIFNOTEQ:
            case LOP_JUMPIFNOTLE:
            case LOP_JUMPIFNOTLT:
            case LOP_JUMPXEQKNIL:
            case LOP_JUMPXEQKB:
            case LOP_JUMPXEQKN:
            case LOP_JUMPXEQKS:
                return;
            case LOP_CMPPROTO:
                ForgetGenerators(kinds, values, 0, 256);
                return;
            default:
                ForgetGenerators(kinds, values, a, a + 1);
                return;
            }
        }
        if (insn.cls == ExpandedInstruction::kE)
            return;
        if (op == LOP_GETGLOBAL)
        {
            kinds[a] = 2;
            values[a] = insn.aux;
            return;
        }
        switch (op)
        {
        case LOP_CALL:
            ForgetGenerators(kinds, values, a + 1,
                             insn.c == 0 ? 256 : a + static_cast<size_t>(insn.c) - 1);
            return;
        case LOP_GETVARARGS:
            ForgetGenerators(kinds, values, a,
                             insn.b == 0 ? 256 : a + static_cast<size_t>(insn.b) - 1);
            return;
        case LOP_NAMECALL:
        case LOP_NAMECALLUDATA:
            ForgetGenerators(kinds, values, a, a + 2);
            return;
        case LOP_NOP:
        case LOP_BREAK:
        case LOP_SETGLOBAL:
        case LOP_SETUPVAL:
        case LOP_CLOSEUPVALS:
        case LOP_SETTABLE:
        case LOP_SETTABLEKS:
        case LOP_SETTABLEN:
        case LOP_SETUDATAKS:
        case LOP_RETURN:
        case LOP_SETLIST:
        case LOP_CAPTURE:
        case LOP_PREPVARARGS:
        case LOP_FASTCALL:
        case LOP_FASTCALL1:
        case LOP_FASTCALL2:
        case LOP_FASTCALL2K:
        case LOP_FASTCALL3:
        case LOP_FASTPCALL:
            return;
        case LOP_CALLFB:
        case LOP_NATIVECALL:
        case LOP_NEWCLASSMEMBER:
            ForgetGenerators(kinds, values, 0, 256);
            return;
        default:
            ForgetGenerators(kinds, values, a, a + 1);
            return;
        }
    }

    // Mirrors Tovek v3-beta validate_source_spellings: reject CMPPROTO,
    // non-identifier NAMECALL methods, non-canonical NaN payloads, FASTCALL
    // fallbacks that name another function, and next/ipairs loops over a
    // different generator.
    bool ValidateSourceSpellings(const ProtoSnapshot& proto, const std::vector<ExpandedInstruction>& code)
    {
        const auto fail = [&](const char* what)
        {
            error_ = what;
            return false;
        };
        bool prepares = false;
        for (const ExpandedInstruction& insn : code)
        {
            if (insn.start && insn.cls == ExpandedInstruction::kAD &&
                (static_cast<LuauOpcode>(insn.op) == LOP_FORGPREP_NEXT ||
                 static_cast<LuauOpcode>(insn.op) == LOP_FORGPREP_INEXT))
            {
                prepares = true;
                break;
            }
        }
        const std::vector<uint8_t> targets =
            prepares ? JumpTargets(code) : std::vector<uint8_t>();
        std::array<uint8_t, 256> generatorKinds{};
        std::array<uint32_t, 256> generatorValues{};

        for (size_t pc = 0; pc < code.size(); ++pc)
        {
            if (!code[pc].start)
                continue;
            const ExpandedInstruction& insn = code[pc];
            if (prepares && targets[pc])
            {
                generatorKinds.fill(0);
                generatorValues.fill(0);
            }
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);

            if (insn.cls == ExpandedInstruction::kAD &&
                (op == LOP_FORGPREP_NEXT || op == LOP_FORGPREP_INEXT))
            {
                const size_t a = static_cast<size_t>(insn.a);
                std::vector<std::string> names;
                bool haveNames = false;
                if (generatorKinds[a] == 1)
                {
                    haveNames = ImportNames(proto, generatorValues[a], names);
                }
                else if (generatorKinds[a] == 2)
                {
                    std::optional<std::string> name = StringConstantAt(proto, generatorValues[a]);
                    if (name)
                    {
                        names.push_back(std::move(*name));
                        haveNames = true;
                    }
                }
                if (haveNames)
                {
                    const char* paths[2] = {nullptr, nullptr};
                    if (op == LOP_FORGPREP_NEXT)
                    {
                        paths[0] = "next";
                        paths[1] = "pairs";
                    }
                    else
                    {
                        paths[0] = "ipairs";
                    }
                    bool matched = false;
                    for (const char* path : paths)
                    {
                        if (path && NamesPath(names, path))
                        {
                            matched = true;
                            break;
                        }
                    }
                    if (!matched)
                        return fail("function has a loop prepared for a different generator");
                }
            }
            else if (insn.cls == ExpandedInstruction::kAD && op == LOP_CMPPROTO)
            {
                return fail("function contains unsupported runtime opcode CMPPROTO");
            }
            else if (insn.cls == ExpandedInstruction::kBC &&
                     (op == LOP_NAMECALL || op == LOP_NAMECALLUDATA))
            {
                const uint32_t key = op == LOP_NAMECALLUDATA ? (insn.aux & 0xFFFFu) : insn.aux;
                std::optional<std::string> name = StringConstantAt(proto, key);
                if (!name || !ValidSourceName(*name))
                    return fail("function has a NAMECALL method name that is not a valid source identifier");
            }
            else if (insn.cls == ExpandedInstruction::kBC &&
                     (op == LOP_FASTCALL || op == LOP_FASTCALL1 || op == LOP_FASTCALL2 ||
                      op == LOP_FASTCALL2K || op == LOP_FASTCALL3 || op == LOP_FASTPCALL))
            {
                const BuiltinPathList* builtinPaths =
                    op == LOP_FASTPCALL ? nullptr : LookupBuiltinPaths(insn.a);
                const char* protectedPaths[2] = {nullptr, nullptr};
                uint8_t protectedPathCount = 0;
                if (op == LOP_FASTPCALL)
                {
                    if (insn.a == 0)
                    {
                        protectedPaths[0] = "pcall";
                        protectedPathCount = 1;
                    }
                    else if (insn.a == 1)
                    {
                        protectedPaths[0] = "xpcall";
                        protectedPathCount = 1;
                    }
                }
                uint32_t importAux = 0;
                std::vector<uint32_t> fieldIndices;
                if (FallbackImport(code, pc, insn.c, importAux, fieldIndices))
                {
                    std::vector<std::string> names;
                    if (ImportNames(proto, importAux, names))
                    {
                        bool fieldsOk = true;
                        for (uint32_t index : fieldIndices)
                        {
                            std::optional<std::string> field = StringConstantAt(proto, index);
                            if (!field)
                            {
                                fieldsOk = false;
                                break;
                            }
                            names.push_back(std::move(*field));
                        }
                        if (fieldsOk)
                        {
                            const bool knownPaths = builtinPaths != nullptr || protectedPathCount != 0;
                            bool valid = true;
                            if (knownPaths)
                            {
                                valid = false;
                                if (builtinPaths)
                                {
                                    for (uint8_t i = 0; i < builtinPaths->count; ++i)
                                    {
                                        if (NamesPath(names, builtinPaths->paths[i]))
                                        {
                                            valid = true;
                                            break;
                                        }
                                    }
                                }
                                else
                                {
                                    for (uint8_t i = 0; i < protectedPathCount; ++i)
                                    {
                                        if (NamesPath(names, protectedPaths[i]))
                                        {
                                            valid = true;
                                            break;
                                        }
                                    }
                                }
                            }
                            else
                            {
                                for (const std::string& name : names)
                                {
                                    if (!ValidSourceName(name))
                                    {
                                        valid = false;
                                        break;
                                    }
                                }
                            }
                            if (!valid)
                                return fail("function has a builtin call whose fallback names another function");
                        }
                    }
                }
            }

            if (prepares)
                TrackGenerators(generatorKinds, generatorValues, insn);
        }

        for (const ConstantSnapshot& constant : proto.constants)
        {
            if (constant.tag == LBC_CONSTANT_NUMBER)
            {
                uint64_t bits = 0;
                std::memcpy(&bits, &constant.number, sizeof(bits));
                if (std::isnan(constant.number) && (bits << 1) != (0x7ff8000000000000ull << 1))
                    return fail("function contains a NaN constant with a non-canonical payload");
            }
            else if (constant.tag == LBC_CONSTANT_VECTOR)
            {
                for (int i = 0; i < 3; ++i)
                {
                    const float component = constant.vector[i];
                    uint32_t bits = 0;
                    std::memcpy(&bits, &component, sizeof(bits));
                    if (std::isnan(component) && (bits << 1) != (0x7fc00000u << 1))
                        return fail("function contains a NaN constant with a non-canonical payload");
                }
            }
        }
        return true;
    }

    // Mirrors Tovek v3-beta engine::validate_graph + Expansion::admit:
    // every prototype edge is range-checked, cycles are rejected, and the
    // root expansion stays inside the native default budgets.
    bool ValidateGraphAndExpansion()
    {
        const auto fail = [&](const char* what)
        {
            error_ = what;
            return false;
        };
        const size_t count = snapshots_.size();
        if (count == 0)
            return fail("function has no prototypes");

        std::vector<std::vector<size_t>> adjacency(count);
        for (size_t parent = 0; parent < count; ++parent)
        {
            const ProtoSnapshot& proto = snapshots_[parent];
            for (uint32_t child : proto.children)
            {
                if (child >= count)
                    return fail("function prototype graph references an out-of-range child");
                adjacency[parent].push_back(child);
            }
            for (size_t pc = 0; pc < proto.code.size();)
            {
                const uint32_t word = proto.code[pc];
                const uint8_t op = static_cast<uint8_t>(word & 0xFFu);
                const int length = Luau::getOpLength(static_cast<LuauOpcode>(op));
                if (length != 1 && length != 2)
                    return fail("function contains an invalid instruction");
                if (pc + static_cast<size_t>(length) > proto.code.size())
                    return fail("function instruction stream ends on an AUX word");
                if (op == LOP_NEWCLOSURE || op == LOP_DUPCLOSURE)
                {
                    const int16_t d = static_cast<int16_t>((word >> 16) & 0xFFFFu);
                    if (d < 0)
                        return fail("function prototype graph has a negative child index");
                    const size_t index = static_cast<size_t>(d);
                    if (op == LOP_NEWCLOSURE)
                    {
                        if (index >= proto.children.size())
                            return fail("function prototype graph references an out-of-range child-table index");
                    }
                    else
                    {
                        if (index >= proto.constants.size())
                            return fail("function DUPCLOSURE references an out-of-range constant");
                        if (proto.constants[index].tag != LBC_CONSTANT_CLOSURE)
                            return fail("function DUPCLOSURE constant is not a closure");
                        const uint32_t child = proto.constants[index].closureId;
                        if (child >= count)
                            return fail("function prototype graph references an out-of-range closure child");
                        adjacency[parent].push_back(child);
                    }
                }
                pc += static_cast<size_t>(length);
            }
            std::sort(adjacency[parent].begin(), adjacency[parent].end());
            adjacency[parent].erase(std::unique(adjacency[parent].begin(), adjacency[parent].end()),
                                    adjacency[parent].end());
        }

        std::vector<uint8_t> state(count, 0);
        std::vector<size_t> order;
        order.reserve(count);
        for (size_t start = 0; start < count; ++start)
        {
            if (state[start] != 0)
                continue;
            state[start] = 1;
            std::vector<std::pair<size_t, size_t>> stack;
            stack.emplace_back(start, 0);
            while (!stack.empty())
            {
                const size_t node = stack.back().first;
                const auto& children = adjacency[node];
                if (stack.back().second == children.size())
                {
                    state[node] = 2;
                    order.push_back(node);
                    stack.pop_back();
                    continue;
                }
                const size_t child = children[stack.back().second];
                ++stack.back().second;
                if (state[child] == 0)
                {
                    state[child] = 1;
                    stack.emplace_back(child, 0);
                }
                else if (state[child] == 1)
                {
                    return fail("function prototype graph contains a cycle");
                }
            }
        }

        struct Expansion
        {
            uint64_t words = 0;
            uint64_t instances = 0;
            uint64_t depth = 0;
        };
        const auto saturatingAdd = [](uint64_t left, uint64_t right)
        {
            const uint64_t max = (std::numeric_limits<uint64_t>::max)();
            return left > max - right ? max : left + right;
        };
        std::vector<Expansion> sizes(count);
        for (size_t id : order)
        {
            const ProtoSnapshot& proto = snapshots_[id];
            Expansion accumulated;
            accumulated.words = static_cast<uint64_t>(proto.code.size());
            accumulated.instances = 1;
            accumulated.depth = 1;
            for (size_t pc = 0; pc < proto.code.size();)
            {
                const uint32_t word = proto.code[pc];
                const uint8_t op = static_cast<uint8_t>(word & 0xFFu);
                const int length = Luau::getOpLength(static_cast<LuauOpcode>(op));
                if (length != 1 && length != 2)
                    return fail("function contains an invalid instruction");
                if (pc + static_cast<size_t>(length) > proto.code.size())
                    return fail("function instruction stream ends on an AUX word");
                if (op == LOP_NEWCLOSURE || op == LOP_DUPCLOSURE)
                {
                    const int16_t d = static_cast<int16_t>((word >> 16) & 0xFFFFu);
                    if (d < 0)
                        return fail("function prototype graph has a negative child index");
                    const size_t index = static_cast<size_t>(d);
                    size_t child = 0;
                    if (op == LOP_NEWCLOSURE)
                    {
                        if (index >= proto.children.size())
                            return fail("function prototype graph references an out-of-range child-table index");
                        child = proto.children[index];
                    }
                    else
                    {
                        if (index >= proto.constants.size() ||
                            proto.constants[index].tag != LBC_CONSTANT_CLOSURE)
                            return fail("function DUPCLOSURE constant is not a closure");
                        child = proto.constants[index].closureId;
                    }
                    if (child >= count)
                        return fail("function prototype graph references an out-of-range closure child");
                    const Expansion& childSize = sizes[child];
                    accumulated.words = saturatingAdd(accumulated.words, childSize.words);
                    accumulated.instances = saturatingAdd(accumulated.instances, childSize.instances);
                    accumulated.depth = (std::max)(accumulated.depth, saturatingAdd(childSize.depth, 1));
                }
                pc += static_cast<size_t>(length);
            }
            sizes[id] = accumulated;
        }

        const Expansion& root = sizes[0];
        if (root.words > (16ull << 20) || root.instances > (256ull << 10) || root.depth > 1024ull)
            return fail("function exceeds the decompiler expansion budget");
        return true;
    }

    // Mirrors Tovek v3-beta's deserializer + bytecode_validate::validate /
    // admit_open_call_order so a malformed live prototype is refused locally
    // instead of producing a chunk Tovek rejects.
    bool ValidateProtoSnapshot(const ProtoSnapshot& proto)
    {
        const size_t n = proto.code.size();
        if (n == 0)
        {
            error_ = "function has an empty instruction stream";
            return false;
        }
        if (proto.numparams > proto.maxstacksize)
        {
            error_ = "function parameters exceed register stack";
            return false;
        }

        std::vector<ExpandedInstruction> code;
        if (!BuildExpandedInstructions(proto.code, code))
            return false;
        if (!ValidateSourceSpellings(proto, code))
            return false;

        auto fail = [&](const char* what)
        {
            error_ = what;
            return false;
        };
        const size_t maxStack = proto.maxstacksize;
        auto reg = [&](size_t index) { return index < maxStack; };
        auto constantAt = [&](size_t index) -> const ConstantSnapshot*
        { return index < proto.constants.size() ? &proto.constants[index] : nullptr; };
        auto isStringAt = [&](size_t index)
        {
            const ConstantSnapshot* constant = constantAt(index);
            return constant && constant->tag == LBC_CONSTANT_STRING;
        };
        auto isLiteralAt = [&](size_t index)
        {
            const ConstantSnapshot* constant = constantAt(index);
            return constant && IsLiteralConstant(*constant);
        };
        auto isScalarAt = [&](size_t index)
        {
            const ConstantSnapshot* constant = constantAt(index);
            return constant && IsScalarConstant(*constant);
        };
        auto validateTemplate = [&](size_t index)
        {
            const ConstantSnapshot* tpl = constantAt(index);
            if (!tpl || (tpl->tag != LBC_CONSTANT_TABLE && tpl->tag != LBC_CONSTANT_TABLE_WITH_CONSTANTS))
                return false;
            for (const auto& [key, value] : tpl->tablePairs)
            {
                if (static_cast<size_t>(key) >= index || !isScalarAt(key))
                    return false;
                if (value >= 0 && static_cast<size_t>(value) < index)
                {
                    const ConstantSnapshot* valueConstant = constantAt(static_cast<size_t>(value));
                    if (!valueConstant ||
                        !(valueConstant->tag == LBC_CONSTANT_NIL || IsScalarConstant(*valueConstant)))
                        return false;
                }
            }
            return true;
        };

        std::vector<uint8_t> targets(n, 0);
        auto target = [&](size_t pc, int64_t offset)
        {
            const int64_t to = static_cast<int64_t>(pc) + 1 + offset;
            if (to < 0 || to >= static_cast<int64_t>(n))
                return false;
            const size_t index = static_cast<size_t>(to);
            if (!code[index].start)
                return false;
            targets[index] = 1;
            return true;
        };

        for (size_t pc = 0; pc < n; ++pc)
        {
            if (!code[pc].start)
                continue;
            const ExpandedInstruction& insn = code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
            const size_t a = static_cast<size_t>(insn.a);
            const size_t b = static_cast<size_t>(insn.b);
            const size_t c = static_cast<size_t>(insn.c);

            if (insn.cls == ExpandedInstruction::kE)
            {
                if (op == LOP_JUMPX && !target(pc, static_cast<int64_t>(insn.e)))
                    return fail("invalid jump target");
                continue;
            }

            if (insn.cls == ExpandedInstruction::kAD)
            {
                switch (op)
                {
                case LOP_JUMP:
                case LOP_JUMPBACK:
                    if (!target(pc, static_cast<int64_t>(insn.d)))
                        return fail("invalid jump target");
                    break;
                case LOP_LOADN:
                    if (!reg(a))
                        return fail("invalid register");
                    break;
                case LOP_LOADK:
                    if (!reg(a) || !isLiteralAt(static_cast<size_t>(insn.d)))
                        return fail("invalid literal constant");
                    break;
                case LOP_DUPCLOSURE:
                    if (!reg(a) || !constantAt(static_cast<size_t>(insn.d)))
                        return fail("invalid closure constant");
                    break;
                case LOP_DUPTABLE:
                    if (!reg(a) || !validateTemplate(static_cast<size_t>(insn.d)))
                        return fail("invalid table template");
                    break;
                case LOP_LOADKX:
                    if (!reg(a) || !isLiteralAt(static_cast<size_t>(insn.aux)))
                        return fail("invalid literal constant");
                    break;
                case LOP_GETIMPORT:
                    if (!reg(a) || !constantAt(static_cast<size_t>(insn.d)))
                        return fail("invalid import constant");
                    {
                        const uint32_t count = insn.aux >> 30;
                        if (count == 0)
                            return fail("invalid import path");
                        for (uint32_t i = 0; i < count; ++i)
                        {
                            const uint32_t index = (insn.aux >> (20u - i * 10u)) & 1023u;
                            if (!isStringAt(static_cast<size_t>(index)))
                                return fail("invalid import path");
                        }
                    }
                    break;
                case LOP_NEWCLOSURE:
                {
                    const size_t childIndex = static_cast<size_t>(insn.d);
                    if (!reg(a) || childIndex >= proto.children.size() ||
                        proto.children[childIndex] >= protos_.size())
                        return fail("invalid child prototype");
                    break;
                }
                case LOP_FORNPREP:
                case LOP_FORNLOOP:
                case LOP_FORGPREP:
                case LOP_FORGPREP_INEXT:
                case LOP_FORGPREP_NEXT:
                    if (!reg(a + 2) || !target(pc, static_cast<int64_t>(insn.d)))
                        return fail("invalid jump target");
                    break;
                case LOP_FORGLOOP:
                {
                    const size_t count = static_cast<size_t>(insn.aux & 255u);
                    if (count == 0 || !reg(a + 2 + count) ||
                        !target(pc, static_cast<int64_t>(insn.d)))
                        return fail("invalid generic-for result count");
                    break;
                }
                case LOP_JUMPIFEQ:
                case LOP_JUMPIFLE:
                case LOP_JUMPIFLT:
                case LOP_JUMPIFNOTEQ:
                case LOP_JUMPIFNOTLE:
                case LOP_JUMPIFNOTLT:
                    if (!reg(a) || !reg(static_cast<size_t>(insn.aux)) ||
                        !target(pc, static_cast<int64_t>(insn.d)))
                        return fail("invalid jump target");
                    break;
                case LOP_JUMPXEQKN:
                case LOP_JUMPXEQKS:
                {
                    const ConstantSnapshot* constant = constantAt(static_cast<size_t>(insn.aux & 0xFFFFFFu));
                    const bool correctKind =
                        constant &&
                        ((op == LOP_JUMPXEQKN && constant->tag == LBC_CONSTANT_NUMBER) ||
                         (op == LOP_JUMPXEQKS && constant->tag == LBC_CONSTANT_STRING));
                    if (!reg(a) || !correctKind || !target(pc, static_cast<int64_t>(insn.d)))
                        return fail("invalid comparison constant");
                    break;
                }
                case LOP_JUMPIF:
                case LOP_JUMPIFNOT:
                case LOP_JUMPXEQKNIL:
                case LOP_JUMPXEQKB:
                case LOP_CMPPROTO:
                    if (!reg(a) || !target(pc, static_cast<int64_t>(insn.d)))
                        return fail("invalid jump target");
                    break;
                default:
                    break;
                }
                continue;
            }

            switch (op)
            {
            case LOP_BREAK:
                return fail("function contains a debugger BREAK");
            case LOP_NOP:
            case LOP_PREPVARARGS:
            case LOP_FASTCALL:
            case LOP_FASTCALL1:
            case LOP_FASTCALL2:
            case LOP_FASTCALL2K:
            case LOP_FASTCALL3:
            case LOP_FASTPCALL:
                break;
            case LOP_LOADNIL:
            case LOP_NEWTABLE:
                if (!reg(a))
                    return fail("invalid register");
                break;
            case LOP_LOADKX:
                if (!reg(a) || !isLiteralAt(static_cast<size_t>(insn.aux)))
                    return fail("invalid literal constant");
                break;
            case LOP_LOADB:
                if (!reg(a))
                    return fail("invalid register");
                if (insn.c != 0 && !target(pc, static_cast<int64_t>(insn.c)))
                    return fail("invalid jump target");
                break;
            case LOP_CLOSEUPVALS:
                if (a > maxStack)
                    return fail("invalid close register");
                break;
            case LOP_GETUPVAL:
            case LOP_SETUPVAL:
                if (!reg(a) || b >= static_cast<size_t>(proto.nups))
                    return fail("invalid upvalue");
                break;
            case LOP_CAPTURE:
                if (insn.a == 0 || insn.a == 1)
                {
                    if (!reg(b))
                        return fail("invalid capture operand");
                }
                else if (insn.a == 2)
                {
                    if (b >= static_cast<size_t>(proto.nups))
                        return fail("invalid capture operand");
                }
                else
                {
                    return fail("invalid capture operand");
                }
                break;
            case LOP_GETGLOBAL:
            case LOP_SETGLOBAL:
                if (!reg(a) || !isStringAt(static_cast<size_t>(insn.aux)))
                    return fail("invalid string constant");
                break;
            case LOP_GETTABLEKS:
            case LOP_SETTABLEKS:
            case LOP_GETUDATAKS:
            case LOP_SETUDATAKS:
            {
                const uint32_t mask =
                    (op == LOP_GETUDATAKS || op == LOP_SETUDATAKS) ? 0xFFFFu : 0xFFFFFFFFu;
                if (!reg(a) || !reg(b) || !isStringAt(static_cast<size_t>(insn.aux & mask)))
                    return fail("invalid string constant");
                break;
            }
            case LOP_NAMECALL:
            case LOP_NAMECALLUDATA:
            {
                const uint32_t mask = (op == LOP_NAMECALLUDATA) ? 0xFFFFu : 0xFFFFFFFFu;
                if (!reg(a + 1) || !reg(b) || !isStringAt(static_cast<size_t>(insn.aux & mask)))
                    return fail("invalid string constant");
                break;
            }
            case LOP_MOVE:
            case LOP_NOT:
            case LOP_MINUS:
            case LOP_LENGTH:
            case LOP_GETTABLEN:
            case LOP_SETTABLEN:
                if (!reg(a) || !reg(b))
                    return fail("invalid register");
                break;
            case LOP_CALL:
            case LOP_CALLFB:
            case LOP_NATIVECALL:
                if (!reg(a))
                    return fail("invalid register");
                if (b > 1 && !reg(a + b - 1))
                    return fail("invalid register");
                if (c > 1 && !reg(a + c - 2))
                    return fail("invalid register");
                break;
            case LOP_RETURN:
            case LOP_GETVARARGS:
                if (b > 1 && !reg(a + b - 2))
                    return fail("invalid register");
                break;
            case LOP_SETLIST:
                if (!reg(a) || insn.aux == 0)
                    return fail("invalid SETLIST index");
                if (c > 1 && !reg(b + c - 2))
                    return fail("invalid register");
                break;
            case LOP_ADDK:
            case LOP_SUBK:
            case LOP_MULK:
            case LOP_DIVK:
            case LOP_MODK:
            case LOP_POWK:
            case LOP_ANDK:
            case LOP_ORK:
            case LOP_IDIVK:
                if (!reg(a) || !reg(b) || !isLiteralAt(c))
                    return fail("invalid literal constant");
                break;
            case LOP_SUBRK:
            case LOP_DIVRK:
                if (!reg(a) || !isLiteralAt(b) || !reg(c))
                    return fail("invalid literal constant");
                break;
            case LOP_GETTABLE:
            case LOP_SETTABLE:
            case LOP_ADD:
            case LOP_SUB:
            case LOP_MUL:
            case LOP_DIV:
            case LOP_MOD:
            case LOP_POW:
            case LOP_AND:
            case LOP_OR:
            case LOP_IDIV:
            case LOP_CONCAT:
                if (!reg(a) || !reg(b) || !reg(c))
                    return fail("invalid register");
                if (op == LOP_CONCAT && b >= c)
                    return fail("invalid CONCAT register range");
                break;
            default:
                break;
            }
        }

        bool genericLoops = false;
        bool units = false;
        for (size_t pc = 0; pc < n; ++pc)
        {
            if (!code[pc].start)
                continue;
            const LuauOpcode op = static_cast<LuauOpcode>(code[pc].op);
            genericLoops = genericLoops || op == LOP_FORGPREP || op == LOP_FORGPREP_INEXT ||
                            op == LOP_FORGPREP_NEXT || op == LOP_FORGLOOP;
            units = units || op == LOP_NEWCLOSURE || op == LOP_DUPCLOSURE || op == LOP_CAPTURE ||
                    op == LOP_NAMECALL || op == LOP_NAMECALLUDATA;
        }

        std::vector<uint8_t> paired(genericLoops ? n : 0, 0);
        for (size_t pc = 0; pc < paired.size(); ++pc)
        {
            if (!code[pc].start)
                continue;
            const ExpandedInstruction& insn = code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
            if (insn.cls != ExpandedInstruction::kAD ||
                (op != LOP_FORGPREP && op != LOP_FORGPREP_INEXT && op != LOP_FORGPREP_NEXT))
                continue;
            const size_t step = LoopJumpTarget(code, pc, insn.d);
            bool matched = false;
            if (step < n && code[step].start)
            {
                const ExpandedInstruction& stepInsn = code[step];
                if (stepInsn.cls == ExpandedInstruction::kAD &&
                    static_cast<LuauOpcode>(stepInsn.op) == LOP_FORGLOOP && stepInsn.a == insn.a &&
                    !paired[step])
                {
                    paired[step] = 1;
                    matched = true;
                }
            }
            if (!matched)
                return fail("invalid FORGPREP/FORGLOOP pair");
        }
        for (size_t pc = 0; pc < paired.size(); ++pc)
        {
            if (!code[pc].start)
                continue;
            const ExpandedInstruction& insn = code[pc];
            if (insn.cls == ExpandedInstruction::kAD &&
                static_cast<LuauOpcode>(insn.op) == LOP_FORGLOOP &&
                (paired.empty() || !paired[pc]))
                return fail("FORGLOOP without FORGPREP");
        }

        bool hasTop = false;
        size_t top = 0;
        for (size_t pc = 0; pc < n; ++pc)
        {
            if (!code[pc].start)
                continue;
            if (targets[pc])
                hasTop = false;
            const ExpandedInstruction& insn = code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
            const size_t a = static_cast<size_t>(insn.a);
            const size_t b = static_cast<size_t>(insn.b);
            const size_t c = static_cast<size_t>(insn.c);
            if (insn.cls == ExpandedInstruction::kBC)
            {
                switch (op)
                {
                case LOP_CALL:
                case LOP_CALLFB:
                    if (b == 0)
                    {
                        if (!(hasTop && top > a))
                            return fail("invalid open result list");
                        hasTop = false;
                    }
                    if (c == 0)
                    {
                        hasTop = true;
                        top = a;
                    }
                    break;
                case LOP_GETVARARGS:
                    if (!proto.is_vararg)
                        return fail("invalid open result list");
                    if (b == 0)
                    {
                        hasTop = true;
                        top = a;
                    }
                    break;
                case LOP_RETURN:
                    if (b == 0)
                    {
                        if (!(hasTop && top >= a))
                            return fail("invalid open result list");
                        hasTop = false;
                    }
                    hasTop = false;
                    break;
                case LOP_SETLIST:
                    if (c == 0)
                    {
                        if (!(hasTop && top >= b))
                            return fail("invalid open result list");
                        hasTop = false;
                    }
                    break;
                case LOP_LOADB:
                    if (c != 0)
                        hasTop = false;
                    break;
                default:
                    break;
                }
            }
            else if (insn.cls == ExpandedInstruction::kAD)
            {
                switch (op)
                {
                case LOP_JUMP:
                case LOP_JUMPBACK:
                case LOP_JUMPIF:
                case LOP_JUMPIFNOT:
                case LOP_JUMPIFEQ:
                case LOP_JUMPIFLE:
                case LOP_JUMPIFLT:
                case LOP_JUMPIFNOTEQ:
                case LOP_JUMPIFNOTLE:
                case LOP_JUMPIFNOTLT:
                case LOP_JUMPXEQKNIL:
                case LOP_JUMPXEQKB:
                case LOP_JUMPXEQKN:
                case LOP_JUMPXEQKS:
                case LOP_FORNPREP:
                case LOP_FORNLOOP:
                case LOP_FORGPREP:
                case LOP_FORGPREP_INEXT:
                case LOP_FORGPREP_NEXT:
                case LOP_FORGLOOP:
                    hasTop = false;
                    break;
                default:
                    break;
                }
            }
            else if (op == LOP_JUMPX)
            {
                hasTop = false;
            }
        }

        std::vector<uint8_t> captured(units ? n : 0, 0);
        for (size_t pc = 0; pc < captured.size(); ++pc)
        {
            if (!code[pc].start)
                continue;
            const ExpandedInstruction& insn = code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
            if (insn.cls == ExpandedInstruction::kAD && (op == LOP_NEWCLOSURE || op == LOP_DUPCLOSURE))
            {
                const size_t dIndex = static_cast<size_t>(insn.d);
                size_t childId = 0;
                bool haveChild = false;
                if (op == LOP_NEWCLOSURE)
                {
                    if (dIndex < proto.children.size())
                    {
                        childId = proto.children[dIndex];
                        haveChild = true;
                    }
                }
                else if (dIndex < proto.constants.size() &&
                         proto.constants[dIndex].tag == LBC_CONSTANT_CLOSURE)
                {
                    childId = proto.constants[dIndex].closureId;
                    haveChild = true;
                }
                if (!haveChild || childId >= protos_.size())
                    return fail("invalid closure prototype");
                ProtoHeader childHeader;
                if (!ReadProtoHeader(protos_[childId], childHeader))
                    return fail("invalid closure prototype");
                const size_t captureCount = static_cast<size_t>(childHeader.nups);
                for (size_t offset = 1; offset <= captureCount; ++offset)
                {
                    const size_t at = pc + offset;
                    if (at >= n)
                        return fail("invalid closure capture list");
                    const ExpandedInstruction& cap = code[at];
                    if (!(cap.cls == ExpandedInstruction::kBC &&
                          static_cast<LuauOpcode>(cap.op) == LOP_CAPTURE) ||
                        targets[at])
                        return fail("invalid closure capture list");
                    captured[at] = 1;
                }
            }
            else if (insn.cls == ExpandedInstruction::kBC &&
                     (op == LOP_NAMECALL || op == LOP_NAMECALLUDATA))
            {
                const size_t callPc = pc + 2;
                if (callPc >= n)
                    return fail("invalid method call");
                const ExpandedInstruction& call = code[callPc];
                const LuauOpcode callOp = static_cast<LuauOpcode>(call.op);
                if (!(call.cls == ExpandedInstruction::kBC &&
                      (callOp == LOP_CALL || callOp == LOP_CALLFB) && call.a == insn.a) ||
                    targets[callPc])
                    return fail("invalid method call");
            }
            else if (insn.cls == ExpandedInstruction::kBC && op == LOP_CAPTURE)
            {
                if (captured.empty() || !captured[pc])
                    return fail("capture outside a closure");
            }
        }

        for (const ConstantSnapshot& constant : proto.constants)
        {
            if (constant.tag == LBC_CONSTANT_STRING)
            {
                if (static_cast<size_t>(constant.stringId) > strings_.size())
                    return fail("invalid string index");
            }
            else if (constant.tag == LBC_CONSTANT_CLOSURE)
            {
                if (static_cast<size_t>(constant.closureId) >= protos_.size())
                    return fail("invalid closure index");
            }
        }

        if (static_cast<size_t>(proto.debugnameId) > strings_.size())
            return fail("invalid debug function name");
        if (proto.hasDebug)
        {
            if (proto.upvalueNames.size() != static_cast<size_t>(proto.nups))
                return fail("debug upvalue count mismatch");
            for (uint32_t nameId : proto.upvalueNames)
            {
                if (nameId != 0 && static_cast<size_t>(nameId) > strings_.size())
                    return fail("invalid debug upvalue name");
            }
            for (const LocalSnapshot& local : proto.locals)
            {
                if (local.nameId != 0 && static_cast<size_t>(local.nameId) > strings_.size())
                    return fail("invalid debug local name");
                if (local.reg >= proto.maxstacksize)
                    return fail("invalid debug local register");
                if (local.startpc > local.endpc || static_cast<size_t>(local.endpc) > n ||
                    (local.startpc == local.endpc && static_cast<size_t>(local.startpc) >= n))
                    return fail("invalid debug local lifetime");
            }
        }

        auto fastcallFallbackConsumer = [&](size_t start, size_t& consumerOut)
        {
            const ExpandedInstruction& jump = code[start];
            if (jump.cls != ExpandedInstruction::kBC)
                return false;
            const LuauOpcode jumpOp = static_cast<LuauOpcode>(jump.op);
            if (jumpOp != LOP_FASTCALL && jumpOp != LOP_FASTPCALL)
                return false;
            const size_t consumer = start + 1 + static_cast<size_t>(jump.c);
            if (consumer >= n)
                return false;
            const ExpandedInstruction& call = code[consumer];
            if (call.cls != ExpandedInstruction::kBC || static_cast<LuauOpcode>(call.op) != LOP_CALL ||
                call.b != 0)
                return false;
            const size_t callee = static_cast<size_t>(call.a);
            size_t at = start + 1;
            while (at < consumer)
            {
                const ExpandedInstruction& load = code[at];
                bool loadsCallee = false;
                if (load.cls == ExpandedInstruction::kAD)
                {
                    if (static_cast<LuauOpcode>(load.op) == LOP_GETIMPORT &&
                        static_cast<size_t>(load.a) == callee)
                        loadsCallee = true;
                }
                else if (load.cls == ExpandedInstruction::kBC)
                {
                    const LuauOpcode loadOp = static_cast<LuauOpcode>(load.op);
                    switch (loadOp)
                    {
                    case LOP_GETGLOBAL:
                    case LOP_MOVE:
                    case LOP_GETUPVAL:
                        loadsCallee = static_cast<size_t>(load.a) == callee;
                        break;
                    case LOP_GETTABLEKS:
                        loadsCallee = static_cast<size_t>(load.a) == callee &&
                                      static_cast<size_t>(load.b) <= callee;
                        break;
                    default:
                        break;
                    }
                }
                if (!loadsCallee)
                    return false;
                at += 1 + (HasAux(load.op) ? 1 : 0);
            }
            if (at != consumer)
                return false;
            consumerOut = consumer;
            return true;
        };

        bool openCall = false;
        for (size_t pc = 0; pc < n;)
        {
            if (!code[pc].start)
            {
                ++pc;
                continue;
            }
            if (openCall)
            {
                size_t consumer = 0;
                if (fastcallFallbackConsumer(pc, consumer))
                    pc = consumer;
            }
            if (openCall)
            {
                const ExpandedInstruction& insn = code[pc];
                const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
                bool nativeConsumer = false;
                if (insn.cls == ExpandedInstruction::kBC)
                {
                    nativeConsumer = ((op == LOP_CALL || op == LOP_CALLFB || op == LOP_RETURN) &&
                                      insn.b == 0) ||
                                     (op == LOP_SETLIST && insn.c == 0);
                }
                bool methodConsumer = false;
                if (insn.cls == ExpandedInstruction::kBC &&
                    (op == LOP_NAMECALL || op == LOP_NAMECALLUDATA) && pc + 2 < n)
                {
                    const ExpandedInstruction& call = code[pc + 2];
                    const LuauOpcode callOp = static_cast<LuauOpcode>(call.op);
                    methodConsumer = call.cls == ExpandedInstruction::kBC &&
                                     (callOp == LOP_CALL || callOp == LOP_CALLFB) && call.b == 0;
                }
                bool inert = false;
                if (insn.cls == ExpandedInstruction::kBC)
                {
                    switch (op)
                    {
                    case LOP_NOP:
                    case LOP_NATIVECALL:
                    case LOP_CLOSEUPVALS:
                    case LOP_FASTCALL:
                    case LOP_FASTCALL1:
                    case LOP_FASTCALL2:
                    case LOP_FASTCALL2K:
                    case LOP_FASTCALL3:
                    case LOP_FASTPCALL:
                        inert = true;
                        break;
                    default:
                        break;
                    }
                }
                else if (insn.cls == ExpandedInstruction::kE && op == LOP_COVERAGE)
                {
                    inert = true;
                }
                if (!nativeConsumer && !methodConsumer && !inert)
                    return fail(
                        "cannot preserve open call results across an operation without a tuple-order proof");
            }

            const ExpandedInstruction& insn = code[pc];
            const LuauOpcode op = static_cast<LuauOpcode>(insn.op);
            if (insn.cls == ExpandedInstruction::kBC)
            {
                if (op == LOP_CALL || op == LOP_CALLFB)
                {
                    if (insn.b == 0)
                        openCall = false;
                    if (insn.c == 0)
                        openCall = true;
                }
                else if ((op == LOP_GETVARARGS && insn.b == 0) || op == LOP_RETURN ||
                         (op == LOP_SETLIST && insn.c == 0))
                {
                    openCall = false;
                }
            }
            pc += 1 + (HasAux(insn.op) ? 1 : 0);
        }
        return true;
    }

    void SerializeProto(const ProtoSnapshot& proto, std::string& body)
    {
        WriteU8(body, proto.maxstacksize);
        WriteU8(body, proto.numparams);
        WriteU8(body, proto.nups);
        WriteU8(body, proto.is_vararg);
        WriteU8(body, proto.flags);
        WriteVarInt(body, 0); // typeinfo length
        WriteVarInt(body, static_cast<uint32_t>(proto.code.size()));
        for (uint32_t word : proto.code)
            WriteU32(body, word);
        WriteVarInt(body, static_cast<uint32_t>(proto.constants.size()));
        for (const ConstantSnapshot& constant : proto.constants)
        {
            WriteU8(body, constant.tag);
            switch (constant.tag)
            {
            case LBC_CONSTANT_NIL:
                break;
            case LBC_CONSTANT_BOOLEAN:
                WriteU8(body, constant.boolean ? 1 : 0);
                break;
            case LBC_CONSTANT_NUMBER:
                WriteF64(body, constant.number);
                break;
            case LBC_CONSTANT_STRING:
                WriteVarInt(body, constant.stringId);
                break;
            case LBC_CONSTANT_IMPORT:
                WriteU32(body, constant.importAux);
                break;
            case LBC_CONSTANT_VECTOR:
                for (float component : constant.vector)
                    WriteF32(body, component);
                break;
            case LBC_CONSTANT_CLOSURE:
                WriteVarInt(body, constant.closureId);
                break;
            case LBC_CONSTANT_TABLE:
                WriteVarInt(body, static_cast<uint32_t>(constant.tablePairs.size()));
                for (const auto& [key, ignored] : constant.tablePairs)
                {
                    (void)ignored;
                    WriteVarInt(body, key);
                }
                break;
            case LBC_CONSTANT_TABLE_WITH_CONSTANTS:
                WriteVarInt(body, static_cast<uint32_t>(constant.tablePairs.size()));
                for (const auto& [key, value] : constant.tablePairs)
                {
                    WriteVarInt(body, key);
                    WriteI32(body, value);
                }
                break;
            default:
                break;
            }
        }
        WriteVarInt(body, static_cast<uint32_t>(proto.children.size()));
        for (uint32_t child : proto.children)
            WriteVarInt(body, child);
        WriteVarInt(body, proto.linedefined);
        WriteVarInt(body, proto.debugnameId);
        WriteU8(body, 0); // no line info
        WriteU8(body, proto.hasDebug ? 1 : 0);
        if (proto.hasDebug)
        {
            WriteVarInt(body, static_cast<uint32_t>(proto.locals.size()));
            for (const LocalSnapshot& local : proto.locals)
            {
                WriteVarInt(body, local.nameId);
                WriteVarInt(body, local.startpc);
                WriteVarInt(body, local.endpc);
                WriteU8(body, local.reg);
            }
            WriteVarInt(body, static_cast<uint32_t>(proto.upvalueNames.size()));
            for (uint32_t nameId : proto.upvalueNames)
                WriteVarInt(body, nameId);
        }
        WriteVarInt(body, 0); // v11+ empty feedback vector
        if ((proto.flags & LPF_INLINABLE) != 0)
            WriteVarInt64(body, proto.cost);
    }

    std::vector<Proto*> protos_;
    std::unordered_map<Proto*, uint32_t> protoIds_;
    std::vector<ProtoSnapshot> snapshots_;
    std::vector<std::string> strings_;
    std::unordered_map<std::string, uint32_t> stringIds_;
    size_t totalStringBytes_ = 0;
    std::string error_;
};

bool ReadRootProto(lua_State* L, int index, Proto*& out, std::string& error)
{
    out = nullptr;
    if (lua_type(L, index) != LUA_TFUNCTION)
    {
        error = "function expected";
        return false;
    }
    const TValue* value = luaA_toobject(L, index);
    if (!value || value->tt != LUA_TFUNCTION || !value->value.gc)
    {
        error = "invalid function";
        return false;
    }
    ClosureHeader closure;
    if (!ReadClosureHeader(reinterpret_cast<const Closure*>(value->value.gc), closure))
    {
        error = "could not read function closure";
        return false;
    }
    if (closure.isC)
    {
        error = "cannot decompile a C function";
        return false;
    }
    if (!closure.proto)
    {
        error = "function has no prototype";
        return false;
    }
    out = closure.proto;
    return true;
}
} // namespace

bool SerializeFunctionBytecode(lua_State* L, int index, std::string& out, std::string& error)
{
    index = lua_absindex(L, index);
    Proto* root = nullptr;
    if (!ReadRootProto(L, index, root, error))
        return false;
    FunctionBytecodeBuilder builder;
    if (!builder.Build(root, out, error))
    {
        out.clear();
        if (error.empty())
            error = "could not serialise function bytecode";
        return false;
    }
    return true;
}
} // namespace Miscellaneous
