#include "closures.hpp"

#include "env.hpp"
#include "Debug.hpp"
#include "execution.hpp"
#include "scheduler.hpp"

#include <lapi.h>
#include <lualib.h>

namespace Closures
{
std::unordered_set<Closure*> HiddenClosures;
std::vector<HiddenLevel> HiddenLevels;

static Proto* ResolveProtoOrigin(Proto* p)
{
    while (p)
    {
        auto it = ClonedProtoOrigins.find(p);
        if (it == ClonedProtoOrigins.end() || !it->second || it->second == p)
            break;
        p = it->second;
    }
    return p;
}

static bool ProtoIsActive(lua_State* L, Proto* target)
{
    if (!L || !target)
        return false;
    for (CallInfo* ci = L->ci; ci && ci >= L->base_ci; --ci)
    {
        if (!ci->func || !ttisfunction(ci->func))
            continue;
        Closure* cl = clvalue(ci->func);
        if (cl && !cl->isC && cl->l.p == target)
            return true;
    }
    return false;
}

static void PatchSingleProto(lua_State* L, Proto* target, int hookStackIdx)
{
    auto& backup = HookedProtos[target];
    if (backup.DispatcherRef == LUA_NOREF)
    {
        backup.code = target->code;
        backup.sizecode = target->sizecode;
        backup.codeentry = target->codeentry;
        backup.execdata = target->execdata;
        backup.exectarget = target->exectarget;
        backup.execflags = target->execflags;
        backup.k = target->k;
        backup.sizek = target->sizek;
        backup.p = target->p;
        backup.sizep = target->sizep;
        backup.lineinfo = target->lineinfo;
        backup.sizelineinfo = target->sizelineinfo;
        backup.abslineinfo = target->abslineinfo;
        backup.linegaplog2 = target->linegaplog2;
        backup.maxstacksize = target->maxstacksize;
        backup.numparams = target->numparams;
        backup.is_vararg = target->is_vararg;

        std::string bytecode = Execution::CompileScript(
            ("local f = debug.info(1, \"f\"); return __lunarium_hookfunction_dispatch(f, ...)"));
        if (luau_load(L, ("=hookproto"), bytecode.data(), bytecode.size(), 0) != LUA_OK)
            lua_error(L);

        Closure* loader = clvalue(index2addr(L, -1));
        Proto* disp = loader->l.p;
        backup.DispatcherRef = lua_ref(L, -1);
        lua_pop(L, 1);





        if (!ProtoIsActive(L, target))
        {
            target->code = disp->code;
            target->sizecode = disp->sizecode;
            target->codeentry = disp->codeentry;
            target->execdata = disp->execdata;
            target->exectarget = disp->exectarget;
            target->execflags = disp->execflags;
            target->k = disp->k;
            target->sizek = disp->sizek;
            target->p = disp->p;
            target->sizep = disp->sizep;
            target->lineinfo = disp->lineinfo;
            target->sizelineinfo = disp->sizelineinfo;
            target->abslineinfo = disp->abslineinfo;
            target->linegaplog2 = disp->linegaplog2;
            target->maxstacksize = disp->maxstacksize;
            target->numparams = disp->numparams;
            target->is_vararg = disp->is_vararg;
            task_scheduler::SetProtoCapabilities(target, &MaxCapabilities);
        }
    }

    if (backup.HookRef != LUA_NOREF)
    {
        lua_unref(L, backup.HookRef);
        backup.HookRef = LUA_NOREF;
    }

    lua_pushvalue(L, hookStackIdx);
    backup.HookRef = lua_ref(L, -1);
    lua_pop(L, 1);
    HookProtoRecords[target] = backup.HookRef;
}

static bool RestoreSingleProto(lua_State* L, Proto* target)
{
    auto it = HookedProtos.find(target);
    if (it == HookedProtos.end())
        return false;

    const ProtoHookBackup& backup = it->second;
    target->code = backup.code;
    target->sizecode = backup.sizecode;
    target->codeentry = backup.codeentry;
    target->execdata = backup.execdata;
    target->exectarget = backup.exectarget;
    target->execflags = backup.execflags;
    target->k = backup.k;
    target->sizek = backup.sizek;
    target->p = backup.p;
    target->sizep = backup.sizep;
    target->lineinfo = backup.lineinfo;
    target->sizelineinfo = backup.sizelineinfo;
    target->abslineinfo = backup.abslineinfo;
    target->linegaplog2 = backup.linegaplog2;
    target->maxstacksize = backup.maxstacksize;
    target->numparams = backup.numparams;
    target->is_vararg = backup.is_vararg;

    HookProtoRecords.erase(target);
    if (backup.HookRef != LUA_NOREF)
        lua_unref(L, backup.HookRef);
    if (backup.DispatcherRef != LUA_NOREF)
        lua_unref(L, backup.DispatcherRef);
    HookedProtos.erase(it);
    return true;
}

int hookproto(lua_State* L)
{
    luaL_checktype(L, 2, LUA_TFUNCTION);


    if (Proto* proxyProto = Debug::debug_proto_proxy_proto(L, 1))
    {
        Proto* direct = proxyProto;
        Proto* origin = ResolveProtoOrigin(direct);
        PatchSingleProto(L, origin, 2);
        if (direct != origin)
            PatchSingleProto(L, direct, 2);
        return 0;
    }

    luaL_checktype(L, 1, LUA_TFUNCTION);

    Closure* protoCl = to_closure(L, 1);
    if (!protoCl || protoCl->isC || !protoCl->l.p)
        luaL_argerror(L, 1, ("Lua proto expected"));

    Proto* direct = protoCl->l.p;
    Proto* origin = ResolveProtoOrigin(direct);
    PatchSingleProto(L, origin, 2);
    if (direct != origin)
        PatchSingleProto(L, direct, 2);
    return 0;
}

int isprotohooked(lua_State* L)
{
    Proto* proxyProto = Debug::debug_proto_proxy_proto(L, 1);
    if (proxyProto)
    {
        Proto* origin = ResolveProtoOrigin(proxyProto);
        const bool proxyHooked = (origin && HookedProtos.contains(origin)) || HookedProtos.contains(proxyProto);
        lua_pushboolean(L, proxyHooked ? 1 : 0);
        return 1;
    }

    luaL_checktype(L, 1, LUA_TFUNCTION);
    Closure* protoCl = to_closure(L, 1);
    Proto* origin = (protoCl && !protoCl->isC && protoCl->l.p) ? ResolveProtoOrigin(protoCl->l.p) : nullptr;
    const bool hooked = origin && HookedProtos.contains(origin);
    lua_pushboolean(L, hooked ? 1 : 0);
    return 1;
}

int restoreproto(lua_State* L)
{
    if (Proto* proxyProto = Debug::debug_proto_proxy_proto(L, 1))
    {
        Proto* direct = proxyProto;
        Proto* origin = ResolveProtoOrigin(direct);
        const bool restoredOrigin = RestoreSingleProto(L, origin);
        const bool restoredDirect = (direct != origin) ? RestoreSingleProto(L, direct) : false;
        if (!restoredOrigin && !restoredDirect)
            luaL_error(L, ("restoreproto: proto is not hooked"));
        return 0;
    }

    luaL_checktype(L, 1, LUA_TFUNCTION);
    Closure* protoCl = to_closure(L, 1);
    if (!protoCl || protoCl->isC || !protoCl->l.p)
        luaL_argerror(L, 1, ("Lua proto expected"));

    Proto* direct = protoCl->l.p;
    Proto* origin = ResolveProtoOrigin(direct);
    const bool restoredOrigin = RestoreSingleProto(L, origin);
    const bool restoredDirect = (direct != origin) ? RestoreSingleProto(L, direct) : false;
    if (!restoredOrigin && !restoredDirect)
        luaL_error(L, ("restoreproto: proto is not hooked"));
    return 0;
}

void register_lib(lua_State* L)
{
    funcnameinc = 0;






    lua_pushcclosurek(L, Closures::HookLuaDispatcher, LuaHookDispatcherName, 0, DispatchContinuation);
    lua_setglobal(L, LuaHookDispatcherName);

    Environment->make_global(L, "loadstring", Closures::loadstring, funcnameinc++);
    Environment->make_global(L, "hookfunction", Closures::hookfunction, funcnameinc++);
    Environment->make_global(L, "hookfunc", Closures::hookfunction, funcnameinc++);
    Environment->make_global(L, "replaceclosure", Closures::hookfunction, funcnameinc++);
    Environment->make_global(L, "newcclosure", Closures::newcclosure, funcnameinc++);
    Environment->make_global(L, "newlclosure", Closures::newlclosure, funcnameinc++);
    Environment->make_global(L, "isnewcclosure", Closures::isnewcclosure, funcnameinc++);
    Environment->make_global(L, "iscustomcclosure", Closures::isnewcclosure, funcnameinc++);
    Environment->make_global(L, "getwrappedoriginal", Closures::getwrappedoriginal, funcnameinc++);
    Environment->make_global(L, "restorefunction", Closures::restorefunction, funcnameinc++);
    Environment->make_global(L, "restorefunc", Closures::restorefunction, funcnameinc++);
    Environment->make_global(L, "isfunctionhooked", Closures::isfunctionhooked, funcnameinc++);
    Environment->make_global(L, "hookproto", Closures::hookproto, funcnameinc++);
    Environment->make_global(L, "restoreproto", Closures::restoreproto, funcnameinc++);
    Environment->make_global(L, "isprotohooked", Closures::isprotohooked, funcnameinc++);
    Environment->make_global(L, "clonefunction", Closures::clonefunction, funcnameinc++);
    Environment->make_global(L, "iscclosure", Closures::iscclosure, funcnameinc++);
    Environment->make_global(L, "islclosure", Closures::islclosure, funcnameinc++);
    Environment->make_global(L, "isourclosure", Closures::is_executor_closure, funcnameinc++);
    Environment->make_global(L, "checkclosure", Closures::is_executor_closure, funcnameinc++);
    Environment->make_global(L, "isexecutorclosure", Closures::is_executor_closure, funcnameinc++);
    Environment->make_global(L, "isexecutorfunction", Closures::is_executor_closure, funcnameinc++);
    Environment->make_global(L, "gettenv", Closures::gettenv, funcnameinc++);
    Environment->make_global(L, "compareclosures", Closures::compareclosures, funcnameinc++);
    Environment->make_global(L, "comparefunctions", Closures::compareclosures, funcnameinc++);
    Environment->make_global(L, "comparefunction", Closures::compareclosures, funcnameinc++);
    Environment->make_global(L, "hooksignal", Closures::hooksignal, funcnameinc++);
    Environment->make_global(L, "restoresignal", Closures::restoresignal, funcnameinc++);
    Environment->make_global(L, "issignalhooked", Closures::issignalhooked, funcnameinc++);
    Environment->make_global(L, "is_signal_hooked", Closures::issignalhooked, funcnameinc++);
    Environment->make_global(L, "setstackhidden", Closures::setstackhidden, funcnameinc++);
    Environment->make_global(L, "sethiddenstack", Closures::setstackhidden, funcnameinc++);
    Environment->make_global(L, "set_stack_hidden", Closures::setstackhidden, funcnameinc++);
    Environment->make_global(L, "ishiddenstack", Closures::ishiddenstack, funcnameinc++);
    Environment->make_global(L, "isstackhidden", Closures::ishiddenstack, funcnameinc++);
    Environment->make_global(L, "is_stack_hidden", Closures::ishiddenstack, funcnameinc++);
    Environment->make_global(L, "setname", Closures::setname, funcnameinc++);












    HardenedErrorFrames.clear();
    HardenErrorFrameLibs(L);





    lua_setframehiddenfilter(&FrameHiddenFilter);

    EnsureInvokeSecurityHook(L);







}
}
