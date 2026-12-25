// Application state, actions and input handling for the native Aurion V1 UI.
#pragma once
#include "theme.h"
#include "gfx.h"
#include "icons.h"
#include "config.hpp"
#include "injector.hpp"
#include "instance_client.hpp"
#include "log.hpp"
#include "roblox_console.hpp"
#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>
#include <unordered_map>
#include <unordered_set>
#include <cstdint>

enum class Page { Editor, Hub, Versions, Accounts, Settings };
enum class TabKind { Home, Script };
enum class Focus { None, Editor, ExplorerSearch, HubSearch, SettingsSearch, ThemeSearch, VersionsSearch, VersionsInput, AccountsSearch, ConsoleFilter };
enum class CursorKind { Arrow, Hand, IBeam };

enum Act {
    ActNone = 0,
    ActTitleMenu, ActToggleLayout, ActToggleActivity, ActToggleExplorer, ActToggleConsole, ActToggleStatus,
    ActWinMin, ActWinMax, ActWinClose,
    ActNavEditor, ActNavHub, ActNavVersions, ActNavAccounts, ActNavSettings, ActGoHome,
    ActExplorerSection, ActExplorerSearch, ActLibraryItem,
    ActHomeTab, ActTabSelect, ActTabClose, ActNewTab, ActNewScript,
    ActTbRun, ActTbClear, ActTbOpen, ActOpenFile, ActTbSave, ActSaveAs, ActTbCopy, ActCopyAll, ActCut, ActPaste,
    ActTbSnippets, ActSnippetItem, ActTbClients, ActTbLaunch, ActRunScript, ActClearOutput, ActCopyOutput, ActUndo, ActRedo, ActClearBuf,
    ActCloseCurrent, ActCloseAll, ActSelectAll, ActFullScreen, ActOpenLogs,
    ActHomeCard, ActHomeQuick, ActHomeDiscord, ActRecentItem, ActQuickAppearance,
    ActSettingsCategory, ActSettingsReset, ActSettingsSearch, ActSetToggle, ActSetSlider, ActSetChoice, ActSetAction, ActSetKeybind,
    ActThemeCard, ActAppearanceTab, ActAppearanceFilter, ActThemeSearch, ActThemeAction,
    ActHubSource, ActHubFilter, ActHubSort, ActHubFeaturedToggle, ActHubPlay, ActHubCopy, ActHubSearch, ActHubRefresh,
    ActVerTab, ActVerFilter, ActVerCheck, ActVerRefresh, ActVerKill, ActVerInput, ActVerDownload, ActVerPreset, ActVerSearch, ActVerGetIt,
    ActAccMulti, ActAccRefresh, ActAccAdd, ActAccSearch, ActAccFilter, ActAccSort, ActAccUse, ActAccRemove,
    ActPopupItem, ActAbout, ActDiscord,
    // Loader integration
    ActLoaderProcess, ActLoaderInstance, ActLoaderRefresh,
    ActLoaderInject, ActLoaderInjectAt, ActLoaderPing, ActLoaderToggleAll, ActLoaderFollow, ActLoaderInsertRecent,
    ActRobloxDownload, ActRobloxLaunch, ActRobloxClose, ActRobloxDelete, ActScriptHub,
    ActInstanceMenu, ActConsoleSearch, ActAutoToggle,
    ActConfirmCancel, ActConfirmDiscard, ActConfirmSave, ActStartupOk, ActStartupJoin, ActStartupCopy,
    ActExcludeAv, ActExplorerFile, ActExplorerFolder,
    ActWinPortrait, ActWinLandscape
};

struct Hit {
    int action = 0;
    int arg = 0;
    RectF r{};
};

struct Tab {
    TabKind kind = TabKind::Script;
    std::wstring title;
    std::wstring path;
    std::vector<std::wstring> lines{ L"" };
    int caretLine = 0;
    int caretCol = 0;
    int anchorLine = 0;
    int anchorCol = 0;
    bool hasSel = false;
    int scrollLine = 0;
    bool dirty = false;
    std::string autosaveSnapshot;
    ULONGLONG autosaveMtime = 0;
    ULONGLONG autosaveSize = ~0ULL;
    ULONGLONG lastAutosaveTick = 0;
    struct Snap {
        std::vector<std::wstring> lines;
        int line = 0;
        int col = 0;
    };
    std::vector<Snap> undo;
    std::vector<Snap> redo;
};

