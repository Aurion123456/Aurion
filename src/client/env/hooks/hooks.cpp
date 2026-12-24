#include "client/env/hooks/hooks.hpp"

#include "client/env/libs/closures/closures.hpp"
#include "client/env/libs/http/http.hpp"
#include "client/env/libs/misc/misc.hpp"
#include "client/env/libs/oth/oth.hpp"
#include "client/env/libs/reflection/reflection.hpp"
#include "client/env/libs/signals/signals.hpp"
#include "core/globals.hpp"

#include <lapi.h>
#include <ldebug.h>
#include <lgc.h>
#include <nlohmann/json.hpp>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <set>
#include <shared_mutex>
#include <string>
#include <string_view>
#include <unordered_set>
#include <vector>
#include <unordered_map>

lua_CFunction original_index = nullptr;
lua_CFunction original_newindex = nullptr;
lua_CFunction original_namecall = nullptr;
static lua_UserdataDirectNamecall original_direct_namecall = nullptr;
static const char g_NativeInstanceIndexKey = 0;

static const std::vector<const char*> blocked_func_names = {
    //   "Load", dude, it isnt malicious
    "OpenScreenshotsFolder",
    "OpenVideosFolder",
    "ListFilesInFolderAsync",
    "OpenFileInWebBrowser",
    "OpenFolder",
    "RevealFileInFolder",
    "SendInternalAsync",
    "SendAsync",
    "PromptJoinAsync",
    "AddCoreScriptLocal",
    "SaveScriptProfilingData",
    "GetRobuxBalance",
    "PerformPurchase",
    "PerformPurchaseV2",
    "PerformBulkPurchase",
    "PerformSubscriptionPurchase",
    "PerformSubscriptionPurchaseV2",
    "PerformCancelSubscription",
    "PromptPurchase",
    "PromptProductPurchase",
    "PromptGamePassPurchase",
    "PromptBundlePurchase",
    "PromptBulkPurchase",
    "PromptRobloxPurchase",
    "PromptThirdPartyPurchase",
    "PromptPremiumPurchase",
    "PromptSubscriptionPurchase",
    "PromptCancelSubscription",
    "PromptRobloxSubscriptionPurchase",
    "PromptVIPServerPurchase",
    "PromptNativePurchase",
    "PromptNativePurchaseWithContext",
    "PromptNativePurchaseWithLocalPlayer",
    "PromptNativePurchaseWithLocalPlayerWithPaymentSessionId",
    "PromptNativePurchaseWithPaymentSessionId",
    "PromptCollectiblesPurchase",
    "PrepareCollectiblesPurchase",
    "GetUserSubscriptionPaymentHistoryAsync",
    "GetUserSubscriptionDetailsInternalAsync",
    "GetUserSubscriptionStatusAsync",
    "PerformSubscriptionPurchaseV3Async",
    "PerformSubscriptionPurchaseWithRobuxAsync",
    "RedeemGamePassFreeTrial",
    "PerformCreatorStorePurchase",
    "ReportAbuse",
    "ReportAbuseV3",
    "ReportChatAbuse",
    "ReportAvatarAbuse",
    "AddToBlockList",
    "UpdatePlayerBlocked",
    "SetPermissions",
    "StartCall",
    "InvokeIrisInvite",
    "PickFilesAsync",
    "MagicLogin",
    "ExecuteScript",
    "LoadLocalAsset",
    "Load",
    "OpenWindow",
    "OpenWindowV2",
    "MutateWindow",
    "UploadPostAsync",
    "UploadCaptureAndPostMoment",
    "DeleteVideoCapture",
    "DeleteVideoCaptureAsync",
    "SaveVideoCaptureToExternalStorage",
    "SaveCaptureObjectToExternalStorage",
    "GetUserDataAsync",
    "SetUserDataAsync",
    "SendUniverseChatMessageAsync",
    "SendUniverseChatPresetAsync",
    "ReadAsync",
    "WriteAsync",
    "ListAsync",
    "SetRequestHandler",
    "TakeScreenshot",
    "ToggleRecording",
    "OpenBrowserWindow",
    "OpenNativeOverlay",
    "ExecuteJavaScript",
    "ReturnToJavaScript",
    "SendCommand",
    "EmitHybridEvent",
    "OpenWeChatAuthWindow",
    "BroadcastNotification",
    "OpenUrl",
    "DetectUrl",
    "RegisterLuaUrl",
    "StartLuaUrlDelivery",
    "StopLuaUrlDelivery",
    "SwitchToSettingsApp",
    "SupportsSwitchToSettingsApp",
    "GetLastLuaUrl",
    "GetAndClearLastPendingUrl",
    "IsUrlRegistered",
    "StartVideoCaptureAsync",
    "RequestInternal",
    "requestInternal",
    "RequestAsync",
    "GetAsync",
    "PostAsync",
    "GetAsyncFullUrl",
    "PostAsyncFullUrl",
    "RequestLimitedAsync",
    "HttpRequestAsync",
    "GetApiV1",
    "InvokeAsync",
    "RegisterOpenCloud",
    "CaptureScreenshot",
    "CreatePostAsync",
    "DeleteCapture",
    "DeleteCapturesAsync",
    "PromptAgeCheck",
    "GetCaptureFilePathAsync",
    "GetCaptureUploadDataAsync",
    "GetCaptureSizeAsync",
    "GetCaptureStorageSizeAsync",
    "RetrieveCaptures",
    "SaveCaptureToExternalStorage",
    "SaveCapturesToExternalStorageAsync",
    "SaveScreenshotCapture",
    "PromptSaveCapturesToGallery",
    "PromptShareCapture",
    "PostToFeedAsync",
    "Call",
    "GetLast",
    "GetMessageId",
    "GetProtocolMethodRequestMessageId",
    "GetProtocolMethodResponseMessageId",
    "MakeRequest",
    "Publish",
    "PublishProtocolMethodRequest",
    "PublishProtocolMethodResponse",
    "Subscribe",
    "SubscribeToProtocolMethodRequest",
    "SubscribeToProtocolMethodResponse",
    "GetCredentialsHeaders",
    "GetDeviceAccessToken",
    "GetDeviceIntegrityToken",
    "GetDeviceIntegrityTokenYield",
    "NoPromptApplyProfileConfiguration",
    "NoPromptCreateOutfit",
    "NoPromptDeleteOutfit",
    "NoPromptRenameOutfit",
    "NoPromptSaveAvatar",
    "NoPromptSaveAvatarThumbnailCustomization",
    "NoPromptSetFavorite",
    "NoPromptUpdateOutfit",
    "PerformCreateOutfitWithDescription",
    "PerformDeleteOutfit",
    "PerformRenameOutfit",
    "PerformSaveAvatarWithDescription",
    "PerformSetFavorite",
    "PerformUpdateOutfit",
    "PromptCreateOutfit",
    "PromptDeleteOutfit",
    "PromptRenameOutfit",
    "PromptSaveAvatar",
    "PromptSetFavorite",
    "PromptUpdateOutfit",
    "SetAllowInventoryReadAccess",
    "PromptAllowInventoryReadAccess",
    "SignalCreateOutfitFailed",
    "SignalCreateOutfitPermissionDenied",
    "SignalDeleteOutfitFailed",
    "SignalDeleteOutfitPermissionDenied",
    "SignalRenameOutfitFailed",
    "SignalRenameOutfitPermissionDenied",
    "SignalSaveAvatarPermissionDenied",
    "SignalSetFavoriteFailed",
    "SignalSetFavoritePermissionDenied",
    "SignalUpdateOutfitFailed",
    "SignalUpdateOutfitPermissionDenied",
    "GetLocalFileContents",
    "SetBaseUrl",
    "FetchAssetWithFormat",
    "RegisterUGCValidationFunction",
    "PerformManagedUpdate",
    "SetPurchasePromptIsShown",
    "DumpToFileAsync",
    "Run",
    //"OpenInBrowser_DONOTUSE", doesnt exit
    //    "TryInstallPlugin", this aint no studio
    // "PromptImportFile", doesnt exist
    //   "PromptImportFiles", doesnt exist
    // "UninstallPlugin", x2
};
static const std::unordered_set<std::string_view> blocked_funcs(blocked_func_names.begin(), blocked_func_names.end());

static const std::vector<const char*> blocked_service_names = {
    "BrowserService",      "ScriptContext",  "ScriptProfilerService", "MicroProfilerService", "TestService",
    "StudioService",       "AccountService", "MessageBusService",     "OpenCloudService",     "HttpRbxApiService",
    "AvatarEditorService", "CaptureService", "LinkingService",        "FileManagerService", // wheres PaymentsProtocol
    "TextChatService",
};
static const std::unordered_set<std::string_view> blocked_services(blocked_service_names.begin(),
                                                                   blocked_service_names.end());

namespace
{
constexpr int kBlockListSchemaVersion = 6;

std::shared_mutex g_blockListMutex;
std::set<std::string, std::less<>> g_disabled_funcs;
std::set<std::string, std::less<>> g_disabled_services;
BlockList::Status g_blockListStatus;

// Entries added for recent abuse vectors stay visible in Settings > Blocklist
// but start disabled, so scripts which need them keep working until blocked.
// The security-sensitive FileManager methods are blocked by default; only
// methods with no security-test contract remain opt-in.
const char* const kDefaultDisabledFuncNames[] = {
    "SendInternalAsync",
    "SendAsync",
    "PromptJoinAsync",
    "Run",
};
// Every service stays reachable through GetService; its dangerous methods are
// blocked individually (and scoped to the owning class) instead of blocking
// the whole service, which breaks scripts that need the service's safe APIs.
const char* const kDefaultDisabledServiceNames[] = {
    "BrowserService",      "ScriptContext",  "ScriptProfilerService", "MicroProfilerService", "TestService",
    "StudioService",       "AccountService", "MessageBusService",     "OpenCloudService",     "HttpRbxApiService",
    "AvatarEditorService", "CaptureService", "LinkingService",        "FileManagerService",   "TextChatService",
};

// Generic method names that used to collide with legitimate Instance APIs
// when blocking was name-only. Schema 6 scopes these per owning class in the
// hooks, so they can be safely enabled by default. Kept here to migrate old
// configs that auto-disabled them.
const char* const kGenericBlockedFuncNames[] = {
    "GetAsync", "PostAsync", "GetAsyncFullUrl", "PostAsyncFullUrl", "RequestAsync", "InvokeAsync",
    "Call",     "Publish",   "Subscribe",       "MakeRequest",      "Run",          "GetLast",
};

std::filesystem::path BlockListConfigPath()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "blocklist.json";
    return {};
}

void SaveBlockListConfigLocked()
{
    const auto path = BlockListConfigPath();
    if (path.empty())
        return;
    try
    {
        nlohmann::json root;
        root["schema"] = kBlockListSchemaVersion;
        root["disabled_functions"] = nlohmann::json::array();
        for (const auto& name : g_disabled_funcs)
            root["disabled_functions"].push_back(name);
        root["disabled_services"] = nlohmann::json::array();
        for (const auto& name : g_disabled_services)
            root["disabled_services"].push_back(name);

        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        if (out)
            out << root.dump(2);
    }
    catch (...)
    {
    }
}

