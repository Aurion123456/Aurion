#include "client/env/libs/file_dialog/file_dialog.hpp"

#include "client/env/env.hpp"
#include "client/env/libs/filesystem/filesystem.hpp"
#include "client/env/yielding/yielding.hpp"
#include "core/globals.hpp"
#include "utils/utils.hpp"

#include <commdlg.h>
#include <objbase.h>
#include <shlobj.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <new>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

namespace FileDialog
{

constexpr const char* kItemMetatableName = "AurionFileDialogItem";
constexpr uint32_t kItemMagic = 0x46444954u;

struct FileItemData
{
    std::string path;
    uint32_t magic = 0;
};

std::mutex g_itemMutex;
std::unordered_set<const FileItemData*> g_liveItems;

static void item_dtor(lua_State*, void* data)
{
    auto* d = static_cast<FileItemData*>(data);
    if (!d)
        return;
    {
        std::lock_guard<std::mutex> lock(g_itemMutex);
        if (d->magic != kItemMagic || g_liveItems.erase(d) == 0)
            return;
        d->magic = 0;
    }
    d->~FileItemData();
}

static FileItemData* get_item(lua_State* L, int idx)
{
    if (lua_type(L, idx) != LUA_TUSERDATA || lua_objlen(L, idx) < static_cast<int>(sizeof(FileItemData)))
        return nullptr;
    auto* d = static_cast<FileItemData*>(lua_touserdata(L, idx));
    if (!d || !lua_getmetatable(L, idx))
        return nullptr;
    lua_pushstring(L, kItemMetatableName);
    lua_rawget(L, LUA_REGISTRYINDEX);
    const bool ok = lua_rawequal(L, -1, -2) != 0;
    lua_pop(L, 2);
    if (!ok)
        return nullptr;
    std::lock_guard<std::mutex> lock(g_itemMutex);
    return d->magic == kItemMagic && g_liveItems.find(d) != g_liveItems.end() ? d : nullptr;
}

static int item_read(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
        return 0;
    std::ifstream in(std::filesystem::path(d->path), std::ios::binary);
    if (!in)
        luaL_error(L, ("AurionFileDialogItem.Read: cannot read file"));
    std::string data((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    lua_pushlstring(L, data.data(), data.size());
    return 1;
}

static int item_write(lua_State* L, bool append)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
        return 0;
    size_t len = 0;
    const char* s = luaL_checklstring(L, 2, &len);
    Filesystem::CloseAllCachedWriteHandles();
    std::ofstream out(std::filesystem::path(d->path), std::ios::binary | (append ? std::ios::app : std::ios::trunc));
    if (!out)
        luaL_error(L, ("AurionFileDialogItem.Write: cannot open file"));
    out.write(s, (std::streamsize)len);
    // The destructor closes/flushes after return, where failures cannot be
    // reported. Close explicitly and verify the stream state.
    out.close();
    if (!out)
        luaL_error(L, ("AurionFileDialogItem.Write: write failed"));
    return 0;
}

static int item_write_entry(lua_State* L)
{
    return item_write(L, false);
}

static int item_append(lua_State* L)
{
    return item_write(L, true);
}

static int item_delete(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
        return 0;
    Filesystem::CloseAllCachedWriteHandles();
    std::error_code ec;
    std::filesystem::remove_all(std::filesystem::path(d->path), ec);
    if (ec)
        luaL_error(L, ("AurionFileDialogItem.Delete: delete failed"));
    return 0;
}

static int item_getname(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
        return 0;
    lua_pushstring(L, std::filesystem::path(d->path).filename().string().c_str());
    return 1;
}

static int item_isfile(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    std::error_code ec;
    lua_pushboolean(L, d && std::filesystem::is_regular_file(std::filesystem::path(d->path), ec));
    return 1;
}

static int item_isfolder(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    std::error_code ec;
    lua_pushboolean(L, d && std::filesystem::is_directory(std::filesystem::path(d->path), ec));
    return 1;
}

static int item_list(lua_State* L);

static int item_makefolder(lua_State* L);

static int item_index(lua_State* L)
{
    size_t keyLen = 0;
    const char* key = luaL_checklstring(L, 2, &keyLen);
    const auto is = [&](const char* name)
    {
        const size_t len = std::strlen(name);
        return keyLen == len && std::memcmp(key, name, len) == 0;
    };
    if (is("Read"))
        lua_pushcfunction(L, item_read, ("AurionFileDialogItem.Read"));
    else if (is("Write"))
        lua_pushcfunction(L, item_write_entry, ("AurionFileDialogItem.Write"));
    else if (is("Append"))
        lua_pushcfunction(L, item_append, ("AurionFileDialogItem.Append"));
    else if (is("Delete"))
        lua_pushcfunction(L, item_delete, ("AurionFileDialogItem.Delete"));
    else if (is("GetName"))
        lua_pushcfunction(L, item_getname, ("AurionFileDialogItem.GetName"));
    else if (is("IsFile"))
        lua_pushcfunction(L, item_isfile, ("AurionFileDialogItem.IsFile"));
    else if (is("IsFolder"))
        lua_pushcfunction(L, item_isfolder, ("AurionFileDialogItem.IsFolder"));
    else if (is("List"))
        lua_pushcfunction(L, item_list, ("AurionFileDialogItem.List"));
    else if (is("MakeFolder"))
        lua_pushcfunction(L, item_makefolder, ("AurionFileDialogItem.MakeFolder"));
    else
        lua_pushnil(L);
    return 1;
}

static int item_tostring(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
    {
        // __tostring must return a string or tostring() raises.
        lua_pushstring(L, "AurionFileDialogItem");
        return 1;
    }
    lua_pushstring(L, d->path.c_str());
    return 1;
}

static void ensure_item_meta(lua_State* L)
{
    lua_rawcheckstack(L, 8);
    lua_pushstring(L, kItemMetatableName);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushcfunction(L, item_index, ("__index"));
    lua_setfield(L, -2, ("__index"));
    lua_pushcfunction(L, item_tostring, ("__tostring"));
    lua_setfield(L, -2, ("__tostring"));
    lua_pushstring(L, ("AurionFileDialogItem"));
    lua_setfield(L, -2, ("__type"));
    lua_pushstring(L, kItemMetatableName);
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_REGISTRYINDEX);
    lua_pop(L, 1);
}

static void push_item(lua_State* L, const std::string& path)
{
    ensure_item_meta(L);
    void* storage = lua_newuserdatadtor(L, sizeof(FileItemData), item_dtor);
    auto* d = new (storage) FileItemData{};
    d->magic = 0;
    try
    {
        d->path = path;
    }
    catch (...)
    {
        d->~FileItemData();
        luaL_error(L, ("AurionFileDialogItem: out of memory"));
    }
    {
        std::lock_guard<std::mutex> lock(g_itemMutex);
        g_liveItems.insert(d);
        d->magic = kItemMagic;
    }
    lua_pushstring(L, kItemMetatableName);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1))
        lua_setmetatable(L, -2);
    else
        lua_pop(L, 1);
}

