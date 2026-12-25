#include "Regex.hpp"

#include "client/env/env.hpp"
#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "utils/utils.hpp"

#include <algorithm>
#include <cstring>
#include <regex>
#include <vector>

namespace Regex
{

int regex_match(lua_State* L)
{

    auto* obj = reinterpret_cast<RegexObject*>(lua_touserdata(L, 1));
    if (!obj || obj->magic != REGEX_MAGIC)
        luaL_error(L, ("invalid Regex object"));
    size_t contentsLen = 0;
    const char* contents = luaL_checklstring(L, 2, &contentsLen);
    std::string str(contents ? contents : "", contentsLen);
    std::smatch match;
    bool found = false;
    try
    {
        found = std::regex_search(str, match, obj->pattern);
    }
    catch (const std::regex_error& e)
    {
        luaL_error(L, "Regex:Match failed: %s", e.what());
    }
    if (found)
    {
        // Volt/Kiss: one-based inclusive byte positions plus Captures where
        // Captures[1] is the full match, numbered groups start at 2, and a
        // group that did not participate is false.
        lua_newtable(L);
        const auto position = match.position(0);
        const auto length = match.length(0);
        lua_pushinteger(L, static_cast<lua_Integer>(position) + 1);
        lua_setfield(L, -2, "Start");
        lua_pushinteger(L, static_cast<lua_Integer>(position + length));
        lua_setfield(L, -2, "End");
        lua_newtable(L);
        int outIndex = 1;
        for (size_t i = 0; i < match.size(); ++i)
        {
            if (i > 0 &&
                std::find(obj->nonCapturing.begin(), obj->nonCapturing.end(), (int)i) != obj->nonCapturing.end())
                continue;

            if (match[i].matched)
                lua_pushlstring(L, match[i].str().data(), match[i].str().size());
            else
                lua_pushboolean(L, 0);
            lua_rawseti(L, -2, outIndex++);
        }
        lua_setfield(L, -2, "Captures");
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int regex_matchmany(lua_State* L)
{

    auto* obj = reinterpret_cast<RegexObject*>(lua_touserdata(L, 1));
    if (!obj || obj->magic != REGEX_MAGIC)
        luaL_error(L, ("invalid Regex object"));
    size_t contentsLen = 0;
    const char* contents = luaL_checklstring(L, 2, &contentsLen);
    std::string str(contents ? contents : "", contentsLen);
    std::vector<std::string> matches;
    try
    {
        auto begin = std::sregex_iterator(str.begin(), str.end(), obj->pattern);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it)
            matches.push_back((*it)[0].str());
    }
    catch (const std::regex_error& e)
    {
        luaL_error(L, "Regex:MatchMany failed: %s", e.what());
    }
    lua_newtable(L);
    int idx = 1;
    for (const auto& m : matches)
    {
        lua_pushlstring(L, m.data(), m.size());
        lua_rawseti(L, -2, idx++);
    }
    return 1;
}

int regex_replace(lua_State* L)
{

    auto* obj = reinterpret_cast<RegexObject*>(lua_touserdata(L, 1));
    if (!obj || obj->magic != REGEX_MAGIC)
        luaL_error(L, ("invalid Regex object"));
    size_t contentsLen = 0;
    const char* contents = luaL_checklstring(L, 2, &contentsLen);
    size_t replacementLen = 0;
    const char* replacement = luaL_checklstring(L, 3, &replacementLen);
    // Replace changes every match, not just the first one.
    std::string result;
    try
    {
        result = std::regex_replace(std::string(contents ? contents : "", contentsLen), obj->pattern,
                                    std::string(replacement ? replacement : "", replacementLen));
    }
    catch (const std::regex_error& e)
    {
        luaL_error(L, "Regex:Replace failed: %s", e.what());
    }
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

int regex_index(lua_State* L)
{

    const char* key = luaL_checkstring(L, 2);
    if (strcmp(key, ("Pattern")) == 0)
    {
        auto* obj = reinterpret_cast<RegexObject*>(lua_touserdata(L, 1));
        if (!obj || obj->magic != REGEX_MAGIC)
            luaL_error(L, ("invalid Regex object"));
        lua_pushlstring(L, obj->patternStr.data(), obj->patternStr.size());
        return 1;
    }
    if (strcmp(key, ("Match")) == 0)
    {
        lua_pushcfunction(L, regex_match, ("Match"));
        return 1;
    }
    if (strcmp(key, ("MatchMany")) == 0)
    {
        lua_pushcfunction(L, regex_matchmany, ("MatchMany"));
        return 1;
    }
    if (strcmp(key, ("Replace")) == 0)
    {
        lua_pushcfunction(L, regex_replace, ("Replace"));
        return 1;
    }
    lua_pushnil(L);
    return 1;
}

int regex_gc(lua_State* L)
{

    auto* obj = reinterpret_cast<RegexObject*>(lua_touserdata(L, 1));
    if (obj && obj->magic == REGEX_MAGIC)
    {
        obj->magic = 0;
        obj->~RegexObject();
    }
    return 0;
}

int regex_new(lua_State* L)
{

    size_t patternLen = 0;
    const char* pattern = luaL_checklstring(L, 1, &patternLen);
    auto* obj = reinterpret_cast<RegexObject*>(lua_newuserdata(L, sizeof(RegexObject)));

    try
    {
        new (obj) RegexObject();
        obj->magic = REGEX_MAGIC;
        obj->patternStr.assign(pattern ? pattern : "", patternLen);

        std::string rewritten;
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
                if (i + 2 < obj->patternStr.size() && obj->patternStr[i + 1] == '?' && obj->patternStr[i + 2] == ':')
                {
                    obj->nonCapturing.push_back(++groupIndex);
                    rewritten += '(';
                    i += 2;
                    continue;
                }
                ++groupIndex;
                rewritten += c;
                continue;
            }
            rewritten += c;
        }

        obj->pattern = std::regex(rewritten, std::regex::ECMAScript);
    }
    catch (const std::regex_error& e)
    {
        const std::string err = e.what();
        obj->magic = 0;
        obj->~RegexObject();
        lua_pushfstring(L, ("Regex.new: invalid pattern: %s"), err.c_str());
        lua_error(L);
    }

    lua_newtable(L);
    lua_pushcfunction(L, regex_index, ("__index"));
    lua_setfield(L, -2, ("__index"));
    lua_pushcfunction(L, regex_gc, ("__gc"));
    lua_setfield(L, -2, ("__gc"));
    lua_pushstring(L, ("Regex"));
    lua_setfield(L, -2, ("__type"));
    lua_setmetatable(L, -2);

    return 1;
}

int regex_escape(lua_State* L)
{

    size_t strLen = 0;
    const char* str = luaL_checklstring(L, 1, &strLen);
    std::string result;
    if (str)
    {
        for (size_t i = 0; i < strLen; ++i)
        {
            const char c = str[i];
            if (c != 0 && strchr(R"(\.^$|?*+()[]{})", c))
                result += '\\';
            result += c;
        }
    }
    lua_pushlstring(L, result.data(), result.size());
    return 1;
}

void register_lib(lua_State* L)
{
    lua_newtable(L);
    Environment->make_table_function(L, ("new"), regex_new, Regex::funcnameinc++);
    Environment->make_table_function(L, ("Escape"), regex_escape, Regex::funcnameinc++);
    lua_getfield(L, -1, ("Escape"));
    lua_setfield(L, -2, ("escape"));
    lua_setglobal(L, ("Regex"));
}
} // namespace Regex
