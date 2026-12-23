#include "client/env/libs/reflection/reflection.hpp"

#include "client/env/env.hpp"
#include "client/env/hooks/hooks.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"
#include "utils/utils.hpp"

#include <lgc.h>
#include <lmem.h>
#include <lobject.h>

#include <atomic>
#include <cstring>

namespace Reflection
{
std::unordered_map<uintptr_t, std::unordered_map<uintptr_t, bool>> scriptable_overrides;
std::unordered_map<uintptr_t, std::unordered_map<std::string, CallbackRecord>> callback_values;
static std::recursive_mutex g_callbackMutex;

// Hot-path flags: index/newindex hooks run ScopedScriptable and callback
// tracking on every Instance access. Until a script actually stores an
// override/callback, skip the Lua registry lookups and mutex work entirely.
static std::atomic<bool> g_hasTrackedCallbacks{false};
static std::atomic<bool> g_anyScriptableOverride{false};
static std::atomic<uint64_t> g_scriptableEpoch{1};
static std::mutex g_scriptableGlobalsMutex;
static std::unordered_set<global_State*> g_scriptableGlobals;

static bool globalHasScriptableOverride(global_State* g)
{
    if (!g || !g_anyScriptableOverride.load(std::memory_order_acquire))
        return false;
    thread_local uint64_t cachedEpoch = 0;
    thread_local global_State* cachedGlobal = nullptr;
    thread_local bool cachedValue = false;
    const uint64_t epoch = g_scriptableEpoch.load(std::memory_order_acquire);
    if (cachedEpoch == epoch && cachedGlobal == g)
        return cachedValue;
    bool value = false;
    {
        std::lock_guard<std::mutex> lk(g_scriptableGlobalsMutex);
        value = g_scriptableGlobals.contains(g);
    }
    cachedEpoch = epoch;
    cachedGlobal = g;
    cachedValue = value;
    return value;
}

static void markScriptableOverrideGlobal(global_State* g)
{
    if (!g)
        return;
    {
        std::lock_guard<std::mutex> lk(g_scriptableGlobalsMutex);
        g_scriptableGlobals.insert(g);
    }
    g_anyScriptableOverride.store(true, std::memory_order_release);
    g_scriptableEpoch.fetch_add(1, std::memory_order_release);
}

bool can_read(uintptr_t address, size_t size) noexcept
{
    if (address < 0x10000)
        return false;

    MEMORY_BASIC_INFORMATION mbi = {};
    if (VirtualQuery(reinterpret_cast<void*>(address), &mbi, sizeof(mbi)) == 0)
        return false;

    if (mbi.State != MEM_COMMIT || (mbi.Protect & (PAGE_NOACCESS | PAGE_GUARD)))
        return false;

    uintptr_t regionEnd = reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
    return address + size >= address && address + size <= regionEnd;
}

uintptr_t seh_read_ptr(uintptr_t addr) noexcept
{
    __try
    {
        return *reinterpret_cast<uintptr_t*>(addr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}
bool seh_write_u32(uintptr_t addr, uint32_t val) noexcept
{
    __try
    {
        *reinterpret_cast<uint32_t*>(addr) = val;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
uint32_t seh_read_u32(uintptr_t addr) noexcept
{
    __try
    {
        return *reinterpret_cast<uint32_t*>(addr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return 0;
    }
}

static bool SafeMemcpy(void* dst, const void* src, size_t size) noexcept
{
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

static bool TryReadByte(const unsigned char* addr, unsigned char& out) noexcept
{
    __try
    {
        out = *addr;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

template <typename T> static bool read_value(std::uintptr_t address, T& result)
{
    static_assert(std::is_trivially_copyable_v<T>);

    if (!address || !can_read(address, sizeof(T)))
        return false;

    return SafeMemcpy(&result, reinterpret_cast<const void*>(address), sizeof(T));
}

namespace Checker
{
static bool CheckPointer(uintptr_t Address)
{
    __try
    {
        if (Address < 0x10000)
        {
            return false;
        }

        MEMORY_BASIC_INFORMATION MemoryInfo = {};
        if (VirtualQuery(reinterpret_cast<LPCVOID>(Address), &MemoryInfo, sizeof(MemoryInfo)) == 0)
        {
            return false;
        }

        if (MemoryInfo.State != MEM_COMMIT)
        {
            return false;
        }

        if (MemoryInfo.Protect & (PAGE_GUARD | PAGE_NOACCESS))
        {
            return false;
        }

        return (MemoryInfo.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                                      PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)) != 0;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}
} // namespace Checker

static bool read_name_object_string(uintptr_t nameObj, std::string& out)
{
    if (!nameObj || !can_read(nameObj, 0x20))
        return false;

    // NameEntry begins with an MSVC std::string: 16-byte inline buffer,
    // size at +0x10, capacity at +0x18. Short names live inline; longer
    // names store a heap pointer in the first 8 bytes.
    size_t size = 0;
    size_t capacity = 0;
    if (!read_value(nameObj + 0x10, size) || !read_value(nameObj + 0x18, capacity))
        return false;
    if (size == 0 || size > 0x400 || capacity > 0x10000 || size > capacity)
        return false;

    uintptr_t dataAddr = nameObj;
    if (capacity >= 16)
    {
        if (!read_value(nameObj, dataAddr) || !dataAddr || !can_read(dataAddr, size))
            return false;
    }
    else if (!can_read(nameObj, size))
    {
        return false;
    }

    char buffer[0x401] = {};
    if (!SafeMemcpy(buffer, reinterpret_cast<const void*>(dataAddr), size))
        return false;
    for (size_t i = 0; i < size; ++i)
    {
        const unsigned char c = static_cast<unsigned char>(buffer[i]);
        if (c < 0x20 || c > 0x7E)
            return false;
    }
    out.assign(buffer, size);
    return true;
}

// Bounded copy of a raw C string: validates every byte under SEH and
// requires a terminator within the cap, so callers never receive a bare
// pointer that strcmp/std::string would scan unboundedly.
static const char* copy_bounded_cstring(const char* str)
{
    if (!str)
        return nullptr;
    static thread_local std::string buffer;
    constexpr size_t kMaxName = 256;
    const auto* bytes = reinterpret_cast<const unsigned char*>(str);
    size_t len = 0;
    while (len < kMaxName)
    {
        unsigned char c = 0;
        if (!TryReadByte(bytes + len, c))
            return nullptr;
        if (c == '\0')
        {
            buffer.assign(str, len);
            return buffer.c_str();
        }
        if (c < 0x20 || c > 0x7E)
            return nullptr;
        ++len;
    }
    return nullptr;
}

const char* get_property_name(uintptr_t prop)
{
    if (!prop)
        return nullptr;

    uintptr_t namePtr = 0;
    if (read_value(prop + 0x8, namePtr) && namePtr)
    {
        thread_local std::string nameBuffer;
        if (read_name_object_string(namePtr, nameBuffer))
            return nameBuffer.c_str();

        // Fallback for layouts where +0x8 is a direct C string pointer.
        if (const char* copied = copy_bounded_cstring(reinterpret_cast<const char*>(namePtr)))
            return copied;
    }

    if (const char* copied = copy_bounded_cstring(reinterpret_cast<const char*>(prop + 0x8)))
        return copied;

    if (can_read(prop + Offsets::Instance::Name, sizeof(uintptr_t)))
    {
        uintptr_t altNamePtr = seh_read_ptr(prop + Offsets::Instance::Name);
        if (altNamePtr)
        {
            if (const char* copied = copy_bounded_cstring(reinterpret_cast<const char*>(altNamePtr)))
                return copied;
        }
    }

    return nullptr;
}

static void collect_class_properties(std::uintptr_t classDescriptor, std::vector<uintptr_t>& props);

uintptr_t get_instance_prop_by_name(lua_State* L, uintptr_t instance, const char* propName)
{
    (void)L;
    if (!instance || !propName || !can_read(instance + Offsets::Instance::ClassDescriptor, sizeof(uintptr_t)))
        return 0;

    uintptr_t classDescriptor = seh_read_ptr(instance + Offsets::Instance::ClassDescriptor);
    if (!classDescriptor)
        return 0;

    std::vector<uintptr_t> props;
    collect_class_properties(classDescriptor, props);
    for (uintptr_t prop : props)
    {
        const char* name = get_property_name(prop);
        if (name && std::strcmp(name, propName) == 0)
            return prop;
    }

    return 0;
}

static void collect_class_properties(std::uintptr_t classDescriptor, std::vector<uintptr_t>& props)
{
    constexpr std::uintptr_t PropertyMapOffset = ClientOffsets::RobloxProperty::PropertyMapOffset;
    constexpr std::uintptr_t PropertyCountOffset = PropertyMapOffset;
    constexpr std::uintptr_t PropertyCapacityOffset = PropertyMapOffset + 0x4;
    constexpr std::uintptr_t PropertyTableOffset = PropertyMapOffset + 0x20;
    constexpr std::uintptr_t BucketMaskOffset = ClientOffsets::MemberMap::Mask;
    constexpr std::uintptr_t PropertyEntrySize = 0x10;
    constexpr std::uint32_t MaxProperties = 8192;

    std::uintptr_t propertyTable = 0;
    std::uint32_t propertyCount = 0;
    std::uint32_t capacity = 0;
    std::uint32_t bucketMask = 0;
    if (!read_value(classDescriptor + PropertyTableOffset, propertyTable) || !propertyTable)
        return;
    if (!read_value(classDescriptor + PropertyCountOffset, propertyCount) || propertyCount == 0)
        return;

    // Only the first Count entry slots are live. Slots up to Mask+1 can hold
    // stale pointers to descriptors from unrelated classes (for example
    // Fire's table tail carries FloatCurve.ValuesAndTimes); invoking such a
    // getter against the wrong instance corrupts the engine heap.
    if (!read_value(classDescriptor + PropertyCapacityOffset, capacity) || capacity == 0 ||
        propertyCount > capacity || capacity > MaxProperties)
        return;
    if (!read_value(classDescriptor + BucketMaskOffset, bucketMask) || bucketMask == 0xFFFFFFFFu ||
        propertyCount > bucketMask + 1)
        return;

    for (std::uint32_t i = 0; i < propertyCount; ++i)
    {
        std::uintptr_t descriptor = 0;
        if (!read_value(propertyTable + static_cast<std::uintptr_t>(i) * PropertyEntrySize, descriptor) ||
            !descriptor)
            continue;
        if (can_read(descriptor + Offsets::Instance::PropertyDescriptorBitFlags, sizeof(uint32_t)) &&
            get_property_name(descriptor))
        {
            props.push_back(descriptor);
        }
    }
}

std::vector<uintptr_t> get_all_properties_for_instance(uintptr_t instance)
{
    std::vector<uintptr_t> props;

    if (!instance || !can_read(instance + Offsets::Instance::ClassDescriptor, sizeof(uintptr_t)))
        return props;

    uintptr_t classDescriptor = seh_read_ptr(instance + Offsets::Instance::ClassDescriptor);
    if (!classDescriptor)
        return props;

    collect_class_properties(classDescriptor, props);
    return props;
}

void ResetLibraryState(lua_State* L)
{
    if (L)
    {
        std::vector<CallbackRecord> records;
        {
            std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
            for (auto& [instance, props] : callback_values)
            {
                (void)instance;
                for (auto& [name, record] : props)
                {
                    (void)name;
                    records.push_back(record);
                }
            }
            callback_values.clear();
        }
        for (const CallbackRecord& record : records)
        {
            // Refs belong to the registry of the global that created them;
            // unref only on that global (records from other globals are
            // dropped with their dying global instead of corrupting ours).
            if (record.Global && record.Global != L->global)
                continue;
            if (record.FunctionRef != LUA_NOREF)
                lua_unref(L, record.FunctionRef);
            if (record.ThreadRef != LUA_NOREF)
                lua_unref(L, record.ThreadRef);
        }
    }
    {
        std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
        scriptable_overrides.clear();
        callback_values.clear();
    }
    {
        std::lock_guard<std::mutex> lk(g_scriptableGlobalsMutex);
        if (L && L->global)
            g_scriptableGlobals.erase(L->global);
        else
            g_scriptableGlobals.clear();
        g_anyScriptableOverride.store(!g_scriptableGlobals.empty(), std::memory_order_release);
    }
    g_scriptableEpoch.fetch_add(1, std::memory_order_release);
    g_hasTrackedCallbacks.store(false, std::memory_order_release);
}

void TrackCallbackValue(lua_State* L, int instanceIndex, int propertyIndex, int valueIndex)
{
    std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
    if (!L || !lua_isuserdata(L, instanceIndex) || !lua_isstring(L, propertyIndex) || !lua_isfunction(L, valueIndex))
        return;

    uintptr_t instance = 0;
    void* userdata = lua_touserdata(L, instanceIndex);
    if (!userdata || lua_objlen(L, instanceIndex) < sizeof(uintptr_t) ||
        !can_read(reinterpret_cast<uintptr_t>(userdata)) ||
        !(instance = *reinterpret_cast<uintptr_t*>(userdata)))
        return;

    const char* property = lua_tostring(L, propertyIndex);
    if (!property || !property[0])
        return;

    lua_pushvalue(L, valueIndex);
    const int functionRef = lua_ref(L, -1);
    lua_pop(L, 1);
    lua_pushthread(L);
    const int threadRef = lua_ref(L, -1);
    lua_pop(L, 1);
    auto& perInstance = callback_values[instance];
    if (auto existing = perInstance.find(property); existing != perInstance.end())
    {
        const bool ownGlobal = existing->second.Global == nullptr || existing->second.Global == L->global;
        if (ownGlobal && existing->second.FunctionRef != LUA_NOREF)
            lua_unref(L, existing->second.FunctionRef);
        if (ownGlobal && existing->second.ThreadRef != LUA_NOREF)
            lua_unref(L, existing->second.ThreadRef);
    }
    perInstance[property] = {functionRef, Shared::StateGeneration.load(), threadRef, false, L->global};
    g_hasTrackedCallbacks.store(true, std::memory_order_release);
}

void ClearTrackedCallback(lua_State* L, int instanceIndex, int propertyIndex)
{
    if (!g_hasTrackedCallbacks.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
    if (!L || !lua_isuserdata(L, instanceIndex) || !lua_isstring(L, propertyIndex))
        return;

    uintptr_t instance = 0;
    void* userdata = lua_touserdata(L, instanceIndex);
    if (!userdata || lua_objlen(L, instanceIndex) < sizeof(uintptr_t) ||
        !can_read(reinterpret_cast<uintptr_t>(userdata)) ||
        !(instance = *reinterpret_cast<uintptr_t*>(userdata)))
        return;

    const char* property = lua_tostring(L, propertyIndex);
    if (!property || !property[0])
        return;

    auto instanceIt = callback_values.find(instance);
    if (instanceIt == callback_values.end())
        return;
    if (auto propIt = instanceIt->second.find(property); propIt != instanceIt->second.end())
    {
        const bool ownGlobal = propIt->second.Global == nullptr || propIt->second.Global == L->global;
        if (ownGlobal && propIt->second.FunctionRef != LUA_NOREF)
            lua_unref(L, propIt->second.FunctionRef);
        if (ownGlobal && propIt->second.ThreadRef != LUA_NOREF)
            lua_unref(L, propIt->second.ThreadRef);
        instanceIt->second.erase(propIt);
    }
    if (instanceIt->second.empty())
        callback_values.erase(instanceIt);
    if (callback_values.empty())
        g_hasTrackedCallbacks.store(false, std::memory_order_release);
}

bool TryGetTrackedCallback(lua_State* L, int instanceIndex, const char* propertyName, CallbackRecord& out)
{
    if (!g_hasTrackedCallbacks.load(std::memory_order_acquire))
        return false;
    std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
    if (!L || !lua_isuserdata(L, instanceIndex) || !propertyName || !propertyName[0])
        return false;

    void* userdata = lua_touserdata(L, instanceIndex);
    if (!userdata || lua_objlen(L, instanceIndex) < sizeof(uintptr_t) ||
        !can_read(reinterpret_cast<uintptr_t>(userdata)))
        return false;
    const uintptr_t instance = *reinterpret_cast<uintptr_t*>(userdata);
    if (!instance)
        return false;

    const auto instanceIt = callback_values.find(instance);
    if (instanceIt == callback_values.end())
        return false;
    const auto propIt = instanceIt->second.find(propertyName);
    if (propIt == instanceIt->second.end() || propIt->second.Generation != Shared::StateGeneration.load() ||
        propIt->second.FunctionRef == LUA_NOREF ||
        (propIt->second.Global != nullptr && propIt->second.Global != L->global))
        return false;

    out = propIt->second;
    return true;
}

void MarkCallbackEngineFailed(lua_State* L, int instanceIndex, int propertyIndex)
{
    if (!g_hasTrackedCallbacks.load(std::memory_order_acquire))
        return;
    std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
    if (!L || !lua_isuserdata(L, instanceIndex) || !lua_isstring(L, propertyIndex))
        return;

    void* userdata = lua_touserdata(L, instanceIndex);
    if (!userdata || lua_objlen(L, instanceIndex) < sizeof(uintptr_t) ||
        !can_read(reinterpret_cast<uintptr_t>(userdata)))
        return;
    const uintptr_t instance = *reinterpret_cast<uintptr_t*>(userdata);
    const char* property = lua_tostring(L, propertyIndex);
    if (!instance || !property || !property[0])
        return;

    const auto instanceIt = callback_values.find(instance);
    if (instanceIt == callback_values.end())
        return;
    if (auto propIt = instanceIt->second.find(property); propIt != instanceIt->second.end())
        propIt->second.EngineFailed = true;
}

bool resolve_property(lua_State* L, std::uintptr_t& out_instance, std::uintptr_t& out_prop)
{
    constexpr std::uintptr_t ClassDescriptorOffset = 0x18;
    constexpr std::uintptr_t PropertyMapOffset = ClientOffsets::RobloxProperty::PropertyMapOffset;
    // 0.750 property map layout (verified in GetProperty at 0x1D8CEB0):
    //   +0x08 mask, +0x0C bucket shift, +0x18 bucket indices, +0x20 property table
    constexpr std::uintptr_t BucketIndicesOffset = PropertyMapOffset + 0x18;
    constexpr std::uintptr_t PropertyTableOffset = PropertyMapOffset + 0x20;
    constexpr std::uintptr_t BucketMaskOffset = ClientOffsets::MemberMap::Mask;
    constexpr std::uintptr_t PropertyEntrySize = 0x10;

    out_instance = 0;
    out_prop = 0;

    if (!lua_isuserdata(L, 1))
        return false;

    void* userdata = lua_touserdata(L, 1);
    if (!userdata || lua_objlen(L, 1) < sizeof(std::uintptr_t) ||
        !can_read(reinterpret_cast<std::uintptr_t>(userdata), sizeof(std::uintptr_t)))
        return false;

    if (!read_value(reinterpret_cast<std::uintptr_t>(userdata), out_instance) || !out_instance)
        return false;

    const char* propertyName = lua_tostring(L, 2);
    if (!propertyName || propertyName[0] == '\0')
        return false;

    std::uintptr_t classDescriptor = 0;
    if (read_value(out_instance + ClassDescriptorOffset, classDescriptor) && classDescriptor)
    {
        __try
        {
            std::uintptr_t nameKey = Roblox::InternName(propertyName);
            if (nameKey)
            {
                // Guard the client's hash probe: on a garbage/corrupt property
                // map the open-addressing probe can spin forever (observed as a
                // hard freeze). Only call it when the map looks sane.
                uint32_t mapMask = 0, mapShift = 0, mapCount = 0, mapCapacity = 0;
                uintptr_t mapIndices = 0, mapTable = 0;
                const bool mapSane = read_value(classDescriptor + BucketMaskOffset, mapMask) &&
                                     mapMask != 0xFFFFFFFFu && mapMask < 0x4000 &&
                                     read_value(classDescriptor + PropertyMapOffset + 0xC, mapShift) &&
                                     mapShift <= 16 && read_value(classDescriptor + PropertyMapOffset, mapCount) &&
                                     mapCount > 0 && mapCount <= 8192 &&
                                     read_value(classDescriptor + PropertyMapOffset + 0x4, mapCapacity) &&
                                     mapCount <= mapCapacity && mapCapacity <= 8192 && mapCount <= mapMask + 1 &&
                                     read_value(classDescriptor + BucketIndicesOffset, mapIndices) &&
                                     mapIndices && can_read(mapIndices, sizeof(uint32_t)) &&
                                     read_value(classDescriptor + PropertyTableOffset, mapTable) && mapTable &&
                                     can_read(mapTable, PropertyEntrySize);

                if (mapSane)
                {
                    LookupResult lookup{};
                    Roblox::FindBucket(classDescriptor + PropertyMapOffset, &lookup, &nameKey, 0);
                    if (!lookup.missing && lookup.index < (1u << mapShift))
                    {
                        std::uintptr_t bucketIndices = 0;
                        std::uintptr_t propertyTable = 0;
                        std::uint32_t bucketMask = 0;

                        if (read_value(classDescriptor + BucketIndicesOffset, bucketIndices) && bucketIndices &&
                            read_value(classDescriptor + PropertyTableOffset, propertyTable) && propertyTable &&
                            read_value(classDescriptor + BucketMaskOffset, bucketMask))
                        {
                            // FindBucket's index is not bounded by mapMask
                            // (the engine wraps it), so bounding it here
                            // rejects real properties such as Part.size_xml.
                            std::uint32_t mappedIndex = 0;
                            if (read_value(bucketIndices +
                                               static_cast<std::uintptr_t>(lookup.index) * sizeof(std::uint32_t),
                                           mappedIndex))
                            {
                                const std::uint32_t propertyIndex = bucketMask & mappedIndex;
                                // Inactive tail slots (index >= Count) can hold
                                // descriptors from other classes; never accept them.
                                if (propertyIndex < mapCount)
                                {
                                    const std::uintptr_t entry =
                                        propertyTable + static_cast<std::uintptr_t>(propertyIndex) * PropertyEntrySize;

                                    std::uintptr_t propertyDescriptor = 0;
                                    if (read_value(entry, propertyDescriptor) && propertyDescriptor &&
                                        can_read(propertyDescriptor + Offsets::Instance::PropertyDescriptorBitFlags,
                                                 sizeof(uint32_t)))
                                    {
                                        const char* resolvedName = get_property_name(propertyDescriptor);
                                        if (resolvedName && std::strcmp(resolvedName, propertyName) == 0)
                                        {
                                            out_prop = propertyDescriptor;
                                            return true;
                                        }
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }

    out_prop = get_instance_prop_by_name(L, out_instance, propertyName);
    return (out_prop != 0);
}

bool read_scriptable_flag(uintptr_t prop) noexcept
{
    if (!can_read(prop + Offsets::Instance::PropertyDescriptorBitFlags, sizeof(uint32_t)))
        return false;

    return (seh_read_u32(prop + Offsets::Instance::PropertyDescriptorBitFlags) & 0x10) != 0;
}

void write_scriptable_flag(uintptr_t prop, bool state) noexcept
{
    if (!can_read(prop + Offsets::Instance::PropertyDescriptorBitFlags, sizeof(uint32_t)))
        return;

    uint32_t flags = seh_read_u32(prop + Offsets::Instance::PropertyDescriptorBitFlags);
    seh_write_u32(prop + Offsets::Instance::PropertyDescriptorBitFlags, (flags & ~0x10u) | (state ? 0x10u : 0));
}

static int scriptable_overrides_table(lua_State* L)
{
    lua_pushlightuserdata(L, reinterpret_cast<void*>(&scriptable_overrides_table));
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1))
        return 1;
    lua_pop(L, 1);

    lua_newtable(L);
    lua_newtable(L);
    lua_pushstring(L, "k");
    lua_setfield(L, -2, "__mode");
    lua_setmetatable(L, -2);

    lua_pushlightuserdata(L, reinterpret_cast<void*>(&scriptable_overrides_table));
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_REGISTRYINDEX);
    return 1;
}

static bool fetch_scriptable_override(lua_State* L, int idx, const char* name, bool& out)
{
    if (!L || !lua_isuserdata(L, idx) || !name || !name[0])
        return false;
    if (!globalHasScriptableOverride(L->global))
        return false;
    const int top = lua_gettop(L);
    scriptable_overrides_table(L);
    const int tbl = lua_gettop(L);
    lua_pushvalue(L, idx);
    lua_rawget(L, tbl);

    bool found = false;
    if (lua_istable(L, -1))
    {
        lua_pushstring(L, name);
        lua_rawget(L, -2);
        if (lua_type(L, -1) == LUA_TBOOLEAN)
        {
            out = lua_toboolean(L, -1) != 0;
            found = true;
        }
        lua_pop(L, 1);
    }

    lua_settop(L, top);
    return found;
}

static void store_scriptable_override(lua_State* L, int idx, const char* name, bool value)
{
    if (!L || !lua_isuserdata(L, idx) || !name || !name[0])
        return;
    const int top = lua_gettop(L);
    scriptable_overrides_table(L);
    const int tbl = lua_gettop(L);
    lua_pushvalue(L, idx);
    lua_rawget(L, tbl);
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);
        lua_pushvalue(L, idx);
        lua_pushvalue(L, -2);
        lua_rawset(L, tbl);
    }
    lua_pushboolean(L, value ? 1 : 0);
    lua_setfield(L, -2, name);
    lua_settop(L, top);
    markScriptableOverrideGlobal(L->global);
}

ScopedScriptable::ScopedScriptable(lua_State* L, int udIndex, const char* propName) noexcept
{
    if (!L || !lua_isuserdata(L, udIndex) || !propName || !propName[0])
        return;

    bool enabled = false;
    if (!fetch_scriptable_override(L, udIndex, propName, enabled))
        return;

    if (lua_objlen(L, udIndex) < sizeof(uintptr_t))
        return;
    const uintptr_t fastInst = seh_read_ptr(reinterpret_cast<uintptr_t>(lua_touserdata(L, udIndex)));
    if (!fastInst)
        return;

    const uintptr_t prop = get_instance_prop_by_name(L, fastInst, propName);
    if (!prop)
        return;

    const uintptr_t flagsAddr = prop + Offsets::Instance::PropertyDescriptorBitFlags;
    if (!can_read(flagsAddr, sizeof(uint32_t)))
        return;

    const uint32_t flags = seh_read_u32(flagsAddr);
    const uint32_t wanted = enabled ? (flags | 0x10u) : (flags & ~0x10u);
    if (wanted == flags)
        return;

    if (!seh_write_u32(flagsAddr, wanted))
        return;

    Descriptor = prop;
    OriginalFlags = flags;
    Applied = true;

    if (enabled)
    {
        constexpr int BinaryStringType = 30;
        constexpr int SharedStringType = 63;
        constexpr int StringType = 6;
        const uintptr_t typeDescriptor = seh_read_ptr(prop + ClientOffsets::Property::TypeInfo);
        if (typeDescriptor && Checker::CheckPointer(typeDescriptor))
        {
            const uintptr_t typeAddr = typeDescriptor + ClientOffsets::TypeInfo::TypeNum;
            int origType = -1;
            if (read_value(typeAddr, origType) && (origType == BinaryStringType || origType == SharedStringType))
            {
                __try
                {
                    *reinterpret_cast<int*>(typeAddr) = StringType;
                    TypeAddress = typeAddr;
                    OriginalType = origType;
                    TypeChanged = true;
                }
                __except (EXCEPTION_EXECUTE_HANDLER)
                {
                }
            }
        }
    }
}

ScopedScriptable::~ScopedScriptable() noexcept
{
    if (TypeChanged && TypeAddress)
    {
        __try
        {
            *reinterpret_cast<int*>(TypeAddress) = OriginalType;
        }
        __except (EXCEPTION_EXECUTE_HANDLER)
        {
        }
    }
    if (Applied)
        seh_write_u32(Descriptor + Offsets::Instance::PropertyDescriptorBitFlags, OriginalFlags);
}

bool try_push_overridden_property(lua_State* L, int udIndex, const char* propName)
{
    if (!L || !lua_isuserdata(L, udIndex) || !propName || !propName[0])
        return false;

    bool enabled = false;
    if (!fetch_scriptable_override(L, udIndex, propName, enabled) || !enabled)
        return false;

    if (lua_objlen(L, udIndex) < sizeof(uintptr_t))
        return false;
    const uintptr_t inst = seh_read_ptr(reinterpret_cast<uintptr_t>(lua_touserdata(L, udIndex)));
    if (!inst)
        return false;

    const uintptr_t prop = get_instance_prop_by_name(L, inst, propName);
    if (!prop)
        return false;

    const int propType = get_property_type(prop);
    if (propType == 30 || propType == 63)
        return push_property_value_direct(L, inst, prop);

    return false;
}

int get_property_type(uintptr_t prop)
{
    uintptr_t ttype = seh_read_ptr(prop + ClientOffsets::Property::TypeInfo);
    if (!ttype || !Checker::CheckPointer(ttype))
        return -1;
    int type = -1;
    read_value(ttype + ClientOffsets::TypeInfo::TypeNum, type);
    return type;
}

namespace
{
struct MainImageRange
{
    uintptr_t base = 0;
    uintptr_t end = 0;
};

// Main executable range from its own PE header (SizeOfImage), cached once.
// Avoids a Psapi dependency: GetModuleHandleW is in kernel32, already linked.
const MainImageRange& main_image_range()
{
    static const MainImageRange range = []() -> MainImageRange
    {
        HMODULE module = GetModuleHandleW(nullptr);
        if (!module)
            return {};
        const uintptr_t base = reinterpret_cast<uintptr_t>(module);
        IMAGE_DOS_HEADER dos{};
        if (!read_value(base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE || dos.e_lfanew <= 0 ||
            dos.e_lfanew > 0x100000)
            return {};
        IMAGE_NT_HEADERS64 nt{};
        if (!read_value(base + static_cast<uintptr_t>(dos.e_lfanew), nt) || nt.Signature != IMAGE_NT_SIGNATURE ||
            nt.OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC || nt.OptionalHeader.SizeOfImage == 0)
            return {};
        return {base, base + nt.OptionalHeader.SizeOfImage};
    }();
    return range;
}

bool address_in_main_image(uintptr_t addr) noexcept
{
    const MainImageRange& range = main_image_range();
    return range.base != 0 && addr >= range.base && addr < range.end;
}
} // namespace

uintptr_t get_property_getter(uintptr_t prop)
{
    uintptr_t get_set_impl = seh_read_ptr(prop + ClientOffsets::Property::GetSet);
    if (!get_set_impl || !Checker::CheckPointer(get_set_impl))
        return 0;

    uintptr_t get_set_vft = seh_read_ptr(get_set_impl);
    if (!get_set_vft || !Checker::CheckPointer(get_set_vft))
        return 0;

    const uintptr_t getter_addr = seh_read_ptr(get_set_vft + ClientOffsets::Property::GetSetVftGetter);
    if (!getter_addr)
        return 0;
    return getter_addr;
}

uintptr_t get_property_setter(uintptr_t prop)
{
    uintptr_t get_set_impl = seh_read_ptr(prop + ClientOffsets::Property::GetSet);
    if (!get_set_impl || !Checker::CheckPointer(get_set_impl))
        return 0;

    uintptr_t get_set_vft = seh_read_ptr(get_set_impl);
    if (!get_set_vft || !Checker::CheckPointer(get_set_vft))
        return 0;

    return seh_read_ptr(get_set_vft + ClientOffsets::Property::GetSetVftSetter);
}

int protected_getfield(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    const char* property = luaL_checkstring(L, 2);
    lua_getfield(L, 1, property);
    return 1;
}

int protected_setfield(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    const char* property = luaL_checkstring(L, 2);
    lua_pushvalue(L, 3);
    lua_setfield(L, 1, property);
    return 0;
}

bool set_property_value(lua_State* L, int instanceIndex, int propertyIndex, int valueIndex)
{
    instanceIndex = lua_absindex(L, instanceIndex);
    propertyIndex = lua_absindex(L, propertyIndex);
    valueIndex = lua_absindex(L, valueIndex);
    const int top = lua_gettop(L);

    lua_pushcfunction(L, protected_setfield, ("sethiddenproperty_set"));
    lua_pushvalue(L, instanceIndex);
    lua_pushvalue(L, propertyIndex);
    lua_pushvalue(L, valueIndex);

    if (lua_pcall(L, 3, 0, 0) != LUA_OK)
    {
        lua_settop(L, top);
        return false;
    }

    lua_settop(L, top);
    return true;
}

struct RawRbxString
{
    union
    {
        char buf[16];
        char* ptr;
    };
    size_t size;
    size_t cap;
};

static void free_rbx_string(RawRbxString& raw) noexcept
{
    if (raw.cap < 16 || !raw.ptr)
        return;

    void* allocPtr = raw.ptr;
    const size_t bytes = raw.cap + 1;
    if (bytes >= 0x1000)
    {
        uintptr_t basePtr = 0;
        if (!read_value(reinterpret_cast<uintptr_t>(raw.ptr) - sizeof(uintptr_t), basePtr) || !basePtr)
            return;
        allocPtr = reinterpret_cast<void*>(basePtr);
    }

    using DeleteFn = void(__fastcall*)(void*);
    __try
    {
        reinterpret_cast<DeleteFn>(ClientOffsets::RobloxProperty::OperatorDelete)(allocPtr);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

bool call_string_getter_seh(uintptr_t getter_addr, void* getset, void* inst, std::string* output)
{
    using Fn = void(__fastcall*)(void*, void*, void*);
    if (!output)
        return false;

    output->clear();
    RawRbxString raw{};
    raw.cap = 15;

    __try
    {
        reinterpret_cast<Fn>(getter_addr)(getset, &raw, inst);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }

    constexpr size_t MaximumLength = 64ull * 1024ull * 1024ull;
    bool ok = false;
    if (raw.size <= MaximumLength && raw.cap >= raw.size)
    {
        if (raw.size == 0)
        {
            ok = true;
        }
        else
        {
            const char* data = (raw.cap >= 16) ? raw.ptr : raw.buf;
            if (data && can_read(reinterpret_cast<uintptr_t>(data), raw.size))
            {
                output->assign(data, raw.size);
                ok = true;
            }
        }
    }

    free_rbx_string(raw);
    return ok;
}

bool call_content_getter_seh(uintptr_t getterAddress, void* getset, void* instance, std::string& out)
{
    using GetterFn = void(__fastcall*)(void*, uintptr_t*, void*);

    out.clear();
    uintptr_t sharedStringBuf[4] = {};

    __try
    {
        reinterpret_cast<GetterFn>(getterAddress)(getset, sharedStringBuf, instance);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }

    uintptr_t sharedString = sharedStringBuf[0];

    if (!sharedString || !Checker::CheckPointer(sharedString))
        return false;

    constexpr size_t MaximumLength = 64ull * 1024ull * 1024ull;
    size_t length = 0;
    size_t capacity = 0;

    if (!read_value(sharedString + 0x28, length) || !read_value(sharedString + 0x30, capacity))
        return false;

    if (length > MaximumLength)
        return false;

    if (length == 0)
        return true;

    uintptr_t dataAddress = sharedString + 0x18;
    if (capacity > 0xF)
    {
        if (!read_value(sharedString + 0x18, dataAddress) || !dataAddress)
            return false;
    }

    if (dataAddress > UINTPTR_MAX - (length - 1) || !can_read(dataAddress, length))
        return false;

    out.assign(reinterpret_cast<const char*>(dataAddress), length);
    return true;
}

bool push_property_value_direct_impl(lua_State* L, void* getset, void* inst, uintptr_t getter_addr, int prop_type)
{
    __try
    {
        switch (prop_type)
        {
        case 1:
        {
            using Fn = bool(__fastcall*)(void*, void*);
            lua_pushboolean(L, reinterpret_cast<Fn>(getter_addr)(getset, inst) ? 1 : 0);
            return true;
        }
        case 2:
        {
            using Fn = int(__fastcall*)(void*, void*);
            lua_pushinteger(L, reinterpret_cast<Fn>(getter_addr)(getset, inst));
            return true;
        }
        case 4:
        {
            using Fn = float(__fastcall*)(void*, void*);
            lua_pushnumber(L, reinterpret_cast<Fn>(getter_addr)(getset, inst));
            return true;
        }
        case 5:
        {
            using Fn = double(__fastcall*)(void*, void*);
            lua_pushnumber(L, reinterpret_cast<Fn>(getter_addr)(getset, inst));
            return true;
        }
        case 29:
        {
            using Fn = void(__fastcall*)(void*, void*, void*);
            uint64_t tmp[4] = {};
            reinterpret_cast<Fn>(getter_addr)(getset, tmp, inst);
            lua_pushinteger(L, static_cast<int>(static_cast<uint32_t>(tmp[0])));
            return true;
        }
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
    return false;
}

static bool call_color3uint8_getter_seh(uintptr_t getter_addr, void* getset, void* inst, uint8_t rgb[4]) noexcept
{
    using Fn = void(__fastcall*)(void*, void*, void*);
    __try
    {
        reinterpret_cast<Fn>(getter_addr)(getset, rgb, inst);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

bool push_property_value_direct(lua_State* L, uintptr_t instance, uintptr_t prop_desc)
{
    uintptr_t getter_addr = get_property_getter(prop_desc);
    if (!getter_addr)
        return false;

    int prop_type = get_property_type(prop_desc);
    if (prop_type < 0)
        return false;

    uintptr_t get_set_impl = seh_read_ptr(prop_desc + ClientOffsets::Property::GetSet);
    if (!get_set_impl || !Checker::CheckPointer(get_set_impl))
        return false;

    void* getset = reinterpret_cast<void*>(get_set_impl);
    void* inst = reinterpret_cast<void*>(instance);

    // BinaryString has the same native string storage as String;
    // preserve embedded NUL bytes instead of changing the shared type.
    if (prop_type == 6 || prop_type == 30)
    {
        std::string str_result;
        if (!call_string_getter_seh(getter_addr, getset, inst, &str_result))
            return false;
        lua_pushlstring(L, str_result.c_str(), str_result.size());
        return true;
    }

    if (prop_type == 63)
    {
        std::string strResult;
        if (!call_content_getter_seh(getter_addr, getset, inst, strResult))
            return false;
        lua_pushlstring(L, strResult.data(), strResult.size());
        return true;
    }

    if (prop_type == 18)
    {
        uint8_t rgb[4] = {};
        if (!call_color3uint8_getter_seh(getter_addr, getset, inst, rgb))
            return false;

        lua_getglobal(L, ("Color3"));
        lua_getfield(L, -1, ("fromRGB"));
        lua_pushinteger(L, rgb[0]);
        lua_pushinteger(L, rgb[1]);
        lua_pushinteger(L, rgb[2]);
        if (lua_pcall(L, 3, 1, 0) != LUA_OK)
        {
            lua_pop(L, 2);
            return false;
        }
        lua_remove(L, -2);
        return true;
    }

    return push_property_value_direct_impl(L, getset, inst, getter_addr, prop_type);
}

static bool is_property_readable(lua_State* L, int idx, const char* name)
{
    const int top = lua_gettop(L);
    lua_pushcfunction(L, protected_getfield, ("isscriptable_check"));
    lua_pushvalue(L, idx);
    lua_pushstring(L, name);
    const int status = lua_pcall(L, 2, 1, 0);
    const bool readable = status == LUA_OK && !lua_isnil(L, -1);
    lua_settop(L, top);
    return readable;
}

int isscriptable(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);
    const char* prop_name = luaL_checkstring(L, 2);

    bool overridden = false;
    if (fetch_scriptable_override(L, 1, prop_name, overridden))
    {
        lua_pushboolean(L, overridden ? 1 : 0);
        return 1;
    }

    if (is_property_readable(L, 1, prop_name))
    {
        lua_pushboolean(L, true);
        return 1;
    }

    uintptr_t inst = 0, prop = 0;
    if (!resolve_property(L, inst, prop) || !prop)
    {
        luaL_argerror(L, 2, "property does not exist");
        return 0;
    }

    lua_pushboolean(L, read_scriptable_flag(prop) ? 1 : 0);
    return 1;
}

int setscriptable(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);
    const char* prop_name = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TBOOLEAN);

    bool wasScriptable = false;
    if (!fetch_scriptable_override(L, 1, prop_name, wasScriptable))
    {
        if (is_property_readable(L, 1, prop_name))
        {
            wasScriptable = true;
        }
        else
        {
            uintptr_t inst = 0, prop = 0;
            if (resolve_property(L, inst, prop) && prop)
                wasScriptable = read_scriptable_flag(prop);
        }
    }

    bool state = lua_toboolean(L, 3) != 0;
    store_scriptable_override(L, 1, prop_name, state);

    const char* tn = luaL_typename(L, 1);
    if (tn && std::strcmp(tn, ("Instance")) != 0)
        EnsureExtraIndexHook(L, 1);

    lua_pushboolean(L, wasScriptable ? 1 : 0);
    return 1;
}

static const char* validate_instance_and_property_args(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    if (lua_objlen(L, 1) < sizeof(uintptr_t))
        luaL_argerror(L, 1, ("Expected an Instance"));

    if (lua_type(L, 2) != LUA_TSTRING)
        luaL_typeerrorL(L, 2, ("string"));

    return lua_tostring(L, 2);
}

// gethiddenproperty(object, property) -> value?, hidden?
//   * property does not exist ......... errors
//   * write-only / unreadable ......... nil, hidden-flag
//   * ordinary readable property ...... value, false
int gethiddenproperty(lua_State* L)
{
    constexpr int BinaryStringType = 30;
    constexpr int SharedStringType = 63;
    constexpr int StringType = 6;

    const char* propertyName = validate_instance_and_property_args(L);

    uintptr_t instance = 0;
    uintptr_t propertyDescriptor = 0;

    if (!resolve_property(L, instance, propertyDescriptor) || !instance || !propertyDescriptor)
    {
        LOGF("Reflection", "gethiddenproperty: missing descriptor for '%s'", propertyName);
        luaL_error(L, ("Property '%s' does not exist"), propertyName);
    }

    const bool hidden = !read_scriptable_flag(propertyDescriptor);

    // readable without touching scriptability: direct reflection getter
    if (push_property_value_direct(L, instance, propertyDescriptor))
    {
        lua_pushboolean(L, hidden);
        return 2;
    }

    uint32_t originalFlags = 0;
    if (!read_value(propertyDescriptor + Offsets::Instance::PropertyDescriptorBitFlags, originalFlags))
    {
        lua_pushnil(L);
        lua_pushboolean(L, hidden);
        return 2;
    }

    const uintptr_t flagsAddress = propertyDescriptor + Offsets::Instance::PropertyDescriptorBitFlags;
    const uintptr_t typeDescriptor = seh_read_ptr(propertyDescriptor + ClientOffsets::Property::TypeInfo);
    int originalType = -1;
    uintptr_t typeAddress = 0;
    if (typeDescriptor && Checker::CheckPointer(typeDescriptor))
    {
        typeAddress = typeDescriptor + ClientOffsets::TypeInfo::TypeNum;
        read_value(typeAddress, originalType);
    }

    bool flagsChanged = false;
    bool typeChanged = false;

    __try
    {
        *reinterpret_cast<uint32_t*>(flagsAddress) = originalFlags | 0x10;
        flagsChanged = true;

        if ((originalType == BinaryStringType || originalType == SharedStringType) && typeAddress)
        {
            *reinterpret_cast<int*>(typeAddress) = StringType;
            typeChanged = true;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    int top = lua_gettop(L);
    lua_pushcfunction(L, protected_getfield, ("gethiddenproperty"));
    lua_pushvalue(L, 1);
    lua_pushstring(L, propertyName);

    int status = lua_pcall(L, 2, 1, 0);

    __try
    {
        if (typeChanged && typeAddress)
            *reinterpret_cast<int*>(typeAddress) = originalType;

        if (flagsChanged)
            *reinterpret_cast<uint32_t*>(flagsAddress) = originalFlags;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    if (status != LUA_OK)
    {
        LOGF("Reflection", "gethiddenproperty: '%s' type=%d getter failed: %s", propertyName, originalType,
             lua_tostring(L, -1) ? lua_tostring(L, -1) : "non-string error");
        // no getter: write-only, or the value cannot be read
        lua_settop(L, top);
        lua_pushnil(L);
        lua_pushboolean(L, hidden);
        return 2;
    }

    lua_pushboolean(L, hidden);
    return 2;
}

// sethiddenproperty(object, property, value) -> hidden?
//   * property does not exist ......... nil          (no value)
//   * normally scriptable property .... false
//   * normally non-scriptable ......... true
int sethiddenproperty(lua_State* L)
{
    constexpr int BinaryStringType = 30;
    constexpr int SharedStringType = 63;
    constexpr int StringType = 6;

    const char* propertyName = validate_instance_and_property_args(L);
    luaL_checkany(L, 3);

    uintptr_t instance = 0;
    uintptr_t propertyDescriptor = 0;

    if (!resolve_property(L, instance, propertyDescriptor) || !instance || !propertyDescriptor)
    {
        luaL_error(L, ("Property '%s' does not exist"), propertyName);
    }

    const bool hidden = !read_scriptable_flag(propertyDescriptor);

    uint32_t originalFlags = 0;
    if (!read_value(propertyDescriptor + Offsets::Instance::PropertyDescriptorBitFlags, originalFlags))
    {
        lua_pushnil(L);
        return 1;
    }

    const uintptr_t flagsAddress = propertyDescriptor + Offsets::Instance::PropertyDescriptorBitFlags;

    const uintptr_t typeDescriptor = seh_read_ptr(propertyDescriptor + ClientOffsets::Property::TypeInfo);
    int originalType = -1;
    uintptr_t typeAddress = 0;
    if (typeDescriptor && Checker::CheckPointer(typeDescriptor))
    {
        typeAddress = typeDescriptor + ClientOffsets::TypeInfo::TypeNum;
        read_value(typeAddress, originalType);
    }

    bool flagsChanged = false;
    bool typeChanged = false;

    __try
    {
        if (hidden)
        {
            *reinterpret_cast<uint32_t*>(flagsAddress) = originalFlags | 0x10;
            flagsChanged = true;
        }

        if ((originalType == BinaryStringType || originalType == SharedStringType) && typeAddress)
        {
            *reinterpret_cast<int*>(typeAddress) = StringType;
            typeChanged = true;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    bool didSet = set_property_value(L, 1, 2, 3);

    __try
    {
        if (typeChanged && typeAddress)
            *reinterpret_cast<int*>(typeAddress) = originalType;

        if (flagsChanged)
            *reinterpret_cast<uint32_t*>(flagsAddress) = originalFlags;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }

    if (!didSet)
    {
        lua_pushnil(L);
        return 1;
    }

    lua_pushboolean(L, hidden);
    return 1;
}

int gethiddenproperties(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);

    void* userdata = lua_touserdata(L, 1);
    if (!userdata || lua_objlen(L, 1) < sizeof(uintptr_t) || !can_read(reinterpret_cast<uintptr_t>(userdata)))
    {
        lua_newtable(L);
        return 1;
    }

    uintptr_t inst = *reinterpret_cast<uintptr_t*>(userdata);
    if (!inst)
    {
        lua_newtable(L);
        return 1;
    }

    std::vector<uintptr_t> all_props = get_all_properties_for_instance(inst);

    lua_newtable(L);
    int result_table = lua_gettop(L);
    std::unordered_set<std::string> added;

    for (uintptr_t prop_desc : all_props)
    {
        // Copy out immediately: get_property_name returns a thread_local
        // buffer that the nested resolution below overwrites.
        const char* propNamePtr = get_property_name(prop_desc);
        if (!propNamePtr || !propNamePtr[0])
            continue;
        const std::string prop_name(propNamePtr);

        if (added.find(prop_name) != added.end())
            continue;

        bool is_scriptable = read_scriptable_flag(prop_desc);
        if (is_scriptable)
            continue;

        added.insert(prop_name);

        lua_pushcfunction(L, gethiddenproperty, ("gethiddenproperty"));
        lua_pushvalue(L, 1);
        lua_pushstring(L, prop_name.c_str());

        if (lua_pcall(L, 2, 2, 0) == LUA_OK)
        {
            bool is_hidden = lua_toboolean(L, -1);
            lua_pop(L, 1);

            if (!lua_isnil(L, -1))
            {
                lua_setfield(L, result_table, prop_name.c_str());
            }
            else
            {
                lua_pop(L, 1);
            }
        }
        else
        {
            lua_pop(L, 1);
        }
    }

    return 1;
}

int getproperties(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);

    void* userdata = lua_touserdata(L, 1);
    if (!userdata || lua_objlen(L, 1) < sizeof(uintptr_t) || !can_read(reinterpret_cast<uintptr_t>(userdata)))
    {
        lua_newtable(L);
        return 1;
    }

    uintptr_t inst = *reinterpret_cast<uintptr_t*>(userdata);
    if (!inst)
    {
        lua_newtable(L);
        return 1;
    }

    std::vector<uintptr_t> all_props = get_all_properties_for_instance(inst);

    lua_newtable(L);
    int result_table = lua_gettop(L);
    std::unordered_set<std::string> added;

    for (uintptr_t prop_desc : all_props)
    {
        const char* propNamePtr = get_property_name(prop_desc);
        if (!propNamePtr || !propNamePtr[0])
            continue;
        const std::string prop_name(propNamePtr);

        if (added.find(prop_name) != added.end())
            continue;
        added.insert(prop_name);

        int top = lua_gettop(L);
        lua_pushcfunction(L, protected_getfield, ("getproperties_field"));
        lua_pushvalue(L, 1);
        lua_pushstring(L, prop_name.c_str());
        if (lua_pcall(L, 2, 1, 0) == LUA_OK)
        {
            if (!lua_isnil(L, -1))
            {
                lua_setfield(L, result_table, prop_name.c_str());
            }
            else
            {
                lua_pop(L, 1);
            }
        }
        else
        {
            lua_settop(L, top);
        }
    }

    return 1;
}

int getcallbackvalue(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    luaL_checktype(L, 2, LUA_TSTRING);
    // return_raw: hand back the stored callback value without callable
    // filtering (a non-function stored value is returned as-is).
    const bool returnRaw = lua_toboolean(L, 3) != 0;

    uintptr_t TrackedInstance = 0;
    void* Userdata = lua_touserdata(L, 1);

    if (Userdata && lua_objlen(L, 1) >= sizeof(uintptr_t))
        read_value(reinterpret_cast<uintptr_t>(Userdata), TrackedInstance);

    const char* PropertyName = lua_tostring(L, 2);

    if (TrackedInstance && PropertyName)
    {
        CallbackRecord tracked{};
        bool haveTracked = false;
        {
            std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
            const auto InstanceIt = callback_values.find(TrackedInstance);
            if (InstanceIt != callback_values.end())
            {
                const auto CallbackIt = InstanceIt->second.find(PropertyName);
                if (CallbackIt != InstanceIt->second.end() &&
                    CallbackIt->second.Generation == Shared::StateGeneration.load() &&
                    (CallbackIt->second.Global == nullptr || CallbackIt->second.Global == L->global))
                {
                    tracked = CallbackIt->second;
                    haveTracked = true;
                }
            }
        }
        if (haveTracked)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.FunctionRef);

            if (returnRaw || lua_isfunction(L, -1))
                return 1;

            lua_pop(L, 1);
        }
    }

    uintptr_t Instance = 0;
    uintptr_t Descriptor = 0;

    if (!resolve_property(L, Instance, Descriptor))
        luaL_argerror(L, 2, ("callback property does not exist"));

    int32_t RelativeOffset = 0;

    if (!read_value(Descriptor + Offsets::Properties::CallbackOffsetInDescriptor, RelativeOffset) ||
        RelativeOffset == 0)
    {
        // A real callback property has a non-zero descriptor offset. If it
        // is zero the property simply is not a callback (e.g. "Name"), so
        // error as debUNC expects.
        luaL_argerror(L, 2, ("property is not a callback"));
        return 0;
    }

    uintptr_t Holder =
        static_cast<std::uintptr_t>(static_cast<std::intptr_t>(Instance) + static_cast<std::intptr_t>(RelativeOffset));

    uintptr_t Owner = 0;
    uintptr_t Callback = 0;
    uintptr_t CallbackContext = 0;
    uintptr_t LiveThreadRef = 0;
    uint32_t FunctionRef = 0;

    // Read the function ref directly. The owning thread may already have
    // finished (a callback set by a short-lived game script), but the registry
    // reference stays valid for the VM, so requiring a live thread/global
    // match would wrongly return nil for those callbacks.
    if (!read_value(Holder + Offsets::Properties::CallbackOwnerOffset, Owner) || !Owner ||
        !read_value(Owner + ClientOffsets::CallbackChain::CaptureObject, Callback) || !Callback ||
        !read_value(Callback + ClientOffsets::CallbackChain::CaptureContext, CallbackContext) || !CallbackContext ||
        !read_value(CallbackContext + ClientOffsets::CallbackChain::ContextLiveRef, LiveThreadRef) || !LiveThreadRef ||
        !read_value(LiveThreadRef + Offsets::Properties::FunctionRefIdOffset, FunctionRef) || FunctionRef == 0 ||
        FunctionRef > 0x1000000)
    {
        lua_pushnil(L);
        return 1;
    }

    lua_rawgeti(L, LUA_REGISTRYINDEX, static_cast<int>(FunctionRef));

    if (!returnRaw && !lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        lua_pushnil(L);
    }

    return 1;
}

int getcallbackthread(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    luaL_checktype(L, 2, LUA_TSTRING);

    uintptr_t TrackedInstance = 0;
    void* Userdata = lua_touserdata(L, 1);
    if (Userdata && lua_objlen(L, 1) >= sizeof(uintptr_t))
        read_value(reinterpret_cast<uintptr_t>(Userdata), TrackedInstance);

    const char* PropertyName = lua_tostring(L, 2);

    if (TrackedInstance && PropertyName)
    {
        CallbackRecord tracked{};
        bool haveTracked = false;
        {
            std::lock_guard<std::recursive_mutex> lk(g_callbackMutex);
            const auto InstanceIt = callback_values.find(TrackedInstance);
            if (InstanceIt != callback_values.end())
            {
                const auto CallbackIt = InstanceIt->second.find(PropertyName);
                if (CallbackIt != InstanceIt->second.end() &&
                    CallbackIt->second.Generation == Shared::StateGeneration.load() &&
                    (CallbackIt->second.Global == nullptr || CallbackIt->second.Global == L->global) &&
                    CallbackIt->second.ThreadRef != LUA_NOREF)
                {
                    tracked = CallbackIt->second;
                    haveTracked = true;
                }
            }
        }
        if (haveTracked)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.ThreadRef);
            if (lua_isthread(L, -1))
                return 1;
            lua_pop(L, 1);
        }
    }

    uintptr_t Instance = 0;
    uintptr_t Descriptor = 0;
    if (!resolve_property(L, Instance, Descriptor))
        luaL_argerror(L, 2, ("callback property does not exist"));

    int32_t RelativeOffset = 0;
    if (!read_value(Descriptor + Offsets::Properties::CallbackOffsetInDescriptor, RelativeOffset) ||
        RelativeOffset == 0)
    {
        luaL_argerror(L, 2, ("property is not a callback"));
        return 0;
    }

    uintptr_t Holder =
        static_cast<std::uintptr_t>(static_cast<std::intptr_t>(Instance) + static_cast<std::intptr_t>(RelativeOffset));

    uintptr_t Owner = 0;
    uintptr_t Callback = 0;
    uintptr_t CallbackContext = 0;
    uintptr_t LiveThreadRef = 0;
    uintptr_t CallbackThread = 0;

    if (!read_value(Holder + Offsets::Properties::CallbackOwnerOffset, Owner) || !Owner ||
        !read_value(Owner + ClientOffsets::CallbackChain::CaptureObject, Callback) || !Callback ||
        !read_value(Callback + ClientOffsets::CallbackChain::CaptureContext, CallbackContext) || !CallbackContext ||
        !read_value(CallbackContext + ClientOffsets::CallbackChain::ContextLiveRef, LiveThreadRef) || !LiveThreadRef ||
        !read_value(LiveThreadRef + ClientOffsets::CallbackChain::LiveRefThread, CallbackThread) || !CallbackThread ||
        !can_read(CallbackThread, 0x40) || reinterpret_cast<lua_State*>(CallbackThread)->tt != LUA_TTHREAD)
    {
        lua_pushnil(L);
        return 1;
    }

    lua_rawcheckstack(L, 1);
    luaC_threadbarrier(L);
    setthvalue(L, L->top, reinterpret_cast<lua_State*>(CallbackThread));
    incr_top(L);
    return 1;
}

int geteventmember(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    luaL_checktype(L, 2, LUA_TSTRING);
    if (strcmp(luaL_typename(L, 1), ("Instance")) != 0)
        luaL_typeerror(L, 1, ("Instance"));

    const char* eventName = lua_tostring(L, 2);
    lua_getfield(L, 1, eventName);
    if (lua_isnil(L, -1) || strcmp(luaL_typename(L, -1), ("RBXScriptSignal")) != 0)
        luaL_argerror(L, 2, ("member is not an event"));
    return 1;
}

int setcallbackvalue(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);
    const char* prop = luaL_checkstring(L, 2);
    luaL_checktype(L, 3, LUA_TFUNCTION);

    int top = lua_gettop(L);
    lua_pushstring(L, ("__callbacks"));
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);

        lua_newtable(L);
        lua_pushstring(L, ("k"));
        lua_setfield(L, -2, ("__mode"));
        lua_setmetatable(L, -2);

        lua_pushstring(L, ("__callbacks"));
        lua_pushvalue(L, -2);
        lua_rawset(L, LUA_REGISTRYINDEX);
    }

    lua_pushvalue(L, 1);
    lua_rawget(L, -2);
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        lua_newtable(L);

        lua_pushvalue(L, 1);
        lua_pushvalue(L, -2);
        lua_rawset(L, -4);
    }

    lua_pushstring(L, prop);
    lua_pushvalue(L, 3);
    lua_rawset(L, -3);

    TrackCallbackValue(L, 1, 2, 3);
    // setcallbackvalue never writes the engine property, so reads/Invoke
    // must be served from the tracked record (see hooks.cpp dispatch).
    MarkCallbackEngineFailed(L, 1, 2);

    lua_settop(L, top);
    return 0;
}

int getpcd(lua_State* L)
{

    luaL_checktype(L, 1, LUA_TUSERDATA);

    lua_pushstring(L, ("PhysicalConfigData"));

    return gethiddenproperty(L);
}

int getbspval(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    if (lua_gettop(L) < 2 || lua_isnil(L, 2))
    {
        lua_settop(L, 1);
        lua_pushstring(L, ("PhysicalConfigData"));
    }
    else
    {
        luaL_checktype(L, 2, LUA_TSTRING);
        lua_settop(L, 2);
    }

    int ret = gethiddenproperty(L);
    if (ret >= 1 && lua_isstring(L, -ret))
    {
        int valIdx = lua_gettop(L) - ret + 1;
        lua_getglobal(L, ("base64encode"));
        if (lua_isfunction(L, -1))
        {
            lua_pushvalue(L, valIdx);
            if (lua_pcall(L, 1, 1, 0) == LUA_OK)
            {
                lua_replace(L, valIdx);
            }
            else
            {
                lua_pop(L, 1);
            }
        }
        else
        {
            lua_pop(L, 1);
        }
    }
    return ret;
}

namespace
{
struct RefScanCtx
{
    void* targetPtr;
    lua_State* L;
    int resultIdx;
    int count;
};

static bool userdata_payload_matches(const TValue* value, void* targetPtr)
{
    if (!ttisuserdata(value))
        return false;
    const Udata* ud = uvalue(value);
    if (!ud || ud->len < static_cast<int>(sizeof(void*)))
        return false;
    void* payload = nullptr;
    std::memcpy(&payload, ud->data, sizeof(payload));
    return payload == targetPtr;
}

static bool userdata_payload_matches_key(const TKey* key, void* targetPtr)
{
    if (!key || key->tt != LUA_TUSERDATA)
        return false;
    const Udata* ud = &key->value.gc->u;
    if (ud->len < static_cast<int>(sizeof(void*)))
        return false;
    void* payload = nullptr;
    std::memcpy(&payload, ud->data, sizeof(payload));
    return payload == targetPtr;
}

static int scan_referenced_tables(lua_State* L)
{
    auto* ctx = static_cast<RefScanCtx*>(lua_touserdata(L, 1));
    const int resultIdx = 2;
    if (!ctx || !lua_istable(L, resultIdx))
        return 0;
    ctx->L = L;
    ctx->resultIdx = resultIdx;

    luaM_visitgco(L, ctx,
                  [](void* rawCtx, lua_Page*, GCObject* gco) -> bool
                  {
                      auto* c = static_cast<RefScanCtx*>(rawCtx);
                      if (isdead(c->L->global, gco))
                          return false;

                      if (gco->gch.tt != LUA_TTABLE)
                          return false;

                      LuaTable* t = gco2h(gco);
                      bool found = false;

                      for (int i = 0; i < t->sizearray && !found; ++i)
                          found = userdata_payload_matches(&t->array[i], c->targetPtr);

                      const int nodeCount = sizenode(t);
                      for (int i = 0; i < nodeCount && !found; ++i)
                      {
                          const LuaNode* n = &t->node[i];
                          if (ttisnil(&n->val))
                              continue;

                          if (userdata_payload_matches(&n->val, c->targetPtr) ||
                              userdata_payload_matches_key(&n->key, c->targetPtr))
                              found = true;
                      }

                      if (found)
                      {
                          lua_rawcheckstack(c->L, 1);
                          luaC_threadbarrier(c->L);
                          TValue* top = c->L->top;
                          sethvalue(c->L, top, t);
                          c->L->top++;
                          if (!lua_rawequal(c->L, -1, c->resultIdx))
                              lua_rawseti(c->L, c->resultIdx, ++c->count);
                          else
                              lua_pop(c->L, 1);
                      }
                      return false;
                  });
    return 0;
}
} // namespace

int getreferencedby(lua_State* L)
{
    luaL_checktype(L, 1, LUA_TUSERDATA);
    lua_newtable(L);
    const int resultIdx = lua_gettop(L);

    if (lua_objlen(L, 1) < sizeof(uintptr_t))
        return 1;

    void* targetPtr = nullptr;
    std::memcpy(&targetPtr, lua_touserdata(L, 1), sizeof(targetPtr));
    if (!targetPtr)
        return 1;

    RefScanCtx ctx{targetPtr, L, resultIdx, 0};

    const auto oldThreshold = L->global->GCthreshold;
    L->global->GCthreshold = SIZE_MAX;

    // Run the walk under pcall so a Lua allocation error restores the GC
    // threshold via the normal error path instead of leaving GC disabled
    // after a longjmp.
    lua_pushcfunction(L, scan_referenced_tables, "scan_referenced_tables");
    lua_pushlightuserdata(L, &ctx);
    lua_pushvalue(L, resultIdx);
    const int status = lua_pcall(L, 2, 0, 0);
    L->global->GCthreshold = oldThreshold;
    if (status != LUA_OK)
    {
        lua_error(L);
        return 0;
    }

    lua_settop(L, resultIdx);
    return 1;
}

void register_lib(lua_State* L)
{
    if (!L)
        return;
    Environment->make_global(L, ("getpcd"), getpcd, Reflection::funcnameinc++);
    Environment->make_global(L, ("getpcdprop"), getpcd, Reflection::funcnameinc++);
    Environment->make_global(L, ("getbspval"), getbspval, Reflection::funcnameinc++);
    Environment->make_global(L, ("getreferencedby"), getreferencedby, Reflection::funcnameinc++);
    Environment->make_global(L, ("getreferences"), getreferencedby, Reflection::funcnameinc++);
    Environment->make_global(L, ("isscriptable"), isscriptable, Reflection::funcnameinc++);
    Environment->make_global(L, ("isscriptable"), isscriptable, Reflection::funcnameinc++);
    Environment->make_global(L, ("is_scriptable"), isscriptable, Reflection::funcnameinc++);

    Environment->make_global(L, ("setscriptable"), setscriptable, Reflection::funcnameinc++);
    Environment->make_global(L, ("set_scriptable"), setscriptable, Reflection::funcnameinc++);

    Environment->make_global(L, ("gethiddenproperty"), gethiddenproperty, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_hidden_property"), gethiddenproperty, Reflection::funcnameinc++);
    Environment->make_global(L, ("gethiddenprop"), gethiddenproperty, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_hidden_prop"), gethiddenproperty, Reflection::funcnameinc++);

    Environment->make_global(L, ("sethiddenproperty"), sethiddenproperty, Reflection::funcnameinc++);
    Environment->make_global(L, ("set_hidden_property"), sethiddenproperty, Reflection::funcnameinc++);
    Environment->make_global(L, ("sethiddenprop"), sethiddenproperty, Reflection::funcnameinc++);
    Environment->make_global(L, ("set_hidden_prop"), sethiddenproperty, Reflection::funcnameinc++);

    Environment->make_global(L, ("gethiddenproperties"), gethiddenproperties, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_hidden_properties"), gethiddenproperties, Reflection::funcnameinc++);

    Environment->make_global(L, ("getproperties"), getproperties, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_properties"), getproperties, Reflection::funcnameinc++);

    Environment->make_global(L, "getcallbackvalue", getcallbackvalue, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_callback_value"), getcallbackvalue, Reflection::funcnameinc++);
    Environment->make_global(L, ("getcallbackmember"), getcallbackvalue, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_callback_member"), getcallbackvalue, Reflection::funcnameinc++);

    Environment->make_global(L, ("getcallbackthread"), getcallbackthread, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_callback_thread"), getcallbackthread, Reflection::funcnameinc++);

    Environment->make_global(L, ("geteventmember"), geteventmember, Reflection::funcnameinc++);
    Environment->make_global(L, ("get_event_member"), geteventmember, Reflection::funcnameinc++);

    Environment->make_global(L, ("setcallbackvalue"), setcallbackvalue, Reflection::funcnameinc++);
    Environment->make_global(L, ("set_callback_value"), setcallbackvalue, Reflection::funcnameinc++);
    Environment->make_global(L, ("setcallbackmember"), setcallbackvalue, Reflection::funcnameinc++);
    Environment->make_global(L, ("set_callback_member"), setcallbackvalue, Reflection::funcnameinc++);
}
} // namespace Reflection