enum class SetType { Toggle, Slider, Choice, Action, Keybind };

struct SetRow {
    std::wstring id;
    std::wstring label;
    std::wstring desc;
    SetType type = SetType::Toggle;
    int minV = 0;
    int maxV = 100;
    int step = 1;
    std::wstring suffix;
    std::vector<std::wstring> choices;
    std::wstring key;
};

struct SetCategory {
    std::wstring name;
    std::wstring title;
    std::wstring subtitle;
    Icon icon = Icon::Gear;
    std::vector<SetRow> rows;
};

struct HubScript {
    std::string id;
    std::wstring source;
    std::wstring title;
    std::wstring sourceTag;
    int views = 0;
    int likes = 0;
    bool key = false;
    bool verified = false;
    bool patched = false;
    bool featured = false;
    int art = 0;
    int age = 0;
    std::wstring imageUrl;
    std::wstring imagePath;
    bool thumbRequested = false;
    std::vector<std::wstring> lines;
};

struct HubThumbJob {
    int generation = 0;
    std::string id;
    std::wstring imageUrl;
    std::wstring cachePath;
};

struct MenuEntry {
    std::wstring label;
    std::wstring shortcut;
    int action = 0;
    int arg = 0;
    bool enabled = true;
    bool separator = false;
    bool checked = false;
    Icon icon = Icon::File;
    bool hasIcon = false;
};

struct SnippetDef {
    std::wstring name;
    std::wstring code;
};

struct ThemeDef {
    std::wstring name;
    unsigned bg1 = 0x121212, bg2 = 0x1E1E1E;
    unsigned panel = 0x0E0E0E;
    unsigned sidebarText = 0x8A8A8A;
    unsigned code[4] = { 0xC586C0, 0x569CD6, 0xCE9178, 0x6A9955 };
    unsigned accent = 0xF2F2F2;
    bool light = false;
    bool animated = true;
    int cat = 0;   // 0 Normal, 1 Content Creator, 2 Misc
};

struct RecentItem {
    std::wstring title;
    std::wstring path;
};

struct AccountEntry {
    std::wstring name;
    std::wstring id;
    std::wstring note;
    uint64_t lastUsed = 0;
};

struct App {
    // ---- window ----
    HWND hwnd = nullptr;
    float winW = 1000.0f / Metrics::UiScale;
    float winH = 650.0f / Metrics::UiScale;
    float dpi = 96.0f;
    bool draggingEditor = false;
    int appearanceFilter = 0;      // 0 All, 1 Normal, 2 Content Creator, 3 Misc, 4 Custom
    std::wstring themeSearch;
    int verSideSelItem = 0;        // 0 All launchers, 1 All versions, 2 Patched, 3 Not patched
    bool verSideAllLaunchers = true;
    bool explorerSearchFocus = false;
    float editorFontSize = 14.0f;

    // ---- navigation ----
    Page page = Page::Editor;
    bool showHome = false;          // editor page is showing the Home tab instead of a script
    std::vector<Tab> tabs;
    int activeTab = 0;
    bool restoringSession = false;
    int nextScriptNumber = 1;

    // ---- shell ----
    bool showActivityBar = true;
    bool showExplorer = true;
    bool showStatusBar = false;
    std::vector<std::wstring> installedVersions;

    // ---- explorer ----
    bool libOpen = false;
    bool scriptsOpen = false;
    bool workspaceOpen = false;
    bool autoOpen = false;
    std::wstring explorerSearch;

    // ---- search / inputs ----
    std::wstring hubSearch;
    std::wstring settingsSearch;
    std::wstring versionsSearch;
    std::wstring versionsInput;
    std::wstring accountsSearch;