static bool collect_item_paths(const std::string& directory, bool recursive, std::vector<std::string>& paths)
{
    try
    {
        std::error_code ec;
        const std::filesystem::path root(directory);
        if (!std::filesystem::is_directory(root, ec) || ec)
            return false;
        if (recursive)
        {
            std::filesystem::recursive_directory_iterator it(root, ec), end;
            while (!ec && it != end)
            {
                if (paths.size() >= 100000)
                    return false;
                paths.push_back(it->path().string());
                it.increment(ec);
            }
        }
        else
        {
            std::filesystem::directory_iterator it(root, ec), end;
            while (!ec && it != end)
            {
                if (paths.size() >= 100000)
                    return false;
                paths.push_back(it->path().string());
                it.increment(ec);
            }
        }
        return !ec;
    }
    catch (const std::exception&)
    {
        return false;
    }
}

static int item_list(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
        return 0;
    const bool recursive = lua_toboolean(L, 2) != 0;
    std::vector<std::string> paths;
    if (!collect_item_paths(d->path, recursive, paths))
        luaL_error(L, ("AurionFileDialogItem.List: cannot list folder"));
    std::sort(paths.begin(), paths.end());
    lua_newtable(L);
    int idx = 0;
    for (const auto& p : paths)
    {
        push_item(L, p);
        lua_rawseti(L, -2, ++idx);
    }
    return 1;
}