void LoadBlockListConfig()
{
    std::unique_lock<std::shared_mutex> lock(g_blockListMutex);
    g_disabled_funcs.clear();
    g_disabled_services.clear();

    BlockList::Status status;
    status.schemaVersion = kBlockListSchemaVersion;
    int loaded_schema = 0;
    bool had_config = false;
    const auto path = BlockListConfigPath();
    if (!path.empty())
    {
        try
        {
            std::ifstream in(path, std::ios::binary);
            if (in)
            {
                had_config = true;
                nlohmann::json root;
                try
                {
                    root = nlohmann::json::parse(in);
                }
                catch (...)
                {
                    status.hadInvalid = true;
                    status.note = "invalid JSON; defaults applied";
                    root = nlohmann::json();
                }

                if (!root.is_null())
                {
                    if (!root.is_object())
                    {
                        status.hadInvalid = true;
                        status.note = "root is not an object; defaults applied";
                    }
                    else
                    {
                        loaded_schema = root.value("schema", 0);
                        if (loaded_schema < 0 || loaded_schema > kBlockListSchemaVersion)
                        {
                            status.incompatible = true;
                            status.hadInvalid = true;
                            status.schemaVersion = loaded_schema;
                            status.note = "unsupported schema " + std::to_string(loaded_schema) + " (supported " +
                                          std::to_string(kBlockListSchemaVersion) + "); file left untouched";
                        }
                        else
                        {
                            const auto load =
                                [&](const nlohmann::json& value, std::set<std::string, std::less<>>& target)
                            {
                                if (!value.is_array())
                                {
                                    status.hadInvalid = true;
                                    return;
                                }
                                for (const auto& item : value)
                                {
                                    if (item.is_string())
                                    {
                                        const std::string name = item.get<std::string>();
                                        if (!name.empty() && name.size() <= 128)
                                            target.insert(name);
                                        else
                                            status.hadInvalid = true;
                                    }
                                    else
                                    {
                                        status.hadInvalid = true;
                                    }
                                }
                            };
                            if (root.contains("disabled_functions"))
                                load(root["disabled_functions"], g_disabled_funcs);
                            if (root.contains("disabled_services"))
                                load(root["disabled_services"], g_disabled_services);
                        }
                    }
                }
            }
        }
        catch (...)
        {
            status.hadInvalid = true;
            status.note = "failed to read config; defaults applied";
        }
    }

    if (!status.incompatible)
    {
        if (loaded_schema < 6)
        {
            // Schema 6 stops default-disabling generic function names and opens
            // every service: blocking is scoped per owning class in the hooks,
            // so DataStore:GetAsync / HttpService:RequestAsync keep working while
            // HttpRbxApiService:GetAsync and MessageBusService:Call stay blocked.
            for (const char* name : kGenericBlockedFuncNames)
                g_disabled_funcs.erase(name);
            for (const char* name : {"ListFilesInFolderAsync", "OpenFileInWebBrowser", "OpenFolder",
                                     "RevealFileInFolder"})
                g_disabled_funcs.erase(name);
            for (const char* name : kDefaultDisabledFuncNames)
                g_disabled_funcs.insert(name);
            for (const char* name : kDefaultDisabledServiceNames)
                g_disabled_services.insert(name);
        }

        // Drop names that are not in the current blocklist (e.g. from an older
        // client build) and surface them as conflicts instead of silently keeping
        // dead toggles around.
        for (auto it = g_disabled_funcs.begin(); it != g_disabled_funcs.end();)
        {
            if (blocked_funcs.find(*it) == blocked_funcs.end())
            {
                status.unknownFunctions.push_back(*it);
                it = g_disabled_funcs.erase(it);
            }
            else
            {
                ++it;
            }
        }
        for (auto it = g_disabled_services.begin(); it != g_disabled_services.end();)
        {
            if (blocked_services.find(*it) == blocked_services.end())
            {
                status.unknownServices.push_back(*it);
                it = g_disabled_services.erase(it);
            }
            else
            {
                ++it;
            }
        }

        const bool migrated = had_config && loaded_schema < kBlockListSchemaVersion;
        if (migrated || status.hadInvalid || !status.unknownFunctions.empty() || !status.unknownServices.empty())
        {
            status.migrated = migrated;
            status.schemaVersion = kBlockListSchemaVersion;
            SaveBlockListConfigLocked();

            std::string note;
            if (migrated)
                note = "migrated from schema " + std::to_string(loaded_schema) + " to " +
                       std::to_string(kBlockListSchemaVersion);
            if (status.hadInvalid)
                note += (note.empty() ? "" : "; ") + std::string("invalid entries repaired");
            if (!status.unknownFunctions.empty() || !status.unknownServices.empty())
            {
                const size_t unknownCount = status.unknownFunctions.size() + status.unknownServices.size();
                note += (note.empty() ? "" : "; ") + std::string("removed ") + std::to_string(unknownCount) +
                        " unknown entr" + (unknownCount == 1 ? "y" : "ies");
                std::string names;
                size_t shown = 0;
                const auto appendName = [&](const std::string& name)
                {
                    if (shown >= 4)
                        return;
                    if (!names.empty())
                        names += ", ";
                    names += name;
                    ++shown;
                };
                for (const auto& name : status.unknownFunctions)
                    appendName(name);
                for (const auto& name : status.unknownServices)
                    appendName(name);
                if (!names.empty())
                {
                    if (unknownCount > shown)
                        names += ", +" + std::to_string(unknownCount - shown) + " more";
                    note += " (" + names + ")";
                }
            }
            status.note = note;
        }
        else if (status.note.empty())
        {
            status.note = "schema " + std::to_string(kBlockListSchemaVersion) + " ok";
        }
    }

    g_blockListStatus = status;
}

bool IsBlockedFunction(std::string_view name)
{
    if (blocked_funcs.find(name) == blocked_funcs.end())
        return false;
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_disabled_funcs.find(name) == g_disabled_funcs.end();
}

bool IsBlockedService(std::string_view name)
{
    if (blocked_services.find(name) == blocked_services.end())
        return false;
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_disabled_services.find(name) == g_disabled_services.end();
}
} // namespace

namespace BlockList
{
const std::vector<const char*>& Functions()
{
    return blocked_func_names;
}

const std::vector<const char*>& Services()
{
    return blocked_service_names;
}

bool IsFunctionBlocked(std::string_view name)
{
    return IsBlockedFunction(name);
}

bool IsServiceBlocked(std::string_view name)
{
    return IsBlockedService(name);
}

void SetFunctionBlocked(std::string_view name, bool blocked)
{
    if (blocked_funcs.find(name) == blocked_funcs.end())
        return;
    std::unique_lock<std::shared_mutex> lock(g_blockListMutex);
    const std::string key(name);
    const bool changed = blocked ? g_disabled_funcs.erase(key) > 0 : g_disabled_funcs.insert(key).second;
    if (changed)
        SaveBlockListConfigLocked();
}

void SetServiceBlocked(std::string_view name, bool blocked)
{
    if (blocked_services.find(name) == blocked_services.end())
        return;
    std::unique_lock<std::shared_mutex> lock(g_blockListMutex);
    const std::string key(name);
    const bool changed = blocked ? g_disabled_services.erase(key) > 0 : g_disabled_services.insert(key).second;
    if (changed)
        SaveBlockListConfigLocked();
}

Status GetStatus()
{
    std::shared_lock<std::shared_mutex> lock(g_blockListMutex);
    return g_blockListStatus;
}
} // namespace BlockList

static inline std::string_view sanitize_key_view(const char* str, size_t len, std::string& scratch)
{
    if (!str || len == 0)
        return {};
    // The engine resolves member/service names as C strings: bytes after an
    // embedded NUL are ignored. Match that view instead of stripping NULs,
    // otherwise "TestService\0junk" becomes "TestServicejunk" and misses the
    // blocklist.
    size_t effectiveLen = 0;
    while (effectiveLen < len && str[effectiveLen] != '\0')
        ++effectiveLen;
    if (effectiveLen == 0)
        return {};
    if (!std::memchr(str, '\1', effectiveLen))
        return std::string_view(str, effectiveLen);

    scratch.clear();
    scratch.reserve(effectiveLen);
    for (size_t i = 0; i < effectiveLen; i++)
    {
        if (str[i] != '\1')
            scratch += str[i];
    }
    return scratch;
}

static inline bool has_hooked_c_closure()
{
    return Closures::HookedCClosureCount.load(std::memory_order_acquire) > 0;
}

// ExecutorClosures membership is read on every hooked Instance access from
// inside the CallInfo scan. Taking the shared_mutex there serialized every
// property read on the game thread against hook/newcclosure mutations; cache
// each closure's answer per thread and invalidate only when the set changes.
static bool is_executor_closure_cached(Closure* cl)
{
    struct Entry
    {
        Closure* closure = nullptr;
        uint64_t epoch = 0;
        bool member = false;
    };
    thread_local Entry cache[8];
    thread_local unsigned next = 0;
    const uint64_t epoch = Shared::ExecutorClosuresEpoch.load(std::memory_order_acquire);
    for (const Entry& e : cache)
    {
        if (e.epoch == epoch && e.closure == cl)
            return e.member;
    }
    bool member = false;
    {
        std::shared_lock<std::shared_mutex> lk(Shared::ExecutorClosuresMutex);
        member = Shared::ExecutorClosures.contains(cl);
    }
    cache[next++ & 7u] = {cl, epoch, member};
    return member;
}

static bool is_executor_state(lua_State* L)
{
    if (!L || !L->userdata)
        return false;

    if (Oth::g_trampolineGameThread.load(std::memory_order_acquire) > 0)
        return false;

    auto* data = static_cast<RobloxExtraSpace*>(L->userdata);

    if (!data->Script.expired())
    {
        // Our exploit thread carries an injected inert LocalScript context
        // (InstallExploitScriptContext) so engine callback-property setters
        // accept instances it creates. That weak_ptr shares the context
        // instance's control block - recognize it and fall through instead
        // of classifying the thread as game state. Real game scripts have a
        // different control block and still return false here.
        const uintptr_t scriptControlBlock = reinterpret_cast<const uintptr_t*>(&data->Script)[1];
        if (scriptControlBlock != Shared::ExploitScriptContextControlBlock)
            return false;
    }

    if (Oth::g_inTrampoline.load(std::memory_order_acquire) && data->Capabilities != ::MaxCapabilities)
        return false;

    if (data->Capabilities == ::MaxCapabilities)
        return true;

    if (Shared::ExploitThread && L == Shared::ExploitThread)
        return true;
    if (Shared::RobloxState && L->global != Shared::RobloxState->global)
        return false;
    if (L->ci && L->base_ci)
    {
        for (CallInfo* ci = L->ci; ci > L->base_ci; --ci)
        {
            if (!ci->func || !ttisfunction(ci->func))
                continue;
            Closure* cl = clvalue(ci->func);
            if (!cl->isC)
            {
                if (cl->l.p && cl->l.p->userdata == &::MaxCapabilities)
                    return true;
            }
            else if (is_executor_closure_cached(cl))
            {
                return true;
            }
        }
    }

    return false;
}

