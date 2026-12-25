#pragma once

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace SmartBlock
{
inline std::string Lower(std::string_view value)
{
    std::string out;
    out.reserve(value.size());
    for (unsigned char c : value)
        out.push_back(static_cast<char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c));
    return out;
}

inline const std::unordered_map<std::string, std::unordered_set<std::string>>& Rules()
{
    static const auto rules = []()
    {
        std::unordered_map<std::string, std::unordered_set<std::string>> out;
        auto add = [&](std::initializer_list<const char*> classes, std::initializer_list<const char*> names)
        {
            for (const char* name : names)
            {
                auto& set = out[Lower(name)];
                for (const char* cls : classes)
                    set.insert(Lower(cls));
            }
        };
        add({"MarketplaceService", "CreatorStoreService"}, {"GetRobuxBalance",
                                                            "GetBalance",
                                                            "PerformPurchase",
                                                            "PerformPurchaseV2",
                                                            "PerformBulkPurchase",
                                                            "PerformSubscriptionPurchase",
                                                            "PerformSubscriptionPurchaseV2",
                                                            "PerformCancelSubscription",
                                                            "PerformSubscriptionPurchaseV3Async",
                                                            "PerformSubscriptionPurchaseWithRobuxAsync",
                                                            "PerformCreatorStorePurchase",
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
                                                            "PromptCollectiblesPurchase",
                                                            "PrepareCollectiblesPurchase",
                                                            "PromptNativePurchase",
                                                            "PromptNativePurchaseWithContext",
                                                            "PromptNativePurchaseWithLocalPlayer",
                                                            "PromptNativePurchaseWithLocalPlayerWithPaymentSessionId",
                                                            "PromptNativePurchaseWithPaymentSessionId",
                                                            "RedeemGamePassFreeTrial",
                                                            "SetPurchasePromptIsShown",
                                                            "GetUserSubscriptionPaymentHistoryAsync",
                                                            "GetUserSubscriptionDetailsInternalAsync",
                                                            "GetUserSubscriptionStatusAsync",
                                                            "GetUserAssets",
                                                            "GetUserAsset",
                                                            "GetUserAssetAsync",
                                                            "GetOwnedAssets",
                                                            "GetAssetIds",
                                                            "GetUserInventory",
                                                            "GetInventory",
                                                            "GetInventoryAsync"});
        add({"MarketplaceService", "PlatformCloudStorageService", "AccountService", "Players"},
            {"GetUserData", "GetAccountInfo", "GetAccountDetails", "GetUserDataAsync"});
        add({"HttpRbxApiService"},
            {"GetAsync", "PostAsync", "GetAsyncFullUrl", "PostAsyncFullUrl", "RequestAsync", "RequestLimitedAsync"});
        add({"HttpService"}, {"RequestInternal", "requestInternal"});
        add({"OpenCloudService"}, {"HttpRequestAsync", "InvokeAsync", "GetApiV1", "RegisterOpenCloud"});
        add({"ContentProvider"}, {"SetBaseUrl", "FetchAssetWithFormat"});
        add({"LinkingService", "ScriptContext"},
            {"OpenUrl", "DetectUrl", "RegisterLuaUrl", "StartLuaUrlDelivery", "StopLuaUrlDelivery", "GetLastLuaUrl",
             "GetAndClearLastPendingUrl", "IsUrlRegistered"});
        add({"MessageBusService"},
            {"Call", "GetLast", "GetMessageId", "GetProtocolMethodRequestMessageId",
             "GetProtocolMethodResponseMessageId", "MakeRequest", "Publish", "PublishProtocolMethodRequest",
             "PublishProtocolMethodResponse", "Subscribe", "SubscribeToProtocolMethodRequest",
             "SubscribeToProtocolMethodResponse", "SetRequestHandler"});
        add({"BrowserService"},
            {"OpenBrowserWindow", "ExecuteJavaScript", "ReturnToJavaScript", "SendCommand", "EmitHybridEvent",
             "OpenNativeOverlay", "OpenWindow", "OpenWindowV2", "MutateWindow", "CloseWindow", "OpenWeChatAuthWindow"});
        add({"GuiService"},
            {"OpenBrowserWindow", "OpenNativeOverlay", "SwitchToSettingsApp", "SupportsSwitchToSettingsApp",
             "BroadcastNotification", "CloseWindow", "OpenWindow", "OpenWindowV2", "MutateWindow"});
        add({"WebViewService"}, {"OpenWindow", "OpenWindowV2", "MutateWindow", "CloseWindow"});
        add({"ScriptProfilerService"}, {"SaveScriptProfilingData"});
        add({"FileManagerService"},
            {"OpenFolder", "OpenFileInWebBrowser", "RevealFileInFolder", "ListFilesInFolderAsync"});
        add({"FilePickerService"}, {"PickFilesAsync"});
        add({"LogService"}, {"ExecuteScript"});
        add({"VirtualFileSystem"}, {"ReadAsync", "WriteAsync", "ListAsync"});
        add({"DataModel"}, {"OpenScreenshotsFolder", "OpenVideosFolder", "Load", "PromptAgeCheck"});
        add({"InsertService"}, {"GetLocalFileContents", "LoadLocalAsset"});
        add({"ScriptContext"}, {"AddCoreScriptLocal"});
        add({"AccountService"}, {"GetCredentialsHeaders", "GetDeviceAccessToken", "GetDeviceIntegrityToken",
                                 "GetDeviceIntegrityTokenYield", "MagicLogin"});
        add({"PlatformCloudStorageService"}, {"SetUserDataAsync"});
        add({"CaptureService"}, {"TakeScreenshot",
                                 "ToggleRecording",
                                 "CaptureScreenshot",
                                 "StartVideoCaptureAsync",
                                 "CreatePostAsync",
                                 "DeleteCapture",
                                 "DeleteCapturesAsync",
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
                                 "UploadPostAsync",
                                 "UploadCaptureAndPostMoment",
                                 "DeleteVideoCapture",
                                 "DeleteVideoCaptureAsync",
                                 "SaveVideoCaptureToExternalStorage",
                                 "SaveCaptureObjectToExternalStorage"});
        add({"AvatarEditorService"}, {"SetAllowInventoryReadAccess",
                                      "PromptAllowInventoryReadAccess",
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
                                      "GetInventory",
                                      "GetInventoryAsync",
                                      "GetOutfits",
                                      "GetOutfitsAsync",
                                      "GetFavorite",
                                      "GetFavorites",
                                      "GetRecommendedAssets",
                                      "GetRecommendedAssetsByAssetType",
                                      "GetBatchItemDetails",
                                      "GetItemDetails",
                                      "GetPermissions"});
        add({"Players", "Player"}, {"ReportAbuse", "ReportAbuseV3", "ReportChatAbuse", "ReportAvatarAbuse"});
        add({"Player"}, {"AddToBlockList", "UpdatePlayerBlocked"});
        add({"PermissionsService"}, {"SetPermissions"});
        add({"TextChatService"}, {"SendInternalAsync", "SendAsync", "SendUniverseChatMessageAsync",
                                  "SendUniverseChatPresetAsync", "PromptJoinAsync"});
        add({"FriendsCallingService"}, {"StartCall"});
        add({"SocialService"}, {"InvokeIrisInvite", "PromptJoinAsync"});
        add({"MarketplaceService"},
            {"OpenScreenshotsFolder", "OpenVideosFolder", "OpenFileInWebBrowser", "OpenFolder", "RevealFileInFolder",
             "OpenWeChatAuthWindow", "PerformManagedUpdate", "RegisterUGCValidationFunction"});
        add({"ScriptProfilerService", "DataModel"}, {"DumpToFileAsync"});
        add({"ScriptContext", "DataModel"}, {"Run"});
        return out;
    }();
    return rules;
}

inline bool IsMatch(std::string_view functionName, std::string_view targetClass)
{
    const auto& rules = Rules();
    const std::string key = Lower(functionName);
    const auto it = rules.find(key);
    if (it == rules.end())
        return false;
    return it->second.count(Lower(targetClass)) != 0;
}
} // namespace SmartBlock