    // ---- focus / input ----
    Focus focus = Focus::None;
    bool caretVisible = true;
    uint64_t caretResetTick = 0;
    int caretBlinkPhase = -1;
    float mx = -1.0f, my = -1.0f;
    bool mouseDown = false;
    CursorKind cursor = CursorKind::Arrow;

    // ---- frame hit data ----
    std::vector<Hit> hits;
    RectF lastHitRect{};
    std::vector<RectF> iBeamRects;
    std::vector<RectF> menuButtonRects;
    RectF snippetsButtonRect{};
    RectF stageRect{};       // editor stage / welcome area
    RectF editorArea{};      // text area inside editor
    RectF hubContentRect{};
    RectF settingsContentRect{};
    RectF accContentRect{};
    float welcomeMaxScroll = 0.0f;
    float settingsMaxScroll = 0.0f;
    float hubMaxScroll = 0.0f;
    float verListScroll = 0.0f;
    float verListMaxScroll = 0.0f;
    RectF verListArea{};
    float accListScroll = 0.0f;
    float accListMaxScroll = 0.0f;
    RectF accListArea{};
    std::vector<int> overflowTabIndices;
    RectF tabOverflowRect{};
    std::wstring navTipText;
    float navTipY = 0.0f;

    // ---- editor metrics (computed in render) ----
    float edLineH = 21.0f;
    float edCharW = 8.4f;
    float edTextX = 0.0f;
    float edTextTop = 0.0f;
    int edVisibleLines = 20;

    // ---- home ----
    float welcomeScroll = 0.0f;
    std::vector<RecentItem> recent;

    // ---- hub ----
    std::vector<HubScript> hub;
    std::mutex hubMutex;
    std::atomic<bool> hubLoaded{false};
    std::atomic<bool> hubLoading{false};
    std::atomic<bool> hubStop{false};
    std::thread hubFetchThread;
    std::atomic<int> hubTotalTarget{0};
    std::atomic<bool> hubReloadPending{false};
    std::atomic<unsigned long long> hubLastFailTick{0};
    std::atomic<int> hubGeneration{0};
    std::thread hubThumbThread;
    std::mutex hubThumbMutex;
    std::condition_variable hubThumbCv;
    std::deque<HubThumbJob> hubThumbQueue;
    std::atomic<bool> hubThumbStop{false};
    int hubSource = 1;             // 0 Saved, 1 Rscripts, 2 ScriptBlox, 3 RobloxScripts, 4 HaxHell
    bool hubVerifiedOnly = false;
    bool hubNoKey = false;
    bool hubNotPatched = false;
    int hubSort = 0;               // 0 Latest, 1 Views, 2 Likes
    bool hubFeaturedOpen = true;
    float hubScroll = 0.0f;
    // Cached catalog view. Refiltering/sorting 10k ScriptBlox entries every
    // frame made scrolling stutter while the background prefetch merged pages;
    // the cache only rebuilds when the catalog or a view input changes.
    uint64_t hubCatalogVersion = 0;
    uint64_t hubCountsVersion = ~0ULL;
    int hubSourceCounts[5] = {};
    uint64_t hubListVersion = ~0ULL;
    int hubListSource = -1;
    int hubListSort = -1;
    int hubListFilterBits = -1;
    std::wstring hubListSearchValue;
    std::vector<int> hubListCache;
    std::vector<int> hubFeaturedCache;
    std::vector<int> hubRestCache;

    // ---- versions ----
    int verTab = 0;                // 0 Versions, 1 Launchers
    int verSideSel = 0;            // index of highlighted sidebar item
    bool verRunning = false;
    bool verLatest = false;

    // ---- accounts ----
    int accFilter = 0;
    int accSort = 0;
    bool multiInstance = false;
    std::vector<AccountEntry> accounts;
    std::wstring activeAccount;
    int accNextNumber = 1;