static int BindToRenderStep_Wrapper(lua_State* L)
{
    Signals::RecordRenderStepBinding(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static int UnbindFromRenderStep_Wrapper(lua_State* L)
{
    Signals::ForgetRenderStepBindingByArg(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    return lua_gettop(L);
}

static bool IsHiddenExecutorService(std::string_view name)
{
    return name == "VirtualInputManager" || name == "VirtualUser";
}

enum class InstanceAccessKind
{
    None,
    ServiceGet,
    ServiceFind,
    Lookup,
    Enumeration,
};

static InstanceAccessKind ClassifyInstanceAccess(std::string_view key)
{
    if (key.empty() || key.size() > 31)
        return InstanceAccessKind::None;
    char lower[32];
    for (size_t i = 0; i < key.size(); ++i)
    {
        const char c = key[i];
        lower[i] = (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c;
    }
    const std::string_view name(lower, key.size());
    if (name == "getservice" || name == "service")
        return InstanceAccessKind::ServiceGet;
    if (name == "findservice")
        return InstanceAccessKind::ServiceFind;
    if (name == "findfirstchild" || name == "findfirstchildofclass" || name == "findfirstchildwhichisa" ||
        name == "findfirstdescendant" || name == "findfirstdescendantofclass" ||
        name == "findfirstdescendantwhichisa" || name == "findfirstancestor" ||
        name == "findfirstancestorofclass" || name == "findfirstancestorwhichisa" || name == "waitforchild" ||
        name == "waitforchildwhichisa")
        return InstanceAccessKind::Lookup;
    if (name == "getchildren" || name == "children" || name == "getdescendants" || name == "querydescendants")
        return InstanceAccessKind::Enumeration;
    return InstanceAccessKind::None;
}

static bool ExtractTargetNameArg(lua_State* L, std::string_view& out, std::string& scratch)
{
    out = {};
    const int top = lua_gettop(L);
    int idx = 0;
    if (top >= 2 && lua_isstring(L, 2))
        idx = 2;
    else if (top >= 1 && lua_isstring(L, 1))
        idx = 1;
    if (!idx)
        return false;
    size_t len = 0;
    const char* str = lua_tolstring(L, idx, &len);
    if (!str)
        return false;
    out = sanitize_key_view(str, len, scratch);
    return true;
}

struct ExecutorMethodBinding
{
    lua_CFunction function;
    const char* registryKey;
    const char* debugName;
};

static const std::unordered_map<std::string_view, ExecutorMethodBinding> kExecutorMethods = {
    {"HttpGet", {module::core::environment::c_http::http_get, "__syslib_net_httpget", "HttpGet"}},
    {"HttpGetAsync", {module::core::environment::c_http::http_get, "__syslib_net_httpgetasync", "HttpGetAsync"}},
    {"HttpPost", {module::core::environment::c_http::http_post, "__syslib_net_httppost", "HttpPost"}},
    {"HttpPostAsync", {module::core::environment::c_http::http_post, "__syslib_net_httppostasync", "HttpPostAsync"}},
    {"GetObjects", {Miscellaneous::GetObjects, "__syslib_inst_getobjects", "GetObjects"}},
    {"GetObjectsAsync", {Miscellaneous::GetObjects, "__syslib_inst_getobjectsasync", "GetObjectsAsync"}},
};

static bool push_executor_method(lua_State* L, std::string_view key)
{
    // STEALTH: Use generic Windows-looking registry key naming
    // Anti-cheat scans registry for executor-specific patterns like "module.instance_method.X"
    const auto found = kExecutorMethods.find(key);
    if (found == kExecutorMethods.end())
        return false;
    lua_CFunction function = found->second.function;
    const char* registryKey = found->second.registryKey;
    const char* debugName = found->second.debugName;

    lua_rawgetfield(L, LUA_REGISTRYINDEX, registryKey);
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        lua_Continuation cont = nullptr;
        if (function == module::core::environment::c_http::http_get)
            cont = module::core::environment::c_http::http_get_cont;
        else if (function == module::core::environment::c_http::http_post)
            cont = module::core::environment::c_http::http_post_cont;
        lua_pushcclosurek(L, function, debugName, 0, cont);
        lua_pushvalue(L, -1);
        lua_rawsetfield(L, LUA_REGISTRYINDEX, registryKey);
    }
    return true;
}

static bool SafeReadPtr(uintptr_t addr, uintptr_t& out);

// The TLS identity slot can be null on freshly spawned threads; fall back to
// the last valid block (atomically cached) instead of silently leaving low
// capabilities in place, like setthreadidentity's cache in misc.cpp does.
static uintptr_t ResolveIdentityStruct()
{
    if (!Offsets::RobloxThread::IdentityPtr)
        return 0;
    static std::atomic<uintptr_t> cachedRaw{0};
    uintptr_t raw = *reinterpret_cast<uintptr_t*>(Offsets::RobloxThread::IdentityPtr);
    if (!raw)
        raw = cachedRaw.load(std::memory_order_acquire);
    if (!raw)
        return 0;
    cachedRaw.store(raw, std::memory_order_release);
    // The raw TLS block maps to the same identity struct for the lifetime
    // of the thread; skip the GetTlsPointer call on repeated accesses.
    thread_local uintptr_t lastRaw = 0;
    thread_local uintptr_t lastPtr = 0;
    if (raw == lastRaw && lastPtr)
        return lastPtr;
    const uintptr_t ptr = Roblox::GetIdentityStruct(raw);
    lastRaw = raw;
    lastPtr = ptr;
    return ptr;
}

// One VirtualQuery covering both the identity word and the caps word
// (same identity struct): the scoped TLS guard below runs on hooked
// Instance accesses from executor threads, and two queries per access
// were pure syscall overhead.
static bool SafeReadIdentityPair(uintptr_t addr, uintptr_t& id, uintptr_t& caps)
{
    if (!addr || addr < 0x10000)
        return false;
    const uintptr_t capsAddr = addr + Offsets::Capabilities::Capabilities;
    // Hooked metamethods read the identity pair on every Instance access.
    // Cache the validated region per thread so a hot loop does two plain
    // loads instead of a VirtualQuery syscall per access; SEH catches a
    // region that was unmapped underneath us and drops the cache.
    thread_local uintptr_t cachedAddr = 0;
    thread_local uintptr_t cachedCapsAddr = 0;
    thread_local uintptr_t cachedRegionEnd = 0;
    const bool cacheHit = cachedAddr == addr && cachedCapsAddr == capsAddr &&
                          capsAddr >= addr && capsAddr + sizeof(uintptr_t) <= cachedRegionEnd;
    if (!cacheHit)
    {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
            return false;
        const uintptr_t regStart = reinterpret_cast<uintptr_t>(mbi.BaseAddress);
        const uintptr_t regEnd = regStart + mbi.RegionSize;
        if ((mbi.State & MEM_COMMIT) == 0 || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
            return false;
        if (capsAddr < addr || capsAddr + sizeof(uintptr_t) > regEnd)
            return SafeReadPtr(addr, id) && SafeReadPtr(capsAddr, caps);
        cachedAddr = addr;
        cachedCapsAddr = capsAddr;
        cachedRegionEnd = regEnd;
    }
    __try
    {
        id = *reinterpret_cast<const uintptr_t*>(addr);
        caps = *reinterpret_cast<const uintptr_t*>(capsAddr);
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        cachedAddr = 0;
        cachedCapsAddr = 0;
        cachedRegionEnd = 0;
        return false;
    }
}

// Maximum capability word for identity 8. CoreGui/RobloxGui resolution also
// reads bit 25; MaxCapabilities already carries every bit, but OR it
// explicitly so a future narrowing of Max cannot silently drop CoreGui.
static constexpr uint64_t kCoreGuiCapabilityBit = 0x02000000ULL;

// One writer for the engine's per-thread identity struct. A nonzero resolver
// at +0x30 recomputes capabilities on the next engine check and can replace
// the word written here, so the raise clears it; caps become authoritative.
static bool WriteExecutorIdentityPair(uintptr_t identityPtr, uint64_t identity, uint64_t caps)
{
    if (!identityPtr)
        return false;
    __try
    {
        *reinterpret_cast<uint64_t*>(identityPtr) = identity;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = caps;
        *reinterpret_cast<uint64_t*>(identityPtr + Offsets::RobloxThread::IdentityStructCapabilityResolver) = 0;
        return true;
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

struct TlsGuardFrameState
{
    uintptr_t ptr = 0;
    uint64_t id = 0;
    uint64_t caps = 0;
    uint64_t seq = 0;
};
static thread_local TlsGuardFrameState g_tlsGuardStack[32];
static thread_local int g_tlsGuardDepth = 0;
static thread_local uint64_t g_tlsGuardSeqCounter = 0;

void ResetStaleTlsGuards()
{
    // Guards are sticky now: a skipped destructor (longjmp across the guard)
    // leaves the executor pair in place instead of a lower one, so only the
    // bookkeeping needs clearing at the frame boundary.
    g_tlsGuardDepth = 0;
}

struct ScopedExecutorTlsCapabilities
{
    uintptr_t identityPtr = 0;
    uint64_t oldTlsId = 0;
    uint64_t oldTlsCaps = 0;
    uint64_t activeTlsId = 0;
    uint64_t activeTlsCaps = 0;
    bool raised = false;
    bool frameRecorded = false;
    uint64_t frameSeq = 0;

    explicit ScopedExecutorTlsCapabilities(lua_State* state) : L(state)
    {
        if (!L)
            return;
        // Inside a fired game handler we deliberately lowered the game's TLS
        // identity; don't re-raise it until the handler returns/yields out.
        if (Shared::SignalFireDepth > 0 || !L->userdata)
            return;

        auto* data = static_cast<RobloxExtraSpace*>(L->userdata);
        if (data->Capabilities != ::MaxCapabilities)
            return;

        identityPtr = ResolveIdentityStruct();
        if (!identityPtr)
            return;

        uintptr_t probeId = 0, probeCaps = 0;
        if (!SafeReadIdentityPair(identityPtr, probeId, probeCaps))
            return;

        oldTlsId = static_cast<uint64_t>(probeId);
        oldTlsCaps = static_cast<uint64_t>(probeCaps);
        const uint64_t targetId = static_cast<uint64_t>(data->Identity);
        const uint64_t targetCaps = static_cast<uint64_t>(data->Capabilities) | kCoreGuiCapabilityBit;
        activeTlsId = oldTlsId;
        activeTlsCaps = oldTlsCaps;
        if (oldTlsId != targetId || oldTlsCaps != targetCaps)
        {
            if (WriteExecutorIdentityPair(identityPtr, targetId, targetCaps))
            {
                activeTlsId = targetId;
                activeTlsCaps = targetCaps;
                raised = true;
                if (g_tlsGuardDepth < 32)
                {
                    frameSeq = ++g_tlsGuardSeqCounter;
                    g_tlsGuardStack[g_tlsGuardDepth++] = {identityPtr, oldTlsId, oldTlsCaps, frameSeq};
                    frameRecorded = true;
                }
            }
        }
    }

    ~ScopedExecutorTlsCapabilities()
    {
        // Sticky raise: the thread stays at executor identity for the rest of
        // this engine time slice. Restoring the pre-hook pair here reopened a
        // low-identity window between hooks where engine capability checks
        // (Instance resolution, C API calls) failed on resumed threads.
        // stepHook restores the game pair at the end of the drain instead.
        const bool onStack =
            frameRecorded && g_tlsGuardDepth > 0 && g_tlsGuardStack[g_tlsGuardDepth - 1].seq == frameSeq;
        if (onStack)
            --g_tlsGuardDepth;
        (void)raised;
    }
    lua_State* L = nullptr;
};

static bool SafeReadPtr(uintptr_t addr, uintptr_t& out)
{
    if (!addr || addr < 0x10000)
        return false;
    MEMORY_BASIC_INFORMATION mbi{};
    if (VirtualQuery(reinterpret_cast<const void*>(addr), &mbi, sizeof(mbi)) != sizeof(mbi))
        return false;
    if ((mbi.State & MEM_COMMIT) == 0 || (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) != 0)
        return false;
    out = *reinterpret_cast<const uintptr_t*>(addr);
    return true;
}

static uintptr_t InstancePtrFromValue(lua_State* L, int idx)
{
    if (!L || lua_type(L, idx) != LUA_TUSERDATA)
        return 0;
    const void* ud = lua_touserdata(L, idx);
    if (!ud)
        return 0;
    return *static_cast<const uintptr_t*>(ud);
}

static bool ReadBlockClassNameString(uintptr_t stringObject, char* out, size_t outSize)
{
    if (!stringObject || !out || outSize < 2)
        return false;
    uintptr_t length = 0;
    uintptr_t capacity = 0;
    if (!SafeReadPtr(stringObject + 0x10, length) || !SafeReadPtr(stringObject + 0x18, capacity))
        return false;
    if (length == 0 || length >= outSize || length > 0x400 || capacity < length)
        return false;

    uintptr_t data = stringObject;
    if (capacity >= 16 && (!SafeReadPtr(stringObject, data) || !data))
        return false;

    __try
    {
        std::memcpy(out, reinterpret_cast<const void*>(data), static_cast<size_t>(length));
        out[length] = '\0';
        return out[0] != '\0';
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        return false;
    }
}

static bool ReadBlockInstanceClassName(lua_State* L, int index, std::string& className)
{
    const uintptr_t instance = InstancePtrFromValue(L, index);
    if (!instance)
        return false;

    uintptr_t classDescriptor = 0;
    if (!SafeReadPtr(instance + Offsets::Instance::ClassDescriptor, classDescriptor) || !classDescriptor)
        return false;

    uintptr_t namePtr = 0;
    SafeReadPtr(classDescriptor + Offsets::Instance::ClassName, namePtr);

    char buffer[128] = {};
    if (!ReadBlockClassNameString(namePtr, buffer, sizeof(buffer)) &&
        !ReadBlockClassNameString(classDescriptor + Offsets::Instance::ClassName, buffer, sizeof(buffer)))
        return false;

    className.assign(buffer);
    return true;
}

struct ScopedBlockedMethod
{
    std::string_view method;
    const char* const* owners;
    size_t ownerCount;
};

static const char* const kHttpRbxApiOwners[] = {"HttpRbxApiService"};
static const char* const kOpenCloudOwners[] = {"OpenCloudService"};
static const char* const kMessageBusOwners[] = {"MessageBusService"};
static const char* const kVirtualFileSystemOwners[] = {"VirtualFileSystem"};
static const char* const kDataModelOwners[] = {"DataModel"};
static const char* const kWebViewOwners[] = {"WebViewService"};
static const char* const kLogServiceOwners[] = {"LogService"};
static const char* const kBrowserOrGuiOwners[] = {"BrowserService", "GuiService"};
static const char* const kFileManagerOwners[] = {"FileManagerService"};
static const char* const kHttpServiceOwners[] = {"HttpService"};
static const char* const kInsertServiceOwners[] = {"InsertService"};
static const char* const kContentProviderOwners[] = {"ContentProvider"};
static const char* const kPlayersOwners[] = {"Players"};
static const char* const kPlayerOwners[] = {"Player"};
static const char* const kFilePickerOwners[] = {"FilePickerService"};
static const char* const kPermissionsOwners[] = {"PermissionsService"};
static const char* const kFriendsCallingOwners[] = {"FriendsCallingService"};
static const char* const kSocialOwners[] = {"SocialService"};
static const char* const kCreatorStoreOwners[] = {"CreatorStoreService"};
static const char* const kPlatformCloudStorageOwners[] = {"PlatformCloudStorageService"};
static const char* const kTextChatOwners[] = {"TextChatService"};
static const char* const kAccountOwners[] = {"AccountService"};

static const ScopedBlockedMethod kScopedBlockedMethods[] = {
    {"GetAsync", kHttpRbxApiOwners, 1},
    {"PostAsync", kHttpRbxApiOwners, 1},
    {"GetAsyncFullUrl", kHttpRbxApiOwners, 1},
    {"PostAsyncFullUrl", kHttpRbxApiOwners, 1},
    {"RequestAsync", kHttpRbxApiOwners, 1},
    {"RequestLimitedAsync", kHttpRbxApiOwners, 1},
    {"HttpRequestAsync", kOpenCloudOwners, 1},
    {"InvokeAsync", kOpenCloudOwners, 1},
    {"GetApiV1", kOpenCloudOwners, 1},
    {"Call", kMessageBusOwners, 1},
    {"Publish", kMessageBusOwners, 1},
    {"Subscribe", kMessageBusOwners, 1},
    {"MakeRequest", kMessageBusOwners, 1},
    {"GetLast", kMessageBusOwners, 1},
    {"SetRequestHandler", kMessageBusOwners, 1},
    {"PublishProtocolMethodRequest", kMessageBusOwners, 1},
    {"PublishProtocolMethodResponse", kMessageBusOwners, 1},
    {"SubscribeToProtocolMethodRequest", kMessageBusOwners, 1},
    {"SubscribeToProtocolMethodResponse", kMessageBusOwners, 1},
    {"GetMessageId", kMessageBusOwners, 1},
    {"GetProtocolMethodRequestMessageId", kMessageBusOwners, 1},
    {"GetProtocolMethodResponseMessageId", kMessageBusOwners, 1},
    {"ReadAsync", kVirtualFileSystemOwners, 1},
    {"WriteAsync", kVirtualFileSystemOwners, 1},
    {"ListAsync", kVirtualFileSystemOwners, 1},
    {"Load", kDataModelOwners, 1},
    {"OpenScreenshotsFolder", kDataModelOwners, 1},
    {"OpenVideosFolder", kDataModelOwners, 1},
    {"OpenWindow", kWebViewOwners, 1},
    {"OpenWindowV2", kWebViewOwners, 1},
    {"MutateWindow", kWebViewOwners, 1},
    {"ExecuteScript", kLogServiceOwners, 1},
    {"OpenBrowserWindow", kBrowserOrGuiOwners, 2},
    {"OpenNativeOverlay", kBrowserOrGuiOwners, 2},
    {"OpenFolder", kFileManagerOwners, 1},
    {"OpenFileInWebBrowser", kFileManagerOwners, 1},
    {"RevealFileInFolder", kFileManagerOwners, 1},
    {"ListFilesInFolderAsync", kFileManagerOwners, 1},
    {"RequestInternal", kHttpServiceOwners, 1},
    {"LoadLocalAsset", kInsertServiceOwners, 1},
    {"GetLocalFileContents", kInsertServiceOwners, 1},
    {"SetBaseUrl", kContentProviderOwners, 1},
    {"ReportAbuse", kPlayersOwners, 1},
    {"ReportAbuseV3", kPlayersOwners, 1},
    {"ReportChatAbuse", kPlayersOwners, 1},
    {"ReportAvatarAbuse", kPlayersOwners, 1},
    {"AddToBlockList", kPlayerOwners, 1},
    {"UpdatePlayerBlocked", kPlayerOwners, 1},
    {"PickFilesAsync", kFilePickerOwners, 1},
    {"SetPermissions", kPermissionsOwners, 1},
    {"StartCall", kFriendsCallingOwners, 1},
    {"InvokeIrisInvite", kSocialOwners, 1},
    {"PerformCreatorStorePurchase", kCreatorStoreOwners, 1},
    {"GetUserDataAsync", kPlatformCloudStorageOwners, 1},
    {"SetUserDataAsync", kPlatformCloudStorageOwners, 1},
    {"SendUniverseChatMessageAsync", kTextChatOwners, 1},
    {"SendUniverseChatPresetAsync", kTextChatOwners, 1},
    {"MagicLogin", kAccountOwners, 1},
};

static bool IsBlockedFunctionForInstance(lua_State* L, int instanceIndex, std::string_view key)
{
    std::string_view canonical = key;
    std::string capitalized;
    if (blocked_funcs.find(canonical) == blocked_funcs.end())
    {
        if (!key.empty() && key[0] >= 'a' && key[0] <= 'z')
        {
            capitalized.assign(key);
            capitalized[0] = static_cast<char>(capitalized[0] - ('a' - 'A'));
            if (blocked_funcs.find(capitalized) != blocked_funcs.end())
                canonical = capitalized;
        }
        if (blocked_funcs.find(canonical) == blocked_funcs.end())
            return false;
    }

    if (!BlockList::IsFunctionBlocked(canonical))
        return false;

    for (const auto& scoped : kScopedBlockedMethods)
    {
        if (scoped.method != canonical)
            continue;
        std::string className;
        if (!ReadBlockInstanceClassName(L, instanceIndex, className))
            return true;
        for (size_t i = 0; i < scoped.ownerCount; ++i)
        {
            if (className == scoped.owners[i])
                return true;
        }
        return false;
    }
    return true;
}

static bool IsHiddenGuiOrDescendantPtr(uintptr_t instance, uintptr_t hidden)
{
    if (!instance || !hidden)
        return false;
    uintptr_t cur = instance;
    for (int depth = 0; cur && depth < 64; ++depth)
    {
        if (cur == hidden)
            return true;
        uintptr_t parent = 0;
        if (!SafeReadPtr(cur + Offsets::Instance::Parent, parent))
            break;
        cur = parent;
    }
    return false;
}

static bool IsHiddenGuiOrDescendant(lua_State* L, int idx)
{
    const uintptr_t hidden = Shared::HiddenGuiPtr.load(std::memory_order_acquire);
    if (!hidden)
        return false;
    return IsHiddenGuiOrDescendantPtr(InstancePtrFromValue(L, idx), hidden);
}

static bool IsDeniedInstanceValue(lua_State* L, int idx, bool executorState)
{
    if (!lua_isuserdata(L, idx))
        return false;
    if (executorState)
    {
        std::string className;
        return ReadBlockInstanceClassName(L, idx, className) && IsBlockedService(className);
    }
    if (Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && IsHiddenGuiOrDescendant(L, idx))
        return true;
    std::string className;
    return ReadBlockInstanceClassName(L, idx, className) && IsHiddenExecutorService(className);
}

static void FilterInstanceTableInPlace(lua_State* L, int tblIdx, bool executorState)
{
    tblIdx = lua_absindex(L, tblIdx);
    const int n = static_cast<int>(lua_objlen(L, tblIdx));
    lua_createtable(L, n, 0);
    const int outIdx = lua_gettop(L);
    int outPos = 0;
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(L, tblIdx, i);
        if (!IsDeniedInstanceValue(L, -1, executorState))
            lua_rawseti(L, outIdx, ++outPos);
        else
            lua_pop(L, 1);
    }
    lua_replace(L, tblIdx);
}

static int InstanceAccessWrapperCont(lua_State* L, int status);
static int InstanceAccessWrapperCall(lua_State* L)
{
    const auto kind = static_cast<InstanceAccessKind>(lua_tointeger(L, lua_upvalueindex(2)));
    const bool executorState = is_executor_state(L);
    if (kind == InstanceAccessKind::ServiceGet || kind == InstanceAccessKind::ServiceFind ||
        kind == InstanceAccessKind::Lookup)
    {
        std::string scratch;
        std::string_view targetName;
        if (ExtractTargetNameArg(L, targetName, scratch))
        {
            if (kind == InstanceAccessKind::Lookup)
            {
                if (executorState && IsBlockedService(targetName))
                {
                    luaL_error(L, "attempt to access blocked service '%.*s'", static_cast<int>(targetName.size()),
                               targetName.data());
                    return 0;
                }
            }
            else
            {
                if (IsBlockedService(targetName))
                {
                    luaL_error(L, "attempt to access blocked service '%.*s'", static_cast<int>(targetName.size()),
                               targetName.data());
                    return 0;
                }
                if (!executorState && IsHiddenExecutorService(targetName))
                {
                    if (kind == InstanceAccessKind::ServiceFind)
                    {
                        lua_pushnil(L);
                        return 1;
                    }
                    luaL_error(L, "Unable to find service %.*s", static_cast<int>(targetName.size()),
                               targetName.data());
                    return 0;
                }
            }
        }
    }
    const int nargs = lua_gettop(L);
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);
    return lua_callyieldable(L, nargs, LUA_MULTRET);
}

static int InstanceAccessWrapperCont(lua_State* L, int status)
{
    if (status != LUA_OK)
    {
        lua_error(L);
        return 0;
    }
    const auto kind = static_cast<InstanceAccessKind>(lua_tointeger(L, lua_upvalueindex(2)));
    const int top = lua_gettop(L);
    const bool executorState = is_executor_state(L);
    if (kind == InstanceAccessKind::ServiceGet || kind == InstanceAccessKind::ServiceFind)
    {
        if (top >= 1 && lua_isuserdata(L, 1))
        {
            std::string className;
            if (ReadBlockInstanceClassName(L, 1, className) && IsBlockedService(className))
            {
                luaL_error(L, "attempt to access blocked service '%s'", className.c_str());
                return 0;
            }
            if (!executorState && ReadBlockInstanceClassName(L, 1, className) &&
                IsHiddenExecutorService(className))
            {
                if (kind == InstanceAccessKind::ServiceFind)
                {
                    lua_pushnil(L);
                    lua_replace(L, 1);
                }
                else
                {
                    luaL_error(L, "Unable to find service %s", className.c_str());
                    return 0;
                }
            }
        }
    }
    else if (kind == InstanceAccessKind::Lookup)
    {
        if (top >= 1 && IsDeniedInstanceValue(L, 1, executorState))
        {
            lua_pushnil(L);
            lua_replace(L, 1);
        }
    }
    else if (kind == InstanceAccessKind::Enumeration)
    {
        if (top >= 1 && lua_istable(L, 1) &&
            (executorState || Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0))
            FilterInstanceTableInPlace(L, 1, executorState);
    }
    return top;
}

// __index hands out native method closures for dot-call access; wrap them so
// the argument and result checks namecall applies cover game.Method(game, ...)
// too. The wrapper keeps a continuation so yielding lookups such as
// WaitForChild still suspend the caller instead of tripping the C-call boundary.
static bool PushInstanceAccessWrapper(lua_State* L, InstanceAccessKind kind)
{
    if (kind == InstanceAccessKind::None || !lua_isfunction(L, -1))
        return false;
    lua_pushvalue(L, -1);
    lua_pushinteger(L, static_cast<int>(kind));
    lua_pushcclosurek(L, InstanceAccessWrapperCall, "InstanceMethod", 2, InstanceAccessWrapperCont);
    return true;
}

static lua_CFunction g_origPreloadAsync = nullptr;
static Closure* g_hookedPreloadAsyncClosure = nullptr;

struct ScopedMaxCapabilities
{
    lua_State* L;
    RobloxExtraSpace* data = nullptr;
    int oldIdentity = 0;
    uint64_t oldCaps = 0;
    uintptr_t identityPtr = 0;
    uint64_t oldTlsId = 0;
    uint64_t oldTlsCaps = 0;

    explicit ScopedMaxCapabilities(lua_State* state) : L(state)
    {
        if (L && L->userdata)
        {
            data = static_cast<RobloxExtraSpace*>(L->userdata);
            oldIdentity = data->Identity;
            oldCaps = data->Capabilities;
            data->Identity = 8;
            data->Capabilities = MaxCapabilities;
        }
        identityPtr = ResolveIdentityStruct();
        if (identityPtr)
        {
            uintptr_t probeId = 0, probeCaps = 0;
            if (SafeReadPtr(identityPtr, probeId) &&
                SafeReadPtr(identityPtr + Offsets::Capabilities::Capabilities, probeCaps))
            {
                oldTlsId = probeId;
                oldTlsCaps = probeCaps;
                *reinterpret_cast<uint64_t*>(identityPtr) = 8;
                *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = MaxCapabilities;
            }
            else
            {
                identityPtr = 0;
            }
        }
    }

    ~ScopedMaxCapabilities()
    {
        if (data)
        {
            data->Identity = oldIdentity;
            data->Capabilities = oldCaps;
        }
        if (identityPtr)
        {
            *reinterpret_cast<uint64_t*>(identityPtr) = oldTlsId;
            *reinterpret_cast<uint64_t*>(identityPtr + Offsets::Capabilities::Capabilities) = oldTlsCaps;
        }
    }
};

// Lua errors unwind with longjmp, which skips C++ destructors. Hooks that
// hold RAII capability/scriptable guards must let the guard scope exit before
// raising; they run their body inside the guard, record the pending error
// here, and Raise() after the guard is gone.
struct DeferredLuaError
{
    bool hasObject = false; // error value is on top of the Lua stack
    std::string message;

    void SetObject()
    {
        hasObject = true;
        message.clear();
    }

    void SetMessage(std::string text)
    {
        hasObject = false;
        message = std::move(text);
    }

    bool Pending() const
    {
        return hasObject || !message.empty();
    }

    void Raise(lua_State* L)
    {
        if (hasObject)
        {
            lua_error(L);
            return;
        }
        if (!message.empty())
            luaL_error(L, "%s", message.c_str());
    }
};

// Calls a raw engine metamethod directly. Errors raised inside it propagate
// through Luau's C++ exception unwinding, so RAII guards above run normally;
// synthesized errors are reported through DeferredLuaError and raised after
// the guard scopes exit.
static void ExpandInstanceExcludingHiddenLua(lua_State* W, int instIdx, uintptr_t hidden, int outTblIdx, int& outPos)
{
    const int absInst = lua_absindex(W, instIdx);
    const int absOut = lua_absindex(W, outTblIdx);

    lua_pushcfunction(
        W,
        [](lua_State* L1) -> int
        {
            lua_getfield(L1, 1, ("GetChildren"));
            lua_pushvalue(L1, 1);
            lua_call(L1, 1, 1);
            return 1;
        },
        ("getChildren"));
    lua_pushvalue(W, absInst);
    if (lua_pcall(W, 1, 1, 0) != LUA_OK || !lua_istable(W, -1))
    {
        lua_pop(W, 1);
        return;
    }

    const int childrenIdx = lua_gettop(W);
    const int n = static_cast<int>(lua_objlen(W, childrenIdx));
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(W, childrenIdx, i);
        const uintptr_t childPtr = InstancePtrFromValue(W, -1);
        if (lua_isuserdata(W, -1) && IsHiddenGuiOrDescendantPtr(childPtr, hidden))
        {
            lua_pop(W, 1);
        }
        else if (lua_isuserdata(W, -1) && childPtr && IsHiddenGuiOrDescendantPtr(hidden, childPtr))
        {
            ExpandInstanceExcludingHiddenLua(W, -1, hidden, absOut, outPos);
            lua_pop(W, 1);
        }
        else
        {
            lua_rawseti(W, absOut, ++outPos);
        }
    }
    lua_pop(W, 1);
}

static void FilterPreloadAsyncList(lua_State* L, int listIdx)
{
    const int absList = lua_absindex(L, listIdx);
    if (!lua_istable(L, absList))
        return;

    const uintptr_t hidden = Shared::HiddenGuiPtr.load(std::memory_order_acquire);
    if (!hidden)
        return;

    const int n = static_cast<int>(lua_objlen(L, absList));
    bool hasUserdata = false;
    for (int i = 1; i <= n; ++i)
    {
        lua_rawgeti(L, absList, i);
        if (lua_isuserdata(L, -1))
            hasUserdata = true;
        lua_pop(L, 1);
        if (hasUserdata)
            break;
    }
    if (!hasUserdata)
        return;

    TString* savedNamecall = L->namecall;
    const int savedSlot = L->cachedslot;
    const int top = lua_gettop(L);

    lua_State* E = Shared::ExploitThread;
    if (!E || E->global != L->global)
        E = L;
    lua_State* W = lua_newthread(E);
    {
        ScopedMaxCapabilities capGuard(W);
        lua_pushvalue(L, absList);
        lua_xmove(L, W, 1);
        const int wListIdx = lua_gettop(W);

        bool needsRewrite = false;
        for (int i = 1; i <= n; ++i)
        {
            lua_rawgeti(W, wListIdx, i);
            if (lua_isuserdata(W, -1))
            {
                const uintptr_t ptr = InstancePtrFromValue(W, -1);
                if (IsHiddenGuiOrDescendantPtr(ptr, hidden) || IsHiddenGuiOrDescendantPtr(hidden, ptr))
                    needsRewrite = true;
            }
            lua_pop(W, 1);
            if (needsRewrite)
                break;
        }

        if (needsRewrite)
        {
            lua_createtable(W, n, 0);
            const int outIdx = lua_gettop(W);
            int outPos = 0;
            for (int i = 1; i <= n; ++i)
            {
                lua_rawgeti(W, wListIdx, i);
                if (lua_isuserdata(W, -1))
                {
                    const uintptr_t ptr = InstancePtrFromValue(W, -1);
                    if (IsHiddenGuiOrDescendantPtr(ptr, hidden))
                    {
                        lua_pop(W, 1);
                    }
                    else if (ptr && IsHiddenGuiOrDescendantPtr(hidden, ptr))
                    {
                        ExpandInstanceExcludingHiddenLua(W, -1, hidden, outIdx, outPos);
                        lua_pop(W, 1);
                    }
                    else
                    {
                        lua_rawseti(W, outIdx, ++outPos);
                    }
                }
                else
                {
                    lua_rawseti(W, outIdx, ++outPos);
                }
            }
            lua_xmove(W, L, 1);
            lua_replace(L, absList);
        }
        lua_settop(W, 0);
    }
    lua_pop(E, 1); // worker thread
    lua_settop(L, top);
    L->namecall = savedNamecall;
    L->cachedslot = savedSlot;
}

static int PreloadAsync_Hook(lua_State* L)
{
    if (!is_executor_state(L) && Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && lua_gettop(L) >= 2 &&
        lua_istable(L, 2))
    {
        FilterPreloadAsyncList(L, 2);
    }
    return g_origPreloadAsync(L);
}

static void EnsurePreloadAsyncHooked(Closure* cl)
{
    if (!cl || !cl->isC || cl->c.f == PreloadAsync_Hook)
        return;
    if (g_origPreloadAsync == nullptr)
        g_origPreloadAsync = cl->c.f;
    // C method closures can have multiple wrapper objects across Lua states;
    // hook every copy that still points at the original implementation.
    if (cl->c.f == g_origPreloadAsync)
    {
        g_hookedPreloadAsyncClosure = cl;
        cl->c.f = PreloadAsync_Hook;
    }
}

static void CbDiagPrint(lua_State* L, const char* msg);
static int CallOriginalNewIndex(lua_State* L);
static bool TryCallOriginalNewIndexProtected(lua_State* L, int instanceIndex, int keyIndex, int valueIndex,
                                             std::string* errOut);
static std::unordered_set<std::uintptr_t> g_executorCreatedInstances;
static std::recursive_mutex g_executorCreatedMutex;

static void MarkExecutorCreated(std::uintptr_t instancePtr)
{
    if (!instancePtr)
        return;
    std::lock_guard<std::recursive_mutex> lk(g_executorCreatedMutex);
    if (g_executorCreatedInstances.size() > 8192)
        g_executorCreatedInstances.clear();
    g_executorCreatedInstances.insert(instancePtr);
}

static bool IsExecutorCreated(std::uintptr_t instancePtr)
{
    std::lock_guard<std::recursive_mutex> lk(g_executorCreatedMutex);
    return g_executorCreatedInstances.count(instancePtr) > 0;
}

static int CheckedInstanceNewCall(lua_State* L)
{
    const int argc = lua_gettop(L);
    if (argc >= 2 && lua_isuserdata(L, 2))
    {
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_pushvalue(L, 1);
        lua_pushvalue(L, 2);
        if (lua_pcall(L, 2, 1, 0) == LUA_OK)
        {
            if (uintptr_t created = InstancePtrFromValue(L, -1))
                MarkExecutorCreated(created);
            return 1;
        }
        lua_pop(L, 1);

        // Constructor parenting rejected (creator-script checks on
        // executor-created instances): create unparented, then assign
        // Parent through the protected __newindex path; retry raised to
        // MaxCapabilities when the plain attempt rejects.
        lua_pushvalue(L, lua_upvalueindex(1));
        lua_pushvalue(L, 1);
        if (lua_pcall(L, 1, 1, 0) != LUA_OK)
        {
            lua_error(L);
            return 0;
        }
        if (uintptr_t created = InstancePtrFromValue(L, -1))
            MarkExecutorCreated(created);
        lua_pushstring(L, ("Parent"));
        const int keyIndex = lua_gettop(L);
        std::string err;
        bool parented = TryCallOriginalNewIndexProtected(L, -2, keyIndex, 2, &err);
        if (!parented)
        {
            ScopedMaxCapabilities maxGuard(L);
            parented = TryCallOriginalNewIndexProtected(L, -2, keyIndex, 2, &err);
        }
        lua_pop(L, 1);
        if (!parented)
        {
            lua_remove(L, 1);
            lua_remove(L, 1);
            luaL_error(L, ("%s"), err.c_str());
            return 0;
        }
        lua_remove(L, 1);
        lua_remove(L, 1);
        return 1;
    }

    lua_pushvalue(L, lua_upvalueindex(1));
    lua_insert(L, 1);

    lua_call(L, lua_gettop(L) - 1, LUA_MULTRET);
    if (lua_isuserdata(L, -1))
    {
        if (uintptr_t created = InstancePtrFromValue(L, -1))
            MarkExecutorCreated(created);
    }
    return lua_gettop(L);
}

// TEMPORARY diagnostic (remove after sUNC CP8 investigation): prints to the
// Roblox output so hook paths taken by a script are visible in the console.
static void CbDiagPrint(lua_State* L, const char* msg)
{
    // Disabled: the diagnostic mirror below opened two files and called
    // print() on every traced event, on the game thread, from inside the
    // Instance.new/__newindex/namecall hooks. Under real games that is
    // hundreds of file opens per second and a direct FPS/frame-hitch
    // cost, so it stays off permanently.
    (void)L;
    (void)msg;
#if 0
    // Mirror to a session file: console scrollback truncates the lines that
    // precede the first checkpoint, which is exactly where sUNC creates
    // its BindableFunction. First call of the session truncates the file.
    static bool s_diagFileStarted = false;
    {
        char localAppData[MAX_PATH]{};
        DWORD len = GetEnvironmentVariableA("LOCALAPPDATA", localAppData, MAX_PATH);
        if (len == 0 || len >= MAX_PATH - 32)
        {
            HMODULE self = nullptr;
            if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                   reinterpret_cast<LPCSTR>(&CbDiagPrint), &self) &&
                self)
            {
                char modulePath[MAX_PATH]{};
                if (GetModuleFileNameA(self, modulePath, MAX_PATH) > 0)
                {
                    std::snprintf(localAppData, sizeof(localAppData), "%s", modulePath);
                    char* slash = std::strrchr(localAppData, '\\');
                    if (slash)
                        *slash = '\0';
                    len = 1;
                }
            }
        }
        if (len > 0 && len < MAX_PATH - 32)
        {
            char dirPath[MAX_PATH]{};
            std::snprintf(dirPath, sizeof(dirPath), "%s\\Aurion", localAppData);
            CreateDirectoryA(dirPath, nullptr);
            char path[MAX_PATH]{};
            std::snprintf(path, sizeof(path), "%s\\cbdiag.log", dirPath);
            HANDLE h = CreateFileA(path, s_diagFileStarted ? FILE_APPEND_DATA : GENERIC_WRITE,
                                   FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                   s_diagFileStarted ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
            s_diagFileStarted = true;
            if (h != INVALID_HANDLE_VALUE)
            {
                DWORD written = 0;
                WriteFile(h, msg, static_cast<DWORD>(std::strlen(msg)), &written, nullptr);
                WriteFile(h, "\r\n", 2, &written, nullptr);
                CloseHandle(h);
            }
        }
    }

    // Second mirror next to the loaded module copy (covers processes where
    // the env path is unavailable; removed with the runtime dir on exit).
    {
        static bool s_modDiagStarted = false;
        HMODULE self = nullptr;
        if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(&CbDiagPrint), &self) &&
            self)
        {
            char modulePath[MAX_PATH]{};
            if (GetModuleFileNameA(self, modulePath, MAX_PATH) > 0)
            {
                char* slash = std::strrchr(modulePath, '\\');
                if (slash)
                    *slash = '\0';
                char path[MAX_PATH]{};
                std::snprintf(path, sizeof(path), "%s\\cbdiag.log", modulePath);
                HANDLE h = CreateFileA(path, s_modDiagStarted ? FILE_APPEND_DATA : GENERIC_WRITE,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                       s_modDiagStarted ? OPEN_ALWAYS : CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                s_modDiagStarted = true;
                if (h != INVALID_HANDLE_VALUE)
                {
                    DWORD written = 0;
                    WriteFile(h, msg, static_cast<DWORD>(std::strlen(msg)), &written, nullptr);
                    WriteFile(h, "\r\n", 2, &written, nullptr);
                    CloseHandle(h);
                }
            }
        }
    }

    lua_getglobal(L, ("print"));
    if (!lua_isfunction(L, -1))
    {
        lua_pop(L, 1);
        return;
    }
    lua_pushstring(L, msg);
    if (lua_pcall(L, 1, 0, 0) != LUA_OK)
        lua_pop(L, 1);
#endif
}

static bool IsCallbackPropertyName(std::string_view key);

static int index_hook_body(lua_State* L, DeferredLuaError& error)
{
    auto call_original_index = [&]() -> int {
        return original_index ? original_index(L) : 0;
    };

    std::string scratch;
    std::string_view key;
    if (lua_isstring(L, 2))
    {
        size_t len = 0;
        const char* str = lua_tolstring(L, 2, &len);
        if (str)
            key = sanitize_key_view(str, len, scratch);
    }
    const InstanceAccessKind accessKind = ClassifyInstanceAccess(key);
    const char* keyCStr = scratch.empty() ? key.data() : scratch.c_str();

    if (!is_executor_state(L))
    {
        if (!key.empty() && IsCallbackPropertyName(key))
        {
            Reflection::CallbackRecord tracked;
            if (Reflection::TryGetTrackedCallback(L, 1, keyCStr, tracked) && tracked.EngineFailed)
            {
                lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.FunctionRef);
                return 1;
            }
        }
        const int res = call_original_index();
        if (res == 1)
        {
            if (Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && IsHiddenGuiOrDescendant(L, -1))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
                return 1;
            }
            if (lua_isfunction(L, -1))
            {
                if (key == "PreloadAsync")
                    EnsurePreloadAsyncHooked(clvalue(luaA_toobject(L, -1)));
                else if (key == "new")
                {
                    lua_pushcclosure(L, CheckedInstanceNewCall, "Instance.new", 1);
                    return 1;
                }
                else if (PushInstanceAccessWrapper(L, accessKind))
                    return 1;
            }
        }
        return res;
    }

    if (key.empty())
        return call_original_index();

    if (IsBlockedFunctionForInstance(L, 1, key))
    {
        error.SetMessage("attempt to access blocked function '" + std::string(key) + "'");
        return 0;
    }
    if (IsBlockedService(key))
    {
        error.SetMessage("attempt to access blocked service '" + std::string(key) + "'");
        return 0;
    }

    if (push_executor_method(L, key))
        return 1;
    else if (key == "BindToRenderStep")
    {
        int res = call_original_index();
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, BindToRenderStep_Wrapper, "BindToRenderStep", 1);
            return 1;
        }
        return res;
    }
    else if (key == "UnbindFromRenderStep")
    {
        int res = call_original_index();
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, UnbindFromRenderStep_Wrapper, "UnbindFromRenderStep", 1);
            return 1;
        }
        return res;
    }
    else if (key == "new")
    {
        int res = call_original_index();
        if (res == 1 && lua_isfunction(L, -1))
        {
            lua_pushcclosure(L, CheckedInstanceNewCall, "Instance.new", 1);
            return 1;
        }
        return res;
    }
    else if (accessKind != InstanceAccessKind::None)
    {
        const int res = call_original_index();
        if (res == 1 && PushInstanceAccessWrapper(L, accessKind))
            return 1;
        return res;
    }

    if (IsCallbackPropertyName(key))
    {
        Reflection::CallbackRecord tracked;
        if (Reflection::TryGetTrackedCallback(L, 1, keyCStr, tracked) && tracked.EngineFailed)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.FunctionRef);
            return 1;
        }
    }
    if (Reflection::try_push_overridden_property(L, 1, keyCStr))
        return 1;
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    const int res = call_original_index();
    if (res == 1 && key == "Parent" && lua_isuserdata(L, -1))
    {
        std::string className;
        if (ReadBlockInstanceClassName(L, -1, className) && IsBlockedService(className))
        {
            error.SetMessage("attempt to access blocked service '" + className + "'");
            return 0;
        }
    }
    return res;
}

