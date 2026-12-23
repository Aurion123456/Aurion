#include "Regex.hpp"

#include "client/env/env.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "utils/utils.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <exception>
#include <mutex>
#include <regex>
#include <unordered_set>
#include <vector>

namespace Regex
{
namespace
{
constexpr const char* kRegexMetatableKey = "Aurion.RegexMeta";

std::mutex g_regexMutex;
std::unordered_set<const RegexObject*> g_liveRegexObjects;

bool destroy_regex_object(RegexObject* obj)
{
    if (!obj)
        return false;
    {
        std::lock_guard<std::mutex> lk(g_regexMutex);
        if (obj->magic != REGEX_MAGIC || g_liveRegexObjects.erase(obj) == 0)
            return false;
        obj->magic = 0;
    }
    obj->~RegexObject();
    return true;
}

void regex_object_dtor(lua_State*, void* data)
{
    destroy_regex_object(static_cast<RegexObject*>(data));
}

RegexObject* check_regex_object(lua_State* L, int idx)
{
    if (lua_type(L, idx) != LUA_TUSERDATA || lua_objlen(L, idx) < sizeof(RegexObject))
        luaL_error(L, ("invalid Regex object"));
    auto* obj = static_cast<RegexObject*>(lua_touserdata(L, idx));
    bool live = false;
    if (obj)
    {
        std::lock_guard<std::mutex> lk(g_regexMutex);
        live = obj->magic == REGEX_MAGIC && g_liveRegexObjects.find(obj) != g_liveRegexObjects.end();
    }
    if (!live)
        luaL_error(L, ("invalid Regex object"));
    return obj;
}

void push_regex_metatable(lua_State* L)
{
    lua_pushstring(L, kRegexMetatableKey);
    lua_rawget(L, LUA_REGISTRYINDEX);
    if (lua_istable(L, -1))
        return;

    lua_pop(L, 1);
    lua_newtable(L);
    lua_pushcfunction(L, regex_index, ("__index"));
    lua_setfield(L, -2, ("__index"));
    lua_pushstring(L, ("Regex"));
    lua_setfield(L, -2, ("__type"));
    lua_pushstring(L, kRegexMetatableKey);
    lua_pushvalue(L, -2);
    lua_rawset(L, LUA_REGISTRYINDEX);
}
} // namespace

int regex_match(lua_State* L)
{
    auto* obj = check_regex_object(L, 1);
    size_t contentsLen = 0;
    const char* contents = luaL_checklstring(L, 2, &contentsLen);
    char error[512] = {};
    bool failed = false;
    try
    {
        std::string str(contents, contentsLen);
        std::smatch match;
        if (std::regex_search(str, match, obj->pattern))
        {
            lua_newtable(L);
            lua_newtable(L);
            int outIndex = 1;
            for (size_t i = 0; i < match.size(); ++i)
            {
                if (i > 0 &&
                    std::find(obj->nonCapturing.begin(), obj->nonCapturing.end(), (int)i) != obj->nonCapturing.end())
                    continue;

                if (!match[i].matched)
                {
                    lua_pushboolean(L, 0);
                }
                else
                {
                    const std::string capture = match[i].str();
                    lua_pushlstring(L, capture.data(), capture.size());
                }
                lua_rawseti(L, -2, outIndex++);
            }
            lua_setfield(L, -2, "Captures");
            // Start/End are 1-based and End is inclusive.
            lua_pushinteger(L, static_cast<lua_Integer>(match.position()) + 1);
            lua_setfield(L, -2, "Start");
            lua_pushinteger(L, static_cast<lua_Integer>(match.position() + match.length()));
            lua_setfield(L, -2, "End");
            const std::string whole = match[0].str();
            lua_pushlstring(L, whole.data(), whole.size());
            lua_setfield(L, -2, "Match");
            return 1;
        }
        lua_pushnil(L);
        return 1;
    }
    catch (const std::exception& e)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "Regex error: %s", e.what());
    }
    catch (...)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "Regex error: unknown exception");
    }

    if (failed)
    {
        luaL_error(L, "%s", error);
        return 0;
    }
    lua_pushnil(L);
    return 1;
}

int regex_matchmany(lua_State* L)
{
    auto* obj = check_regex_object(L, 1);
    size_t contentsLen = 0;
    const char* contents = luaL_checklstring(L, 2, &contentsLen);
    char error[512] = {};
    bool failed = false;
    try
    {
        std::string str(contents, contentsLen);
        lua_newtable(L);
        int idx = 1;
        auto begin = std::sregex_iterator(str.begin(), str.end(), obj->pattern);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it)
        {
            const std::string whole = (*it)[0].str();
            lua_pushlstring(L, whole.data(), whole.size());
            lua_rawseti(L, -2, idx++);
        }
        return 1;
    }
    catch (const std::exception& e)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "Regex error: %s", e.what());
    }
    catch (...)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "Regex error: unknown exception");
    }

    if (failed)
    {
        luaL_error(L, "%s", error);
        return 0;
    }
    lua_newtable(L);
    return 1;
}

