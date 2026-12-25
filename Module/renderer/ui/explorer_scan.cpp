#include "renderer/ui/explorer_scan.hpp"

#include "core/roblox/offsets/update.hpp"

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <unordered_set>

namespace
{
constexpr uintptr_t kMinPointer = 0x10000;
constexpr uintptr_t kMaxPointer = 0x7FFFFFFFFFFFULL;
constexpr uint64_t kChildStride = 16;
constexpr uint64_t kMaxChildrenPerInstance = 10000;
constexpr size_t kMaxNameLength = 256;
constexpr size_t kMaxClassNameLength = 128;
// Hard ceiling on the walk: a caller asking for more gets a truncated result
// instead of an unbounded allocation.
constexpr size_t kMaxScanNodes = 100000;
// Wall-clock ceiling. A stale pointer can make SEH reads slow; the scan must
// never hold the worker (or a module unload join) hostage.
constexpr uint64_t kMaxScanMs = 5000;

inline bool plausible(uintptr_t value)
{
    return value >= kMinPointer && value <= kMaxPointer;
}

inline bool scan_cancelled(const std::atomic<bool>* cancel) noexcept
{
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

inline bool scan_expired(uint64_t started) noexcept
{
    return GetTickCount64() - started >= kMaxScanMs;
}

bool seh_copy(void* dst, const void* src, size_t size) noexcept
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

bool read_u64(uintptr_t address, uint64_t& out) noexcept
{
    if (!plausible(address))
        return false;
    return seh_copy(&out, reinterpret_cast<const void*>(address), sizeof(out));
}

// Engine strings are MSVC std::string: { char data[16] | char* ptr; size_t len; size_t cap; }.
std::string read_engine_string(uintptr_t object, size_t maxLength)
{
    if (!plausible(object))
        return {};

    uint64_t length = 0;
    uint64_t capacity = 0;
    if (!read_u64(object + 0x10, length) || !read_u64(object + 0x18, capacity))
        return {};
    if (length == 0 || length > maxLength || length > kMaxNameLength || capacity < length || capacity > (1ULL << 24))
        return {};

    uintptr_t data = object;
    if (capacity >= 16)
    {
        uint64_t ptr = 0;
        if (!read_u64(object, ptr) || !plausible(ptr))
            return {};
        data = static_cast<uintptr_t>(ptr);
    }

    char buffer[kMaxNameLength + 1] = {};
    if (!seh_copy(buffer, reinterpret_cast<const void*>(data), static_cast<size_t>(length)))
        return {};
    for (size_t i = 0; i < length; ++i)
    {
        const unsigned char ch = static_cast<unsigned char>(buffer[i]);
        if (ch < 0x20 || ch == 0x7F)
            return {};
    }
    return std::string(buffer, static_cast<size_t>(length));
}

std::string read_class_name(uintptr_t instance)
{
    uint64_t descriptor = 0;
    if (!read_u64(instance + Offsets::Instance::ClassDescriptor, descriptor) || !plausible(descriptor))
        return {};

    uint64_t namePtr = 0;
    if (read_u64(descriptor + Offsets::Instance::ClassName, namePtr) && plausible(namePtr))
    {
        std::string name = read_engine_string(static_cast<uintptr_t>(namePtr), kMaxClassNameLength);
        if (!name.empty())
            return name;
    }
    return read_engine_string(static_cast<uintptr_t>(descriptor) + Offsets::Instance::ClassName, kMaxClassNameLength);
}

void read_children(uintptr_t instance, std::vector<uint64_t>& out, const std::atomic<bool>* cancel, uint64_t started)
{
    out.clear();
    uint64_t container = 0;
    if (!read_u64(instance + Offsets::DataModel::Children, container) || !plausible(container))
        return;

    uint64_t start = 0;
    uint64_t end = 0;
    if (!read_u64(container, start) || !read_u64(container + sizeof(uint64_t), end))
        return;
    if (!plausible(start) || end <= start)
        return;

    const uint64_t bytes = end - start;
    if (bytes > kMaxChildrenPerInstance * kChildStride || (bytes % kChildStride) != 0)
        return;

    const uint64_t count = bytes / kChildStride;
    out.reserve(static_cast<size_t>(count));
    for (uint64_t i = 0; i < count; ++i)
    {
        if (scan_cancelled(cancel) || scan_expired(started))
            break;
        uint64_t child = 0;
        if (read_u64(static_cast<uintptr_t>(start + i * kChildStride), child) && plausible(child))
            out.push_back(child);
    }
}

uintptr_t get_data_model()
{
    uint64_t fake = 0;
    if (!read_u64(Offsets::DataModel::FakeDataModelPointer, fake) || !plausible(static_cast<uintptr_t>(fake)))
        return 0;
    uint64_t dataModel = 0;
    if (!read_u64(static_cast<uintptr_t>(fake) + Offsets::DataModel::FakeDataModelToDataModel, dataModel) ||
        !plausible(static_cast<uintptr_t>(dataModel)))
        return 0;
    return static_cast<uintptr_t>(dataModel);
}

struct name_layout_t
{
    int kind = -1; // see explorer_scan_result_t
    uint64_t offset = 0;
};

name_layout_t detect_name_layout(uintptr_t workspace)
{
    if (!workspace)
        return {};
    static const char kExpected[] = "Workspace";

    for (uint64_t off = 0x08; off <= 0x200; off += 8)
    {
        if (read_engine_string(workspace + off, kMaxNameLength) == kExpected)
            return {0, off};
    }
    for (uint64_t off = 0x08; off <= 0x200; off += 8)
    {
        uint64_t ptr = 0;
        if (!read_u64(workspace + off, ptr) || !plausible(ptr))
            continue;
        if (read_engine_string(static_cast<uintptr_t>(ptr), kMaxNameLength) == kExpected)
            return {1, off};
    }
    uint64_t container = 0;
    if (read_u64(workspace, container) && plausible(container))
    {
        for (uint64_t off = 0x00; off <= 0x200; off += 8)
        {
            if (read_engine_string(static_cast<uintptr_t>(container) + off, kMaxNameLength) == kExpected)
                return {2, off};
        }
    }
    return {};
}

std::string read_instance_name(uintptr_t instance, const name_layout_t& layout)
{
    if (layout.kind == 0)
        return read_engine_string(instance + layout.offset, kMaxNameLength);
    if (layout.kind == 1)
    {
        uint64_t ptr = 0;
        if (read_u64(instance + layout.offset, ptr) && plausible(ptr))
            return read_engine_string(static_cast<uintptr_t>(ptr), kMaxNameLength);
        return {};
    }
    if (layout.kind == 2)
    {
        uint64_t container = 0;
        if (read_u64(instance, container) && plausible(container))
            return read_engine_string(static_cast<uintptr_t>(container) + layout.offset, kMaxNameLength);
        return {};
    }
    return {};
}

std::string lower_ascii(std::string value)
{
    for (char& ch : value)
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    return value;
}

int service_priority(const std::string& name)
{
    static const char* kOrder[] = {"Workspace",
                                   "Players",
                                   "Lighting",
                                   "MaterialService",
                                   "NetworkClient",
                                   "ReplicatedFirst",
                                   "ReplicatedStorage",
                                   "ServerScriptService",
                                   "ServerStorage",
                                   "StarterGui",
                                   "StarterPack",
                                   "StarterPlayer",
                                   "Teams",
                                   "SoundService",
                                   "Chat",
                                   "TextChatService",
                                   "LocalizationService"};
    for (size_t i = 0; i < sizeof(kOrder) / sizeof(kOrder[0]); ++i)
    {
        if (name == kOrder[i])
            return static_cast<int>(i);
    }
    return -1;
}
} // namespace

explorer_scan_result_t explorer_scan_datamodel(size_t maxNodes, const std::atomic<bool>* cancel)
{
    explorer_scan_result_t result;
    const uint64_t started = GetTickCount64();
    if (maxNodes == 0 || scan_cancelled(cancel))
        return result;

    const size_t nodeCap = maxNodes < kMaxScanNodes ? maxNodes : kMaxScanNodes;
    if (nodeCap < maxNodes)
        result.truncated = true;

    const uintptr_t dataModel = get_data_model();
    if (!dataModel || scan_cancelled(cancel) || scan_expired(started))
        return result;

    struct raw_node_t
    {
        uintptr_t address = 0;
        int parent = -1;
        std::string name;
        std::string class_name;
        std::string lower_name;
        std::string lower_class;
        std::vector<int> children;
    };

    std::vector<raw_node_t> raw;
    raw.reserve(std::min<size_t>(nodeCap, 4096));
    std::unordered_set<uint64_t> visited;
    visited.reserve(std::min<size_t>(nodeCap * 2, 16384));

    name_layout_t layout;
    bool layout_checked = false;

    std::vector<uint64_t> childAddresses;
    {
        uintptr_t root = dataModel;
        const std::string rootClass = read_class_name(root);
        raw_node_t node;
        node.address = root;
        node.parent = -1;
        node.class_name = rootClass.empty() ? "DataModel" : rootClass;
        node.name = "game";
        raw.push_back(std::move(node));
        visited.insert(root);
    }

    // Level-order expansion, same shape as the old Lua scanner.
    bool stopped = false;
    for (size_t i = 0; i < raw.size() && !stopped; ++i)
    {
        if (raw.size() >= nodeCap)
        {
            result.truncated = true;
            break;
        }
        if (scan_cancelled(cancel) || scan_expired(started))
        {
            result.truncated = true;
            stopped = true;
            break;
        }
        read_children(raw[i].address, childAddresses, cancel, started);
        for (uint64_t child : childAddresses)
        {
            if (raw.size() >= nodeCap)
            {
                result.truncated = true;
                stopped = true;
                break;
            }
            if (scan_cancelled(cancel) || scan_expired(started))
            {
                result.truncated = true;
                stopped = true;
                break;
            }
            if (child == 0 || visited.find(child) != visited.end())
                continue;
            const uintptr_t address = static_cast<uintptr_t>(child);
            raw_node_t node;
            node.address = address;
            node.parent = static_cast<int>(i);
            node.class_name = read_class_name(address);
            if (node.class_name.empty())
                node.class_name = "Instance";
            if (!layout_checked && node.class_name == "Workspace")
            {
                layout = detect_name_layout(address);
                layout_checked = true;
            }
            const int index = static_cast<int>(raw.size());
            raw.push_back(std::move(node));
            raw[i].children.push_back(index);
            visited.insert(address);
        }
    }

    if (!layout_checked || layout.kind < 0)
    {
        // Could not confirm the instance name layout for this client build;
        // the caller falls back to the Lua scan.
        return result;
    }

    for (size_t i = 0; i < raw.size(); ++i)
    {
        if (scan_cancelled(cancel) || scan_expired(started))
        {
            result.truncated = true;
            return result;
        }
        raw_node_t& node = raw[i];
        if (node.name.empty())
            node.name = read_instance_name(node.address, layout);
        if (node.name.empty())
            node.name = node.class_name;
        node.lower_name = lower_ascii(node.name);
        node.lower_class = lower_ascii(node.class_name);
    }

    result.name_kind = layout.kind;
    result.name_offset = layout.offset;

    // Sort sibling lists: root services in canonical order, everything else by
    // lowercase name/class so the tree does not shuffle between refreshes.
    for (size_t i = 0; i < raw.size(); ++i)
    {
        auto& kids = raw[i].children;
        if (kids.size() < 2)
            continue;
        const bool isRoot = i == 0;
        std::stable_sort(kids.begin(), kids.end(),
                         [&](int a, int b)
                         {
                             const raw_node_t& na = raw[a];
                             const raw_node_t& nb = raw[b];
                             if (isRoot)
                             {
                                 const int pa = service_priority(na.name);
                                 const int pb = service_priority(nb.name);
                                 if (pa >= 0 && pb >= 0 && pa != pb)
                                     return pa < pb;
                                 if (pa >= 0 && pb < 0)
                                     return true;
                                 if (pb >= 0 && pa < 0)
                                     return false;
                             }
                             if (na.lower_name != nb.lower_name)
                                 return na.lower_name < nb.lower_name;
                             if (na.lower_class != nb.lower_class)
                                 return na.lower_class < nb.lower_class;
                             return na.address < nb.address;
                         });
    }

    // Preorder emit with an explicit stack (deep chains must not blow the
    // call stack), remapping parents to the emitted indices.
    std::vector<int> remap(raw.size(), -1);
    std::vector<int> stack;
    stack.push_back(0);
    while (!stack.empty())
    {
        if (scan_cancelled(cancel) || scan_expired(started))
        {
            result.truncated = true;
            return result;
        }
        const int index = stack.back();
        stack.pop_back();
        const raw_node_t& node = raw[index];
        const int emitted = static_cast<int>(result.nodes.size());
        remap[index] = emitted;

        explorer_scan_node_t out;
        out.parent = node.parent >= 0 ? remap[node.parent] : -1;
        out.name = node.name;
        out.class_name = node.class_name;
        out.address = node.address;
        result.nodes.push_back(std::move(out));

        const auto& kids = raw[index].children;
        for (auto it = kids.rbegin(); it != kids.rend(); ++it)
            stack.push_back(*it);
    }

    result.ok = !result.nodes.empty();
    result.build_ms = GetTickCount64() - started;
    return result;
}

bool explorer_verify_class(uint64_t address, const std::string& expected_class_name)
{
    if (address == 0 || expected_class_name.empty())
        return false;
    const uintptr_t instance = static_cast<uintptr_t>(address);
    if (!plausible(instance))
        return false;
    uint64_t descriptor = 0;
    if (!read_u64(instance + Offsets::Instance::ClassDescriptor, descriptor) || !plausible(descriptor))
        return false;
    const std::string actual = read_class_name(instance);
    return !actual.empty() && actual == expected_class_name;
}