static int item_makefolder(lua_State* L)
{
    FileItemData* d = get_item(L, 1);
    if (!d)
        return 0;
    size_t nameLen = 0;
    const char* name = luaL_checklstring(L, 2, &nameLen);
    if (nameLen == 0 || std::memchr(name, '\0', nameLen) != nullptr)
        luaL_error(L, ("AurionFileDialogItem.MakeFolder: invalid folder name"));
    std::filesystem::path target = std::filesystem::path(d->path) / std::string(name, nameLen);
    std::error_code ec;
    std::filesystem::create_directories(target, ec);
    if (ec)
        luaL_error(L, ("AurionFileDialogItem.MakeFolder: cannot create folder"));
    push_item(L, target.string());
    return 1;
}

struct DialogOptions
{
    bool aurion = false;
    std::string title;
    std::string filter;
    std::string initialDir;
    std::string suggestedName;
    std::string defExt;
};

static constexpr char kDefaultFilter[] = "All Files\0*.*\0";
static constexpr size_t kDefaultFilterLen = sizeof(kDefaultFilter) - 1;

static std::string string_arg_or(lua_State* L, int idx, const char* fallback, size_t fallbackLen)
{
    if (lua_isstring(L, idx))
    {
        size_t len = 0;
        const char* s = lua_tolstring(L, idx, &len);
        if (s)
            return std::string(s, len);
    }
    return std::string(fallback, fallbackLen);
}

static std::string opt_string_field(lua_State* L, int idx, const char* field)
{
    lua_getfield(L, idx, field);
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return "";
    }
    if (lua_type(L, -1) != LUA_TSTRING)
    {
        lua_pop(L, 1);
        luaL_argerror(L, idx, field);
    }
    size_t len = 0;
    const char* s = lua_tolstring(L, -1, &len);
    std::string v(s ? s : "", len);
    lua_pop(L, 1);
    return v;
}