int regex_replace(lua_State* L)
{
    auto* obj = check_regex_object(L, 1);
    size_t contentsLen = 0;
    const char* contents = luaL_checklstring(L, 2, &contentsLen);
    size_t replacementLen = 0;
    const char* replacement = luaL_checklstring(L, 3, &replacementLen);
    char error[512] = {};
    bool failed = false;
    try
    {
        // Replace changes every match, not just the first one.
        std::string result = std::regex_replace(std::string(contents, contentsLen), obj->pattern,
                                                std::string(replacement, replacementLen));
        lua_pushlstring(L, result.data(), result.size());
        return 1;
    }
    catch (const std::exception& e)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "Regex error: %s", e.what());
    }
    catch (...)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "Regex error: unknown exception");
    }

    if (failed)
    {
        luaL_error(L, "%s", error);
        return 0;
    }
    lua_pushnil(L);
    return 1;
}

int regex_index(lua_State* L)
{
    size_t keyLen = 0;
    const char* key = luaL_checklstring(L, 2, &keyLen);
    if (keyLen == 5 && std::memcmp(key, "Match", 5) == 0)
    {
        lua_pushcfunction(L, regex_match, ("Match"));
        return 1;
    }
    if (keyLen == 9 && std::memcmp(key, "MatchMany", 9) == 0)
    {
        lua_pushcfunction(L, regex_matchmany, ("MatchMany"));
        return 1;
    }
    if (keyLen == 7 && std::memcmp(key, "Replace", 7) == 0)
    {
        lua_pushcfunction(L, regex_replace, ("Replace"));
        return 1;
    }
    if (keyLen == 7 && std::memcmp(key, "Pattern", 7) == 0)
    {
        auto* obj = check_regex_object(L, 1);
        lua_pushlstring(L, obj->patternStr.data(), obj->patternStr.size());
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int regex_gc(lua_State* L)
{
    if (lua_type(L, 1) != LUA_TUSERDATA || lua_objlen(L, 1) < sizeof(RegexObject))
        return 0;
    destroy_regex_object(static_cast<RegexObject*>(lua_touserdata(L, 1)));
    return 0;
}

int regex_new(lua_State* L)
{
    size_t patternLen = 0;
    const char* pattern = luaL_checklstring(L, 1, &patternLen);
    auto* obj = static_cast<RegexObject*>(lua_newuserdatadtor(L, sizeof(RegexObject), regex_object_dtor));
    obj->magic = 0;
    bool constructed = false;
    bool failed = false;
    char error[512] = {};

    try
    {
        new (obj) RegexObject();
        constructed = true;
        obj->magic = 0;
        obj->patternStr.assign(pattern, patternLen);

        std::string rewritten;
        rewritten.reserve(obj->patternStr.size());
        int groupIndex = 0;
        bool inClass = false;
        for (size_t i = 0; i < obj->patternStr.size(); ++i)
        {
            char c = obj->patternStr[i];

            if (c == '\\' && i + 1 < obj->patternStr.size())
            {
                rewritten += c;
                rewritten += obj->patternStr[++i];
                continue;
            }
            if (inClass)
            {
                if (c == ']')
                    inClass = false;
                rewritten += c;
                continue;
            }
            if (c == '[')
            {
                inClass = true;
                rewritten += c;
                continue;
            }
            if (c == '(')
            {
                if (i + 2 < obj->patternStr.size() && obj->patternStr[i + 1] == '?')
                {
                    const char kind = obj->patternStr[i + 2];
                    if (kind == ':')
                    {
                        obj->nonCapturing.push_back(++groupIndex);
                        rewritten += '(';
                        i += 2;
                        continue;
                    }
                    if (kind == '=' || kind == '!')
                    {
                        // Lookahead does not allocate a capture group.
                        rewritten += c;
                        continue;
                    }
                }
                ++groupIndex;
                rewritten += c;
                continue;
            }
            rewritten += c;
        }

        obj->pattern = std::regex(rewritten, std::regex::ECMAScript);
        {
            std::lock_guard<std::mutex> lk(g_regexMutex);
            g_liveRegexObjects.insert(obj);
            obj->magic = REGEX_MAGIC;
        }
    }
    catch (const std::exception& e)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "%s", e.what());
        if (constructed)
        {
            obj->magic = 0;
            obj->~RegexObject();
        }
    }
    catch (...)
    {
        failed = true;
        std::snprintf(error, sizeof(error), "unknown exception");
        if (constructed)
        {
            obj->magic = 0;
            obj->~RegexObject();
        }
    }

    if (failed)
    {
        luaL_error(L, "Regex.new: invalid pattern: %s", error[0] ? error : "unknown error");
        return 0;
    }

    push_regex_metatable(L);
    lua_setmetatable(L, -2);

    return 1;
}

int regex_escape(lua_State* L)
{
    size_t len = 0;
    const char* str = luaL_checklstring(L, 1, &len);
    std::string result;
    for (size_t i = 0; i < len; ++i)
    {
        const char c = str[i];
        if (strchr(R"(\.^$|?*+()[]{})", c))
            result += '\\';
        result += c;
    }
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

void register_lib(lua_State* L)
{
    lua_newtable(L);
    Environment->make_table_function(L, ("new"), regex_new, Regex::funcnameinc++);
    Environment->make_table_function(L, ("Escape"), regex_escape, Regex::funcnameinc++);
    Environment->make_table_function(L, ("escape"), regex_escape, Regex::funcnameinc++);
    lua_setglobal(L, ("Regex"));
}
} // namespace Regex