int index_hook(lua_State* L)
{
    DeferredLuaError error;
    int result = 0;
    {
        ScopedExecutorTlsCapabilities tlsGuard(L);
        result = index_hook_body(L, error);
    }
    if (error.Pending())
        error.Raise(L);
    return result;
}

static bool IsCallbackPropertyName(std::string_view key)
{
    return key == "OnClientInvoke" || key == "OnServerInvoke";
}

static int CallOriginalNewIndex(lua_State* L)
{
    lua_pushvalue(L, lua_upvalueindex(1));
    lua_pushvalue(L, lua_upvalueindex(2));
    lua_pushvalue(L, lua_upvalueindex(3));
    lua_pushvalue(L, lua_upvalueindex(4));
    lua_call(L, 3, 0);
    return 0;
}

static bool TryCallOriginalNewIndexProtected(lua_State* L, int instanceIndex, int keyIndex, int valueIndex,
                                             std::string* errOut)
{
    instanceIndex = lua_absindex(L, instanceIndex);
    keyIndex = lua_absindex(L, keyIndex);
    valueIndex = lua_absindex(L, valueIndex);

    lua_pushcfunction(L, original_newindex, ("__newindex"));
    lua_pushvalue(L, instanceIndex);
    lua_pushvalue(L, keyIndex);
    lua_pushvalue(L, valueIndex);
    lua_pushcclosure(L, CallOriginalNewIndex, ("newindex.call"), 4);
    if (lua_pcall(L, 0, 0, 0) == LUA_OK)
        return true;
    if (errOut)
    {
        const char* errText = lua_tostring(L, -1);
        *errOut = errText ? errText : "engine __newindex error";
    }
    lua_pop(L, 1);
    return false;
}