    // ---- settings ----
    std::vector<SetCategory> categories;
    std::vector<SetRow> settingsRows;   // currently displayed rows
    std::unordered_map<std::wstring, bool> toggles;
    std::unordered_map<std::wstring, int> numbers;
    std::unordered_map<std::wstring, RectF> sliderTracks;
    std::unordered_map<std::wstring, std::wstring> actionValues;
    std::wstring settingsCategory = L"General";
    std::wstring appearanceTab = L"Themes";
    std::wstring editorFont = L"IBM Plex Mono";
    std::wstring selectedTheme = L"Aurion V1";
    float settingsScroll = 0.0f;
    bool settingsBack = false;          // search results active
    std::wstring dragSliderId;
    RectF dragTrack{};
    std::vector<ThemeDef> themes;

    // ---- popups ----
    int openMenu = -1;
    int popupSel = -1;
    std::vector<MenuEntry> popup;
    RectF popupRect{};
    bool snippetsOpen = false;
    RectF snippetsRect{};
    std::vector<SnippetDef> snippets;

    // ---- toast ----
    std::wstring toastText;
    uint64_t toastUntil = 0;

    // ---- loader backend ----
    struct LoaderShared {
        LogSink log;
        std::atomic<bool> busy{false};
        std::atomic<int> busyKind{0};         // 0 none, 1 inject, 2 execute, 3 ping, 4 legacy, 5 staging, 6 cleaning, 7 roblox download, 8 roblox extract, 9 roblox delete
        std::atomic<int> lastInjectState{-1}; // -1 none, 0 failed, 1 ok
        std::atomic<bool> robloxInstalled{false}; // cached RobloxPlayerBeta.exe detection for the Download/Delete chip
        std::mutex messageMutex;
        std::string lastInjectMessage;
        std::atomic<int> avExcludeState{0}; // 0 idle, 1 running, 2 ok, 3 failed
        std::mutex avMutex;
        std::string avExcludeMessage;
        // Background enumeration handoff: the refresh worker stores fresh
        // process/instance/install snapshots here; the UI thread applies
        // them in PollLoader instead of scanning on the message loop.
        std::atomic<bool> refreshRunning{false};
        std::atomic<uint64_t> refreshGeneration{0};
        std::atomic<ULONGLONG> refreshStartedTick{0};
        std::mutex refreshMutex;
        std::vector<RobloxProcess> refreshedProcesses;
        std::vector<InstanceRecord> refreshedInstances;
        std::wstring refreshedRobloxExe;
        bool refreshReady = false;
    };
    std::shared_ptr<LoaderShared> shared;
    LoaderConfig config;
    std::vector<RobloxProcess> processes;
    uint32_t selectedPid = 0;
    std::vector<InstanceRecord> instances;
    std::unordered_set<std::string> selectedInstances;
    std::unordered_map<std::string, uint32_t> knownInstances;
    uint32_t pendingSelectPid = 0;
    uint64_t pendingSelectUntil = 0;
    bool targetAll = false;
    uint64_t nextRefreshTick = 0;
    RobloxConsoleTailer robloxConsole;
    uint64_t nextConsolePollTick = 0;
    std::shared_ptr<const std::vector<LogEntry>> logView;
    size_t logRevision = 0;
    bool autoScrollLog = true;
    bool loaderBusyShown = false;
    int lastInjectStateShown = -1;
    std::atomic<bool> discordRpcStop{false};
    std::thread discordRpcThread;
    HANDLE discordPipe = nullptr;
    std::mutex discordStateMutex;
    std::string discordUser;
    std::string discordState = "Aurion V1 Loader";
    bool wsaStarted = false;
    uint64_t lastProcessClickTick = 0;
    int lastProcessClickArg = -1;

    // ---- loader panel geometry (computed in render) ----
    bool showConsole = true;
    std::wstring consoleFilter;
    float consoleScroll = 0.0f;
    float consoleMaxScroll = 0.0f;
    float sidebarScroll = 0.0f;
    float sidebarMaxScroll = 0.0f;
    RectF sidebarScrollArea{};
    RectF consoleArea{};

    // ---- startup notice (join Discord) ----
    bool startupPopup = true;
    uint64_t startupCopiedUntil = 0;

    // ---- startup animation / background animation ----
    uint64_t startupAnimStart = 0;
    bool startupAnimDone = false;
    uint64_t backgroundAnimStart = 0;
    bool noelTheme = false;
    bool forceQuit = false;          // tray Exit bypasses the tray-hide close path

