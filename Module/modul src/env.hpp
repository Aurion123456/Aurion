#pragma once

#include "globals.hpp"

#include <lstate.h>
#include <luacode.h>
#include <lualib.h>

#include <shared_mutex>
#include <string>
#include <unordered_set>
#include <vector>

class EnvironmentAPI
{
  public:
    int func_id_counter = 0;
    std::vector<Closure*> function_array;
    std::shared_mutex c_functions_mutex;
    std::unordered_set<lua_CFunction> c_functions;


    void TrackClosure(Closure* c);
    bool IsTrackedCFunction(lua_CFunction f);



    void make_global(lua_State* LuaState, const char* name, lua_CFunction func, int id);



    void make_table_function(lua_State* LuaState, const char* name, lua_CFunction func, int id);


    void make_aliases(lua_State* LuaState, lua_CFunction func, int id, std::initializer_list<const char*> aliases);


    void initalizeEnvironment(lua_State* LuaState);


    void ResetState();

    int ImportClientGlobals(lua_State* L, LuaTable* Source);
};

extern EnvironmentAPI* Environment;
void SyncClientLuauFlags();