static int newindex_hook_body(lua_State* L, ScopedExecutorTlsCapabilities& tlsGuard, DeferredLuaError& error)
{
    auto call_original_newindex = [&]() -> int {
        return original_newindex ? original_newindex(L) : 0;
    };

    if (!lua_isstring(L, 2))
        return call_original_newindex();

    size_t len = 0;
    const char* str = lua_tolstring(L, 2, &len);
    std::string scratch;
    std::string_view key = str ? sanitize_key_view(str, len, scratch) : std::string_view{};
    if (lua_isfunction(L, 3))
        Reflection::TrackCallbackValue(L, 1, 2, 3);
    else if (lua_isnil(L, 3))
        Reflection::ClearTrackedCallback(L, 1, 2);

    const char* keyCStr = scratch.empty() ? (key.empty() ? "" : key.data()) : scratch.c_str();

    (void)keyCStr;

    // Engine callback-property setters reject assignments on instances
    // created from the exploit thread (creator-script checks), which breaks
    // sUNC/UNC BindableFunction flows. Call the engine setter protected: on
    // failure keep the tracked callback and dispatch Invoke ourselves.
    if ((lua_isfunction(L, 3) || lua_isnil(L, 3)) && IsCallbackPropertyName(key) && original_newindex)
    {
        Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
        lua_pushcfunction(L, original_newindex, ("__newindex"));
        lua_pushvalue(L, 1);
        lua_pushvalue(L, 2);
        lua_pushvalue(L, 3);
        lua_pushcclosure(L, CallOriginalNewIndex, ("newindex.call"), 4);
        const int setterStatus = lua_pcall(L, 0, 0, 0);
        if (setterStatus != LUA_OK)
        {
            lua_pop(L, 1);
            Reflection::MarkCallbackEngineFailed(L, 1, 2);
        }
        return 0;
    }

    // Parent assignments on executor-created instances can reject under
    // creator-script checks just like callback setters: protected call,
    // retry raised to MaxCapabilities, then propagate the real error.
    if (key == "Parent" && original_newindex &&
        (is_executor_state(L) || IsExecutorCreated(InstancePtrFromValue(L, 1))))
    {
        std::string err;
        if (TryCallOriginalNewIndexProtected(L, 1, 2, 3, &err))
            return 0;
        {
            ScopedMaxCapabilities maxGuard(L);
            if (TryCallOriginalNewIndexProtected(L, 1, 2, 3, &err))
                return 0;
        }
        error.SetMessage(err);
        return 0;
    }

    if (!is_executor_state(L))
        return call_original_newindex();

    // Character-motion writes (teleport scripts set HRP CFrame/Position)
    // from executor threads run under the raised MaxCapabilities TLS
    // identity, which client watchdogs flag/kick (BAC-7819) — other
    // executors' TP scripts land with the game's own identity and pass.
    // Briefly restore the game's saved TLS identity + thread extra
    // identity/caps around the engine setter; on rejection fall through
    // to the normal raised path below (creator checks).
    if ((key == "CFrame" || key == "Position") && original_newindex && Shared::SavedTlsValid &&
        Shared::SavedTlsIdentityPtr != 0 && tlsGuard.identityPtr != 0)
    {
        // The guard above already wrote these values into the TLS pair (or
        // they were unchanged), so reuse them instead of another syscall.
        const uintptr_t curId = static_cast<uintptr_t>(tlsGuard.activeTlsId);
        const uintptr_t curCaps = static_cast<uintptr_t>(tlsGuard.activeTlsCaps);
        {
            auto* data = L->userdata ? static_cast<RobloxExtraSpace*>(L->userdata) : nullptr;
            const uint32_t savedExtraId = data ? data->Identity : 0;
            const uint64_t savedExtraCaps = data ? data->Capabilities : 0;
            WriteExecutorIdentityPair(tlsGuard.identityPtr, Shared::SavedTlsIdentity, Shared::SavedTlsCaps);
            if (data)
            {
                data->Identity = static_cast<uint32_t>(Shared::SavedTlsIdentity);
                data->Capabilities = Shared::SavedTlsCaps;
            }

            std::string err;
            const bool ok = TryCallOriginalNewIndexProtected(L, 1, 2, 3, &err);

            WriteExecutorIdentityPair(tlsGuard.identityPtr, curId, curCaps);
            if (data)
            {
                data->Identity = savedExtraId;
                data->Capabilities = savedExtraCaps;
            }
            if (ok)
                return 0;
        }
    }

    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return call_original_newindex();
}