    // ---- settings / explorer helpers ----
    std::vector<std::wstring> explorerFiles; // paths in display order for ActExplorerFile
    bool avExcludeBusy = false;
    int avExcludeSeen = 0;

    // ---- unsaved-changes modal ----
    enum class ConfirmKind { None, OpenFile, ClearScript, CloseTab, CloseAll, CloseApp };
    ConfirmKind confirmKind = ConfirmKind::None;
    int confirmArg = -1;

    // ---- lifecycle ----
    void Init(HWND h);
    void Invalidate();

    // ---- loader backend (loader.cpp) ----
    void LoaderInit(HWND h);
    void LoaderShutdown();
    void PollLoader();
    bool LoaderNeedsPaint() const;
    bool HandleCloseRequest();
    void RefreshProcesses();
    void RefreshInstances();
    void KickRefreshWorker();
    bool ApplyRefreshResults();
    void ApplyProcessSnapshot(std::vector<RobloxProcess> fresh, std::wstring robloxExe);
    void ApplyInstanceSnapshot(std::vector<InstanceRecord> fresh);
    bool IsPidInjected(uint32_t pid) const;
    void StartInject(uint32_t pid);
    void StartExecute();
    bool StartExecuteText(const std::wstring& script, bool fromEditor);
    void StartRobloxDownload();
    void StartRobloxLaunch();
    void StartRobloxClose();
    void StartRobloxDelete();
    bool RobloxInstalled() const { return shared && shared->robloxInstalled.load(); }
    void StartDiscordRpc();
    void StopDiscordRpc();
    void DiscordRpcLoop(std::shared_ptr<LoaderShared> state);
    void StartHubFetch(bool force = false);
    void StopHubFetch();
    void HubThumbWorker();
    void QueueHubThumbnails(const std::vector<int>& indices);
    std::wstring RobloxExePath() const;
    void StartPing();
    std::wstring BusyText() const;
    std::string LastInjectMessage() const;
    bool OpenScriptFromDialog();
    bool SaveTab(size_t index, bool saveAs);
    bool SaveActiveScript(bool saveAs);
    bool SaveAllDirty();
    bool AnyDirty() const;
    void ClearActiveScript();
    void PromptConfirm(ConfirmKind kind, int arg);
    void ResolveConfirm(int choice); // 0 cancel, 1 discard, 2 save
    void CloseTabNow(int index);
    void CloseAllNow();
    void SaveTabSession();
    bool RestoreTabSession();
    bool AutosaveDirtyTabs(bool force = false);
    void RefreshNow();
    void ToggleConsole();
    void ClearOutput();
    void CopyOutput();
    void AddRecentForPath(const std::wstring& title, const std::wstring& path);

    // ---- loader UI (ui_shell.cpp) ----
    void RenderConsole(Gfx& g);
    void RenderConfirmModal(Gfx& g);
    void RenderStartupPopup(Gfx& g);
    void RenderStartupAnimation(Gfx& g);
    bool StartupAnimating() const;
    void FinishStartupAnimation();
    bool BackgroundAnimating() const;
    void StartExcludeFromAntivirus();
    void OpenExplorerFile(int index);
    void PersistSettings();
    void LoadPersistedSettings();
    void ApplyLanguageConfig();
    void ApplyStartWithWindows(bool enabled);

    // ---- helpers ----
    Tab& ActiveTab() { return tabs[activeTab]; }
    const Tab& ActiveTab() const { return tabs[activeTab]; }
    bool ActiveIsScript() const {
        return activeTab >= 0 && activeTab < static_cast<int>(tabs.size()) &&
               tabs[static_cast<size_t>(activeTab)].kind == TabKind::Script;
    }
    int HomeTabIndex() const;
    void AddHit(int action, int arg, const RectF& r);
    int HitAt(float x, float y) const;
    bool Hover(const RectF& r) const { return InRect(r, mx, my); }
    void Toast(const std::wstring& text);
    void RebuildSettingsRows();
    void ApplyThemePalette(const ThemeDef& th);
    void RefreshInstalledVersions();
    bool IsRobloxVersionDetected(const std::wstring& version) const;
    void RefreshAccountState();
    std::vector<int> FilteredAccounts() const;
    std::vector<std::wstring> FilteredVersions() const;
    std::wstring SerializeAccounts() const;
    void ParseAccounts(const std::wstring& data);
    void PersistAccounts();
    bool IsOn(const std::wstring& id) const;
    int Num(const std::wstring& id) const;
    std::wstring ValueText(const SetRow& row) const;
    std::wstring& FocusText();
    void ResetCaretBlink();
    std::vector<MenuEntry> BuildMenu(int index) const;