static void parse_file_dialog_options(lua_State* L, int idx, DialogOptions& opt)
{
    opt.aurion = true;
    opt.title = opt_string_field(L, idx, ("title"));
    opt.initialDir = opt_string_field(L, idx, ("defaultPath"));
    opt.suggestedName = opt_string_field(L, idx, ("suggestedName"));
    opt.defExt = opt_string_field(L, idx, ("defaultExtension"));
    lua_getfield(L, idx, ("extensionFilter"));
    if (lua_isnil(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    if (!lua_istable(L, -1))
    {
        lua_pop(L, 1);
        luaL_argerror(L, idx, ("extensionFilter must be a table"));
    }
    std::string patterns;
    const int n = (int)lua_objlen(L, -1);
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(L, -1, i);
        if (lua_type(L, -1) != LUA_TSTRING)
        {
            lua_pop(L, 2);
            luaL_argerror(L, idx, ("extensionFilter entries must be strings"));
        }
        size_t entryLen = 0;
        const char* e = lua_tolstring(L, -1, &entryLen);
        if (!e || entryLen == 0 || std::memchr(e, '\0', entryLen) != nullptr)
        {
            lua_pop(L, 2);
            luaL_argerror(L, idx, ("extensionFilter entries must not contain NUL or be empty"));
        }
        std::string entry(e, entryLen);
        if (!patterns.empty())
            patterns += ";";
        if (entry.find('*') != std::string::npos)
            patterns += entry;
        else
            patterns += "*." + entry;
        lua_pop(L, 1);
    }
    lua_pop(L, 1);
    const char* label = patterns == "*.*" ? "All Files" : "Custom Files";
    opt.filter = label;
    opt.filter += '\0';
    opt.filter += patterns;
    opt.filter += '\0';
    opt.filter += "All Files";
    opt.filter += '\0';
    opt.filter += "*.*";
    opt.filter += '\0';
    opt.filter += '\0';
}

int openfiledialog(lua_State* L)
{
    DialogOptions opt;
    std::string filter = string_arg_or(L, 1, kDefaultFilter, kDefaultFilterLen);
    std::string title = string_arg_or(L, 2, "Open File", sizeof("Open File") - 1);
    if (lua_istable(L, 1))
    {
        parse_file_dialog_options(L, 1, opt);
        if (!opt.title.empty())
            title = opt.title;
        if (!opt.filter.empty())
            filter = opt.filter;
    }

    auto work = [filter, title, opt]() -> std::function<int(lua_State*)>
    {
        char filename[MAX_PATH] = {};
        if (!opt.suggestedName.empty())
            strncpy_s(filename, opt.suggestedName.c_str(), MAX_PATH - 1);
        OPENFILENAMEA ofn = {};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = NULL;
        ofn.lpstrFilter = filter.c_str();
        ofn.lpstrFile = filename;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrTitle = title.c_str();
        ofn.lpstrInitialDir = opt.initialDir.empty() ? NULL : opt.initialDir.c_str();
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;

        std::string result;
        bool ok = GetOpenFileNameA(&ofn) != FALSE;
        if (ok)
            result = filename;

        return [ok, result, aurion = opt.aurion](lua_State* L) -> int
        {
            if (!ok)
                lua_pushnil(L);
            else if (aurion)
                push_item(L, result);
            else
                lua_pushstring(L, result.c_str());
            return 1;
        };
    };

    if (lua_isyieldable(L))
        return Yielding::YieldExecution(L, work);

    auto resume = work();
    return resume(L);
}

int openfilesdialog(lua_State* L)
{
    std::string filter = string_arg_or(L, 1, kDefaultFilter, kDefaultFilterLen);
    std::string title = string_arg_or(L, 2, "Open Files", sizeof("Open Files") - 1);
    DialogOptions opt;
    if (lua_istable(L, 1))
    {
        parse_file_dialog_options(L, 1, opt);
        if (!opt.title.empty())
            title = opt.title;
        if (!opt.filter.empty())
            filter = opt.filter;
    }

    auto work = [filter, title, opt]() -> std::function<int(lua_State*)>
    {
        std::vector<char> filenames(32768, 0);
        OPENFILENAMEA ofn = {};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = NULL;
        ofn.lpstrFilter = filter.c_str();
        ofn.lpstrFile = filenames.data();
        ofn.nMaxFile = (DWORD)filenames.size();
        ofn.lpstrTitle = title.c_str();
        ofn.lpstrInitialDir = opt.initialDir.empty() ? NULL : opt.initialDir.c_str();
        ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR | OFN_ALLOWMULTISELECT | OFN_EXPLORER;

        std::vector<std::string> results;
        const bool picked = GetOpenFileNameA(&ofn) != FALSE;
        if (picked)
        {
            const char* dir = filenames.data();
            const char* end = dir + filenames.size();
            const size_t dirLen = strnlen(dir, filenames.size());
            if (dirLen < filenames.size())
            {
                const char* file = dir + dirLen + 1;
                if (file >= end || *file == '\0')
                {
                    results.emplace_back(dir, dirLen);
                }
                else
                {
                    while (file < end && *file)
                    {
                        const size_t fileLen = strnlen(file, static_cast<size_t>(end - file));
                        if (fileLen == 0 || file + fileLen >= end)
                            break;
                        results.emplace_back(dir, dirLen);
                        results.back() += '\\';
                        results.back().append(file, fileLen);
                        file += fileLen + 1;
                    }
                }
            }
        }

        return [results, picked, aurion = opt.aurion](lua_State* L) -> int
        {
            if (aurion && !picked)
            {
                lua_pushnil(L);
                return 1;
            }
            lua_newtable(L);
            int idx = 1;
            for (auto& s : results)
            {
                if (aurion)
                    push_item(L, s);
                else
                    lua_pushstring(L, s.c_str());
                lua_rawseti(L, -2, idx++);
            }
            return 1;
        };
    };

    if (lua_isyieldable(L))
        return Yielding::YieldExecution(L, work);

    auto resume = work();
    return resume(L);
}

int openfolderdialog(lua_State* L)
{
    std::string title = string_arg_or(L, 1, "Select Folder", sizeof("Select Folder") - 1);
    DialogOptions opt;
    if (lua_istable(L, 1))
    {
        parse_file_dialog_options(L, 1, opt);
        if (!opt.title.empty())
            title = opt.title;
    }

    auto work = [title, aurion = opt.aurion]() -> std::function<int(lua_State*)>
    {
        char path[MAX_PATH] = {};
        BROWSEINFOA bi = {};
        bi.lpszTitle = title.c_str();
        bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;

        LPITEMIDLIST pidl = SHBrowseForFolderA(&bi);
        std::string result;
        bool ok = false;
        if (pidl)
        {
            if (SHGetPathFromIDListA(pidl, path))
            {
                result = path;
                ok = true;
            }
            CoTaskMemFree(pidl);
        }
        return [ok, result, aurion](lua_State* L) -> int
        {
            if (!ok)
                lua_pushnil(L);
            else if (aurion)
                push_item(L, result);
            else
                lua_pushstring(L, result.c_str());
            return 1;
        };
    };

    if (lua_isyieldable(L))
        return Yielding::YieldExecution(L, work);

    auto resume = work();
    return resume(L);
}

int savefiledialog(lua_State* L)
{
    DialogOptions opt;
    std::string filter = string_arg_or(L, 1, kDefaultFilter, kDefaultFilterLen);
    std::string title = string_arg_or(L, 2, "Save File", sizeof("Save File") - 1);
    std::string content;
    bool hasContent = false;
    if (lua_istable(L, 2))
    {
        parse_file_dialog_options(L, 2, opt);
        if (lua_isstring(L, 1))
        {
            size_t len = 0;
            const char* s = lua_tolstring(L, 1, &len);
            content.assign(s, len);
            hasContent = true;
        }
        if (!opt.title.empty())
            title = opt.title;
        if (!opt.filter.empty())
            filter = opt.filter;
    }
    else if (lua_istable(L, 1))
    {
        parse_file_dialog_options(L, 1, opt);
        if (!opt.title.empty())
            title = opt.title;
        if (!opt.filter.empty())
            filter = opt.filter;
    }

    auto work = [filter, title, opt, content, hasContent]() -> std::function<int(lua_State*)>
    {
        char filename[MAX_PATH] = {};
        if (!opt.suggestedName.empty())
            strncpy_s(filename, opt.suggestedName.c_str(), MAX_PATH - 1);
        OPENFILENAMEA ofn = {};
        ofn.lStructSize = sizeof(ofn);
        ofn.hwndOwner = NULL;
        ofn.lpstrFilter = filter.c_str();
        ofn.lpstrFile = filename;
        ofn.nMaxFile = MAX_PATH;
        ofn.lpstrTitle = title.c_str();
        ofn.lpstrInitialDir = opt.initialDir.empty() ? NULL : opt.initialDir.c_str();
        ofn.lpstrDefExt = opt.defExt.empty() ? NULL : opt.defExt.c_str();
        ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;

        std::string result;
        bool ok = GetSaveFileNameA(&ofn) != FALSE;
        if (ok)
            result = filename;

        return [ok, result, aurion = opt.aurion, content, hasContent](lua_State* L) -> int
        {
            if (!ok)
            {
                lua_pushnil(L);
                return 1;
            }
            if (aurion)
            {
                if (hasContent)
                {
                    std::ofstream out(std::filesystem::path(result), std::ios::binary | std::ios::trunc);
                    if (!out)
                    {
                        lua_pushnil(L);
                        return 1;
                    }
                    out.write(content.data(), (std::streamsize)content.size());
                    out.close();
                    if (!out)
                    {
                        lua_pushnil(L);
                        return 1;
                    }
                }
                push_item(L, result);
            }
            else
                lua_pushstring(L, result.c_str());
            return 1;
        };
    };

    if (lua_isyieldable(L))
        return Yielding::YieldExecution(L, work);

    auto resume = work();
    return resume(L);
}

void register_lib(lua_State* L)
{
    ensure_item_meta(L);
    Environment->make_global(L, ("openfiledialog"), openfiledialog, FileDialog::funcnameinc++);
    Environment->make_global(L, ("openfilesdialog"), openfilesdialog, FileDialog::funcnameinc++);
    Environment->make_global(L, ("openfolderdialog"), openfolderdialog, FileDialog::funcnameinc++);
    Environment->make_global(L, ("savefiledialog"), savefiledialog, FileDialog::funcnameinc++);
}
} // namespace FileDialog