int newindex_hook(lua_State* L)
{
    DeferredLuaError error;
    int result = 0;
    {
        ScopedExecutorTlsCapabilities tlsGuard(L);
        result = newindex_hook_body(L, tlsGuard, error);
    }
    if (error.Pending())
        error.Raise(L);
    return result;
}

static void ClearHookedGlobals();

void ClearNamecallYieldEntries()
{
    ClearHookedGlobals();
}

static int DispatchTrackedInvoke(lua_State* L, DeferredLuaError& error)
{
    if (!lua_isuserdata(L, 1))
        return -1;

    Reflection::CallbackRecord tracked;
    if (!Reflection::TryGetTrackedCallback(L, 1, "OnClientInvoke", tracked))
        return -1;
    if (!tracked.EngineFailed)
        return -1;

    const int argc = lua_gettop(L) - 1;
    lua_State* cbThread = nullptr;
    if (tracked.ThreadRef != LUA_NOREF)
    {
        lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.ThreadRef);
        if (lua_isthread(L, -1))
            cbThread = lua_tothread(L, -1);
        lua_pop(L, 1);
    }

    if (cbThread && cbThread != L && cbThread->global == L->global && lua_status(cbThread) == LUA_OK &&
        lua_checkstack(cbThread, argc + 2))
    {
        const int cbTopBefore = lua_gettop(cbThread);
        lua_rawgeti(cbThread, LUA_REGISTRYINDEX, tracked.FunctionRef);
        for (int i = 0; i < argc; ++i)
        {
            lua_pushvalue(L, 2 + i);
            lua_xmove(L, cbThread, 1);
        }
        const int pcallStatus = lua_pcall(cbThread, argc, LUA_MULTRET, 0);
        if (pcallStatus == LUA_YIELD)
        {
            // Callback suspended mid-call on its own thread: leave its stack
            // untouched; results are unavailable synchronously.
            return 0;
        }
        if (pcallStatus != LUA_OK)
        {
            const char* errText = lua_tostring(cbThread, -1);
            std::string err = errText ? errText : "callback error";
            lua_pop(cbThread, 1);
            error.SetMessage(std::move(err));
            return 0;
        }
        const int nres = lua_gettop(cbThread) - cbTopBefore;
        if (!lua_checkstack(L, nres + argc + 2))
        {
            lua_settop(cbThread, cbTopBefore);
            error.SetMessage("stack overflow");
            return 0;
        }
        lua_xmove(cbThread, L, nres);
        for (int i = 0; i < argc + 1; ++i)
            lua_remove(L, 1);
        return nres;
    }

    if (!lua_checkstack(L, argc + 2))
    {
        error.SetMessage("stack overflow");
        return 0;
    }
    lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.FunctionRef);
    for (int i = 0; i < argc; ++i)
        lua_pushvalue(L, 2 + i);
    const int pcallStatus = lua_pcall(L, argc, LUA_MULTRET, 0);
    if (pcallStatus == LUA_YIELD)
        return lua_yield(L, 0);
    if (pcallStatus != LUA_OK)
    {
        error.SetObject();
        return 0;
    }
    const int nres = lua_gettop(L) - argc - 1;
    for (int i = 0; i < argc + 1; ++i)
        lua_remove(L, 1);
    return nres;
}