    // ---- rendering (ui_shell.cpp / ui_home.cpp / ui_pages.cpp) ----
    void Render(Gfx& g);
    void RenderTitleBar(Gfx& g);
    void RenderActivityBar(Gfx& g);
    void RenderStatusBar(Gfx& g);
    void RenderExplorerSidebar(Gfx& g);
    void RenderTabsAndToolbar(Gfx& g);
    void RenderCrumbBar(Gfx& g);
    void RenderWelcome(Gfx& g);
    void RenderEditor(Gfx& g);
    void RenderHub(Gfx& g);
    void RenderVersions(Gfx& g);
    void RenderAccounts(Gfx& g);
    void RenderSettings(Gfx& g);
    void RenderPopups(Gfx& g);
    void RenderInstanceMenu(Gfx& g);
    void RenderToast(Gfx& g);
    void RenderBackground(Gfx& g);

    // ---- input ----
    void OnMouseMove(float x, float y);
    void OnMouseDown(float x, float y);
    void OnMouseUp();
    void OnMouseLeave();
    void OnWheel(float x, float y, float delta);
    void OnChar(wchar_t ch);
    void OnKeyDown(int vk, bool ctrl, bool shift, bool alt);
    void UpdateCursor();
    void SetFocus(Focus f);

    // ---- actions ----
    void Do(int action, int arg);
    void ResizeWindowDip(float dipW, float dipH);
    void GoPage(Page p);
    void OpenMenu(int index);
    void ClosePopups();

    // ---- editor ----
    void NewScript(const std::wstring& title = L"", const std::wstring& content = L"", const std::wstring& path = L"");
    void OpenLibraryItem(int index);
    void OpenFileDialog();
    void SaveActive(bool saveAs);
    void CloseTab(int index);
    void CloseAllScripts();
    void ClearActive();
    void CopyActive();
    void CutActive();
    void PasteActive();
    void UndoActive();
    void RedoActive();
    void RunActive();
    const SetRow* FindRow(const std::wstring& id) const;
    void InsertText(const std::wstring& text);
    void SetCaretFromPoint(float x, float y);
    void EnsureCaretVisible();
    void PushUndo(Tab& t);
    void AddRecent(const std::wstring& title, const std::wstring& path);
    bool LoadFile(const std::wstring& path, std::wstring& content);
    bool SaveFile(const std::wstring& path, const std::wstring& content);
    void HubPlay(int hubIndex);
    void HubCopyScript(int hubIndex);
    void ApplySliderX(float x);
};

extern const wchar_t* const kLibraryNames[4];
bool ContainsStr(const std::wstring& hay, const std::wstring& needle);

inline float AppBottom(const App& a) { return a.winH - (a.showStatusBar ? Metrics::StatusH : 0.0f); }
inline float AppLeft(const App& a) { return a.showActivityBar ? Metrics::ActivityW : 0.0f; }
inline float EditorMainX(const App& a) { return AppLeft(a) + (a.IsOn(L"showScriptExplorer") ? Metrics::SidebarW : 0.0f); }
inline float SidebarRight(const App& a) { return a.showHome || a.page == Page::Editor ? EditorMainX(a) : AppLeft(a); }
inline float ConsoleH(const App& a) {
    if (!a.showConsole || a.page != Page::Editor) return 0.0f;
    return std::clamp(a.winH * 0.24f, 132.0f, 220.0f);
}
inline float EditorBottom(const App& a) { return AppBottom(a) - ConsoleH(a); }