// Direct namecall runs on the VM's yieldable path without pushing its own
// C frame, so luaD_callint sees a Lua caller and cannot detect that the call
// is yieldable. Mirror luaD_callint's continuation-bearing caller window
// when the current thread is yieldable (and luaD_callint will not do it
// itself); on yield the callee's own continuation stays on its CallInfo for
// the VM to resume.
static int call_namecall_closure(lua_State* L)
{
    const bool yieldable = lua_isyieldable(L);
    bool outerHasCont = false;
    if (L->ci != L->base_ci && L->ci->func && ttisfunction(L->ci->func))
    {
        Closure* ccl = clvalue(L->ci->func);
        outerHasCont = ccl->isC && ccl->c.cont != nullptr;
    }
    const bool openedWindow = yieldable && !outerHasCont;
    if (openedWindow)
        ++L->baseCcalls;
    luaD_callint(L, L->base, LUA_MULTRET, yieldable);
    if (openedWindow)
        --L->baseCcalls;
    return Closures::finish_yieldable_call(L);
}

static int namecall_hook_body(lua_State* L, DeferredLuaError& error)
{
    const bool executorState = is_executor_state(L);

    auto call_original_namecall = [&]() -> int {
        return original_namecall ? original_namecall(L) : 0;
    };

    if (L->namecall && L->namecall->len == 6 && std::memcmp(L->namecall->data, "Invoke", 6) == 0)
    {
        const int dispatched = DispatchTrackedInvoke(L, error);
        if (error.Pending())
            return 0;
        if (dispatched >= 0)
            return dispatched;
    }

    if (L->namecall && L->namecall->len == 3 && std::memcmp(L->namecall->data, "new", 3) == 0 && lua_isuserdata(L, 1) &&
        luaL_typename(L, 1) && std::strcmp(luaL_typename(L, 1), "Instance") == 0)
    {
        // Colon form Instance:new(...): drop self, delegate to the wrapped
        // Instance.new logic with (class, parent?) args.
        lua_remove(L, 1);
        lua_getglobal(L, ("Instance"));
        lua_getfield(L, -1, ("new"));
        lua_remove(L, -2);
        lua_insert(L, 1);
        if (lua_pcall(L, lua_gettop(L) - 1, LUA_MULTRET, 0) != LUA_OK)
        {
            error.SetObject();
            return 0;
        }
        return lua_gettop(L);
    }

    std::string scratch;
    std::string_view key;
    if (L->namecall)
    {
        const char* str = L->namecall->data;
        size_t len = L->namecall->len;
        if (str)
            key = sanitize_key_view(str, len, scratch);
    }
    const InstanceAccessKind accessKind = ClassifyInstanceAccess(key);

    auto postprocess_namecall_result = [&](int res) -> int {
        if (res != 1 || L->status != LUA_OK)
            return res;
        if (executorState)
        {
            if (accessKind == InstanceAccessKind::Enumeration && lua_istable(L, -1))
                FilterInstanceTableInPlace(L, lua_gettop(L), true);
            else if (accessKind == InstanceAccessKind::Lookup && IsDeniedInstanceValue(L, -1, true))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
        }
        else if (Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0)
        {
            if (accessKind == InstanceAccessKind::Enumeration && lua_istable(L, -1))
                FilterInstanceTableInPlace(L, lua_gettop(L), false);
            else if (accessKind == InstanceAccessKind::Lookup && IsDeniedInstanceValue(L, -1, false))
            {
                lua_pop(L, 1);
                lua_pushnil(L);
            }
        }
        return res;
    };

    if (!executorState && (accessKind == InstanceAccessKind::ServiceGet || accessKind == InstanceAccessKind::ServiceFind))
    {
        std::string serviceScratch;
        std::string_view serviceKey;
        if (ExtractTargetNameArg(L, serviceKey, serviceScratch) && IsHiddenExecutorService(serviceKey))
        {
            if (accessKind == InstanceAccessKind::ServiceFind)
            {
                lua_pushnil(L);
                return 1;
            }
            error.SetMessage("Unable to find service " + std::string(serviceKey));
            return 0;
        }
    }

    if (!executorState && !has_hooked_c_closure() && Shared::HiddenGuiPtr.load(std::memory_order_acquire) == 0)
        return call_original_namecall();

    if (key.empty())
        return call_original_namecall();

    if (!executorState && Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0 && key == "PreloadAsync" &&
        lua_isuserdata(L, 1) && lua_gettop(L) >= 2 && lua_istable(L, 2))
    {
        FilterPreloadAsyncList(L, 2);
        return call_original_namecall();
    }

    if (!executorState && !has_hooked_c_closure())
        return postprocess_namecall_result(call_original_namecall());

    if (executorState)
    {
        if (accessKind == InstanceAccessKind::ServiceGet || accessKind == InstanceAccessKind::ServiceFind ||
            accessKind == InstanceAccessKind::Lookup)
        {
            if (lua_isstring(L, 2))
            {
                size_t serviceLen = 0;
                const char* serviceName = lua_tolstring(L, 2, &serviceLen);
                std::string serviceScratch;
                const std::string_view serviceKey =
                    serviceName ? sanitize_key_view(serviceName, serviceLen, serviceScratch) : std::string_view{};
                if (IsBlockedService(serviceKey))
                {
                    error.SetMessage("attempt to access blocked service '" + std::string(serviceKey) + "'");
                    return 0;
                }
            }
        }

        if (IsBlockedService(key))
        {
            error.SetMessage("attempt to access blocked service '" + std::string(key) + "'");
            return 0;
        }

        if (IsBlockedFunctionForInstance(L, 1, key))
        {
            error.SetMessage("attempt to access blocked function '" + std::string(key) + "'");
            return 0;
        }

        if (key == "new" && lua_isuserdata(L, 1))
        {
            // Instance:new(...) colon form: drop self, delegate to the
            // wrapped Instance.new logic with (class, parent?) args.
            lua_remove(L, 1);
            lua_getglobal(L, ("Instance"));
            lua_getfield(L, -1, ("new"));
            lua_remove(L, -2);
            lua_insert(L, 1);
            if (lua_pcall(L, lua_gettop(L) - 1, LUA_MULTRET, 0) != LUA_OK)
            {
                error.SetObject();
                return 0;
            }
            return lua_gettop(L);
        }

        if (key == "Invoke" && lua_isuserdata(L, 1))
        {
            Reflection::CallbackRecord tracked;
            if (Reflection::TryGetTrackedCallback(L, 1, "OnClientInvoke", tracked) && tracked.EngineFailed)
            {
                const int argc = lua_gettop(L) - 1;
                lua_State* cbThread = nullptr;
                if (tracked.ThreadRef != LUA_NOREF)
                {
                    lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.ThreadRef);
                    if (lua_isthread(L, -1))
                        cbThread = lua_tothread(L, -1);
                    lua_pop(L, 1);
                }

                if (cbThread && cbThread != L && cbThread->global == L->global &&
                    lua_checkstack(cbThread, argc + 2))
                {
                    const int cbTopBefore = lua_gettop(cbThread);
                    lua_rawgeti(cbThread, LUA_REGISTRYINDEX, tracked.FunctionRef);
                    for (int i = 0; i < argc; ++i)
                    {
                        lua_pushvalue(L, 2 + i);
                        lua_xmove(L, cbThread, 1);
                    }
                    if (lua_pcall(cbThread, argc, LUA_MULTRET, 0) != LUA_OK)
                    {
                        const char* errText = lua_tostring(cbThread, -1);
                        std::string err = errText ? errText : "callback error";
                        lua_pop(cbThread, 1);
                        error.SetMessage(std::move(err));
                        return 0;
                    }
                    const int nres = lua_gettop(cbThread) - cbTopBefore;
                    if (!lua_checkstack(L, nres + argc + 2))
                    {
                        lua_settop(cbThread, cbTopBefore);
                        error.SetMessage("stack overflow");
                        return 0;
                    }
                    lua_xmove(cbThread, L, nres);
                    for (int i = 0; i < argc + 1; ++i)
                        lua_remove(L, 1);
                    return nres;
                }

                if (!lua_checkstack(L, argc + 2))
                {
                    error.SetMessage("stack overflow");
                    return 0;
                }
                lua_rawgeti(L, LUA_REGISTRYINDEX, tracked.FunctionRef);
                for (int i = 0; i < argc; ++i)
                    lua_pushvalue(L, 2 + i);
                if (lua_pcall(L, argc, LUA_MULTRET, 0) != LUA_OK)
                {
                    error.SetObject();
                    return 0;
                }
                const int nres = lua_gettop(L) - argc - 1;
                for (int i = 0; i < argc + 1; ++i)
                    lua_remove(L, 1);
                return nres;
            }
        }

        if (push_executor_method(L, key))
        {
            // Always invoke the registered C closure, never the raw function
            // pointer: a direct call loses the callinfo that carries
            // http_get_cont, so after a resumed yield the engine's sentinel
            // error pair leaks to the script instead of raising a Lua error.
            lua_insert(L, 1);
            return call_namecall_closure(L);
        }
        if (key == "GetObjects" || key == "GetObjectsAsync")
            return Miscellaneous::GetObjects(L);
        else if (key == "BindToRenderStep")
        {
            Signals::RecordRenderStepBinding(L);
            return call_original_namecall();
        }
        else if (key == "UnbindFromRenderStep")
        {
            Signals::ForgetRenderStepBindingByArg(L);
            return call_original_namecall();
        }
    }

    if (!has_hooked_c_closure() || (Shared::RobloxState && L->global != Shared::RobloxState->global))
        return postprocess_namecall_result(call_original_namecall());
    TString* methodName = L->namecall;
    const int methodSlot = L->cachedslot;
    lua_pushlightuserdata(L, const_cast<char*>(&g_NativeInstanceIndexKey));
    lua_rawget(L, LUA_REGISTRYINDEX);
    lua_pushvalue(L, 1);
    lua_pushlstring(L, key.data(), key.size());
    const int lookupStatus = lua_pcall(L, 2, 1, 0);
    L->namecall = methodName;
    L->cachedslot = methodSlot;
    if (lookupStatus != LUA_OK)
    {
        lua_pop(L, 1);
        return postprocess_namecall_result(call_original_namecall());
    }
    if (lua_isfunction(L, -1))
    {
        Closure* method = clvalue(luaA_toobject(L, -1));
        bool isHooked = false;
        {
            std::shared_lock<std::shared_mutex> lk(Closures::HookRecordsMutex);
            isHooked = Closures::HookRecords.contains(method);
        }
        if (isHooked)
        {
            lua_insert(L, 1);
            return call_namecall_closure(L);
        }
    }
    lua_pop(L, 1);
    return postprocess_namecall_result(call_original_namecall());
}

int namecall_hook(lua_State* L)
{
    // The VM just set L->namecall to the method being dispatched right now.
    // RestoreNamecallAtom prunes dead frames but also overwrites the atom
    // with the outer frame's saved atom; put the entry atom back so this
    // dispatch (key read + original_namecall) uses the nested method.
    TString* entryAtom = L->namecall;
    Closures::RestoreNamecallAtom(L);
    L->namecall = entryAtom;
    DeferredLuaError error;
    int result = 0;
    {
        ScopedExecutorTlsCapabilities tlsGuard(L);
        result = namecall_hook_body(L, error);
    }
    if (error.Pending())
        error.Raise(L);
    return result;
}

// Installed over the Instance userdata tag's direct namecall pointer so the
// VM keeps using the yieldable direct path. Ordinary game threads forward to
// Roblox's native handler untouched; executor threads (and calls that need
// hidden-GUI filtering or hooked C methods) run the namecall hook body with
// the direct call frame, which stays yieldable because direct namecalls do
// not bump nCcalls.
static int instance_direct_namecall(lua_State* L, void* data, int atom, uint16_t* cachedslot, int utag)
{
    Closure* namecallClosure = nullptr;
    if (L->ci > L->base_ci && L->ci->func && ttisfunction(L->ci->func))
        namecallClosure = clvalue(L->ci->func);

    // hookmetamethod("__namecall") / hookfunction rewrites the metamethod
    // closure's c.f; send those calls through the replacement dispatcher.
    if (namecallClosure && namecallClosure->isC && namecallClosure->c.f &&
        namecallClosure->c.f != namecall_hook && namecallClosure->c.f != original_namecall)
    {
        return namecallClosure->c.f(L);
    }

    const bool executorState = is_executor_state(L);
    const bool needsHook = executorState || has_hooked_c_closure() ||
                           Shared::HiddenGuiPtr.load(std::memory_order_acquire) != 0;
    if (!needsHook && original_direct_namecall)
        return original_direct_namecall(L, data, atom, cachedslot, utag);

    TString* entryAtom = L->namecall;
    Closures::RestoreNamecallAtom(L);
    L->namecall = entryAtom;
    if (cachedslot)
        L->cachedslot = *cachedslot;

    DeferredLuaError error;
    int result = 0;
    {
        ScopedExecutorTlsCapabilities tlsGuard(L);
        result = namecall_hook_body(L, error);
    }
    if (error.Pending())
        error.Raise(L);
    if (result < 0 || L->status == LUA_YIELD || L->status == SCHEDULED_REENTRY || L->status == LUA_BREAK)
        return C_CALL_YIELD;
    return result;
}

static std::unordered_map<Closure*, lua_CFunction> g_extraIndexOriginals;
static std::shared_mutex g_extraIndexMutex;
static std::atomic<uint64_t> g_extraIndexEpoch{1};

static int extra_index_hook_body(lua_State* L, lua_CFunction orig)
{
    if (!orig)
        return 0;

    auto call_orig = [&]() -> int {
        return orig(L);
    };

    if (!is_executor_state(L) || !lua_isstring(L, 2))
        return call_orig();

    size_t len = 0;
    const char* str = lua_tolstring(L, 2, &len);
    std::string scratch;
    std::string_view key = str ? sanitize_key_view(str, len, scratch) : std::string_view{};
    if (key.empty())
        return call_orig();

    const char* keyCStr = scratch.empty() ? key.data() : scratch.c_str();
    if (Reflection::try_push_overridden_property(L, 1, keyCStr))
        return 1;
    Reflection::ScopedScriptable scopedScriptable(L, 1, keyCStr);
    return call_orig();
}

static int extra_index_hook(lua_State* L)
{
    int result = 0;
    {
        ScopedExecutorTlsCapabilities tlsGuard(L);
        Closure* cl = curr_func(L);
        lua_CFunction orig = nullptr;
        const uint64_t epoch = g_extraIndexEpoch.load(std::memory_order_acquire);
        thread_local Closure* cachedCl = nullptr;
        thread_local lua_CFunction cachedOrig = nullptr;
        thread_local uint64_t cachedEpoch = 0;
        if (cachedEpoch == epoch && cachedCl == cl)
        {
            orig = cachedOrig;
        }
        else
        {
            {
                std::shared_lock<std::shared_mutex> lk(g_extraIndexMutex);
                auto it = g_extraIndexOriginals.find(cl);
                if (it != g_extraIndexOriginals.end())
                    orig = it->second;
            }
            cachedCl = cl;
            cachedOrig = orig;
            cachedEpoch = epoch;
        }
        result = extra_index_hook_body(L, orig);
    }
    return result;
}

void EnsureExtraIndexHook(lua_State* L, int udIndex)
{
    udIndex = lua_absindex(L, udIndex);
    if (!lua_getmetatable(L, udIndex))
        return;
    lua_rawgetfield(L, -1, "__index");
    if (lua_isfunction(L, -1))
    {
        Closure* idxCl = clvalue(luaA_toobject(L, -1));
        if (idxCl && idxCl->isC && idxCl->c.f != index_hook && idxCl->c.f != extra_index_hook)
        {
            std::unique_lock<std::shared_mutex> lk(g_extraIndexMutex);
            if (!g_extraIndexOriginals.contains(idxCl))
            {
                g_extraIndexOriginals[idxCl] = idxCl->c.f;
                idxCl->c.f = extra_index_hook;
                g_extraIndexEpoch.fetch_add(1, std::memory_order_release);
            }
        }
    }
    lua_pop(L, 2);
}

void ResetHooksState()
{
    ClearNamecallYieldEntries();
    {
        std::unique_lock<std::shared_mutex> lk(g_extraIndexMutex);
        g_extraIndexOriginals.clear();
        g_extraIndexEpoch.fetch_add(1, std::memory_order_release);
    }
    {
        std::lock_guard<std::recursive_mutex> lk(g_executorCreatedMutex);
        g_executorCreatedInstances.clear();
    }
}

bool IsInstanceNamecallFunction(lua_CFunction function)
{
    return function == namecall_hook || function == original_namecall;
}

bool IsInstanceMetamethodFunction(lua_CFunction function)
{
    return function == index_hook || function == original_index || function == newindex_hook ||
           function == original_newindex || function == namecall_hook || function == original_namecall;
}

static std::unordered_set<global_State*> g_hookedGlobals;
static std::mutex g_hookedGlobalsMutex;

static void ClearHookedGlobals()
{
    std::lock_guard<std::mutex> lk(g_hookedGlobalsMutex);
    g_hookedGlobals.clear();
}

void initialize_hooks(lua_State* L)
{
    if (L && L->global)
    {
        std::lock_guard<std::mutex> lk(g_hookedGlobalsMutex);
        if (g_hookedGlobals.count(L->global) > 0)
            return;
        g_hookedGlobals.insert(L->global);
    }
    LoadBlockListConfig();
    int original_top = lua_gettop(L);

    lua_getglobal(L, "game");
    const int gameTag = lua_userdatatag(L, -1);

    luaL_getmetafield(L, -1, "__index");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* index_closure = clvalue(luaA_toobject(L, -1));
        if (original_index == nullptr)
            original_index = index_closure->c.f;
        lua_pushlightuserdata(L, const_cast<char*>(&g_NativeInstanceIndexKey));
        lua_rawget(L, LUA_REGISTRYINDEX);
        if (!lua_isfunction(L, -1))
        {
            lua_pop(L, 1);
            Closure* native = Closures::clone_closure(L, index_closure);
            native->c.f = original_index;
            Closures::push_closure(L, native);
            lua_pushlightuserdata(L, const_cast<char*>(&g_NativeInstanceIndexKey));
            lua_insert(L, -2);
            lua_rawset(L, LUA_REGISTRYINDEX);
        }
        else
            lua_pop(L, 1);
        index_closure->c.f = index_hook;
    }
    lua_pop(L, 1);

    luaL_getmetafield(L, -1, "__newindex");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* newindex_closure = clvalue(luaA_toobject(L, -1));
        if (original_newindex == nullptr)
            original_newindex = newindex_closure->c.f;
        newindex_closure->c.f = newindex_hook;
    }
    lua_pop(L, 1);

    luaL_getmetafield(L, -1, "__namecall");
    if (lua_type(L, -1) == LUA_TFUNCTION)
    {
        Closure* namecall_closure = clvalue(luaA_toobject(L, -1));
        if (original_namecall == nullptr)
            original_namecall = namecall_closure->c.f;
        namecall_closure->c.f = namecall_hook;
        // Keep the native __namecall closure's continuation slot untouched.
        // Installing a continuation here made the VM call it after every
        // ordinary synchronous namecall with the original arguments still on
        // the stack, so the hook reported those arguments as return values
        // (every call appeared to return its self Instance). The native
        // closure has no continuation; the VM's yield path already returns
        // resumed values via the standard no-cont callinfo handling.

        if (L->global && gameTag >= 0 && gameTag < UTAG_INTERNAL_LIMIT)
        {
            auto& direct = L->global->udatadirect[gameTag];
            if (direct.namecall && direct.namecall != instance_direct_namecall)
                original_direct_namecall = direct.namecall;
            if (original_direct_namecall)
                direct.namecall = instance_direct_namecall;
        }
    }
    lua_pop(L, 1);

    lua_settop(L, original_top);
}
