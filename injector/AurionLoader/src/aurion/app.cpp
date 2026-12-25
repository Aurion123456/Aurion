#include "app.h"
#include "install_layout.hpp"
#include "localization.hpp"
#include "music.hpp"
#include "stylized_cursor.hpp"
#include "text_util.hpp"
#include <windows.h>
#include <commdlg.h>
#include <shellapi.h>
#include <algorithm>
#include <cwctype>
#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <nlohmann/json.hpp>

namespace {

std::wstring Lower(std::wstring s) {
    for (auto& ch : s) ch = static_cast<wchar_t>(std::towlower(ch));
    return s;
}

Color MixColor(Color a, Color b, float t) {
    t = std::clamp(t, 0.0f, 1.0f);
    return Color{ a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t,
                  a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t };
}

std::wstring SanitizeAccountField(std::wstring value) {
    for (wchar_t& ch : value) {
        if (ch == L'|' || ch == L';' || ch == L'\r' || ch == L'\n') ch = L' ';
    }
    return value;
}

std::vector<std::wstring> SplitFields(const std::wstring& text, wchar_t sep) {
    std::vector<std::wstring> out;
    size_t start = 0;
    for (;;) {
        const size_t pos = text.find(sep, start);
        out.push_back(text.substr(start, pos == std::wstring::npos ? std::wstring::npos : pos - start));
        if (pos == std::wstring::npos) break;
        start = pos + 1;
    }
    return out;
}

bool VersionRunning(const App& app, const std::wstring& version) {
    std::wstring hash = version;
    if (hash.rfind(L"version-", 0) == 0) hash = hash.substr(8);
    for (const RobloxProcess& p : app.processes) {
        if (p.versionHash == hash) return true;
    }
    return false;
}

bool AccountRunning(const App& app, const AccountEntry& account) {
    return !app.processes.empty() && account.name == app.activeAccount;
}

bool ContainsI(const std::wstring& hay, const std::wstring& needle) {
    if (needle.empty()) return true;
    return Lower(hay).find(Lower(needle)) != std::wstring::npos;
}

SetRow Tog(std::wstring id, std::wstring label, std::wstring desc, bool def) {
    SetRow r; r.id = std::move(id); r.label = std::move(label); r.desc = std::move(desc);
    r.type = SetType::Toggle; r.minV = def ? 1 : 0; return r;
}
SetRow Sld(std::wstring id, std::wstring label, std::wstring desc, int lo, int hi, int step, int def, std::wstring suffix) {
    SetRow r; r.id = std::move(id); r.label = std::move(label); r.desc = std::move(desc);
    r.type = SetType::Slider; r.minV = lo; r.maxV = hi; r.step = step; r.suffix = std::move(suffix);
    r.step = step; r.minV = lo; r.maxV = hi;
    r.key = std::to_wstring(def); // default stored temporarily
    return r;
}
SetRow Chc(std::wstring id, std::wstring label, std::wstring desc, std::vector<std::wstring> choices, int def) {
    SetRow r; r.id = std::move(id); r.label = std::move(label); r.desc = std::move(desc);
    r.type = SetType::Choice; r.choices = std::move(choices); r.minV = def; return r;
}
SetRow ActR(std::wstring id, std::wstring label, std::wstring desc, std::wstring value) {
    SetRow r; r.id = std::move(id); r.label = std::move(label); r.desc = std::move(desc);
    r.type = SetType::Action; r.key = std::move(value); return r;
}
SetRow KeyR(std::wstring id, std::wstring label, std::wstring desc, std::wstring key) {
    SetRow r; r.id = std::move(id); r.label = std::move(label); r.desc = std::move(desc);
    r.type = SetType::Keybind; r.key = std::move(key); return r;
}

std::vector<SetRow> AppearanceRows(const std::wstring& tab) {
    if (tab == L"Background") {
        return {
            Tog(L"bgEnable", L"Show background", L"Paint the soft radial backdrop behind the interface.", true),
            Tog(L"bgAnimated", L"Animate background", L"Slowly drift the light glows while Aurion V1 is focused.", true),
            Sld(L"bgIntensity", L"Glow intensity", L"Opacity of the radial light layers.", 10, 100, 5, 70, L" %"),
            Tog(L"bgTexture", L"Logo watermark", L"Blend the faint Aurion V1 mark into the backdrop.", true),
        };
    }
    if (tab == L"Effects") {
        return {
            Tog(L"fxGlow", L"Edge glow", L"Add a subtle rim light along the top of the window.", true),
            Tog(L"fxVignette", L"Vignette", L"Darken the outer edges of the app for focus.", true),
            Tog(L"fxNoise", L"Film grain", L"Overlay a very light monochrome noise texture.", false),
            Sld(L"fxRadius", L"Glow size", L"How far the haze spreads across the window.", 40, 140, 5, 100, L" %"),
        };
    }
    return {
        Tog(L"musicEnable", L"Background music", L"Play the selected Aurion V1 soundtrack on loop.", false),
        Sld(L"musicVolume", L"Volume", L"Playback level for the background music.", 0, 100, 5, 45, L" %"),
        Tog(L"musicFocus", L"Mute when unfocused", L"Pause the soundtrack while another window is active.", true),
    };
}

void AddCategory(App& a, std::wstring name, std::wstring subtitle, Icon icon, std::vector<SetRow> rows) {
    SetCategory c; c.name = name; c.title = name; c.subtitle = std::move(subtitle); c.icon = icon; c.rows = std::move(rows);
    a.categories.push_back(std::move(c));
}

void StoreDefaults(App& a, const std::vector<SetRow>& rows) {
    for (auto& r : rows) {
        switch (r.type) {
        case SetType::Toggle: a.toggles[r.id] = (r.minV != 0); break;
        case SetType::Slider: a.numbers[r.id] = _wtoi(r.key.c_str()); break;
        case SetType::Choice: a.numbers[r.id] = r.minV; break;
        case SetType::Action: a.actionValues[r.id] = r.key; break;
        case SetType::Keybind: break;
        }
    }
}

std::wstring JoinLines(const std::vector<std::wstring>& lines) {
    std::wstring out;
    for (size_t i = 0; i < lines.size(); ++i) {
        if (i) out += L"\r\n";
        out += lines[i];
    }
    return out;
}

void SplitLines(const std::wstring& text, std::vector<std::wstring>& out) {
    out.clear();
    std::wstring cur;
    for (wchar_t ch : text) {
        if (ch == L'\r') continue;
        if (ch == L'\n') { out.push_back(cur); cur.clear(); }
        else cur.push_back(ch);
    }
    out.push_back(cur);
    if (out.empty()) out.push_back(L"");
}

bool SetClipboardText(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return false;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL mem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!mem) { CloseClipboard(); return false; }
    void* dst = GlobalLock(mem);
    if (dst) { memcpy(dst, text.c_str(), bytes); GlobalUnlock(mem); }
    if (!SetClipboardData(CF_UNICODETEXT, mem)) { GlobalFree(mem); CloseClipboard(); return false; }
    CloseClipboard();
    return true;
}

std::wstring GetClipboardText(HWND hwnd) {
    std::wstring out;
    if (!OpenClipboard(hwnd)) return out;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* p = static_cast<const wchar_t*>(GlobalLock(h));
        if (p) { out = p; GlobalUnlock(h); }
    }
    CloseClipboard();
    return out;
}

// ---------- editor selection helpers ----------

void NormalizeSel(const Tab& t, int& sl, int& sc, int& el, int& ec) {
    sl = t.anchorLine; sc = t.anchorCol; el = t.caretLine; ec = t.caretCol;
    if (el < sl || (el == sl && ec < sc)) { std::swap(sl, el); std::swap(sc, ec); }
}

bool HasSelection(const Tab& t) {
    return t.hasSel && (t.caretLine != t.anchorLine || t.caretCol != t.anchorCol);
}

int LineLen(const std::wstring& s) { return static_cast<int>(s.size()); }

void ClearSelection(Tab& t) { t.hasSel = false; t.anchorLine = t.caretLine; t.anchorCol = t.caretCol; }

bool DeleteSelection(Tab& t) {
    if (!HasSelection(t)) { ClearSelection(t); return false; }
    int sl, sc, el, ec;
    NormalizeSel(t, sl, sc, el, ec);
    std::wstring merged = t.lines[sl].substr(0, static_cast<size_t>(sc)) + t.lines[el].substr(static_cast<size_t>(ec));
    t.lines.erase(t.lines.begin() + sl, t.lines.begin() + el + 1);
    t.lines.insert(t.lines.begin() + sl, merged);
    t.caretLine = sl; t.caretCol = sc;
    ClearSelection(t);
    return true;
}

std::wstring SelectionText(const Tab& t) {
    if (!HasSelection(t)) return L"";
    int sl, sc, el, ec;
    NormalizeSel(t, sl, sc, el, ec);
    if (sl == el) return t.lines[sl].substr(static_cast<size_t>(sc), static_cast<size_t>(ec - sc));
    std::wstring out = t.lines[sl].substr(static_cast<size_t>(sc));
    for (int i = sl + 1; i < el; ++i) { out += L"\r\n"; out += t.lines[i]; }
    out += L"\r\n";
    out += t.lines[el].substr(0, static_cast<size_t>(ec));
    return out;
}

struct LibraryDef { const wchar_t* name; const wchar_t* source; };
const LibraryDef kLibrary[] = {
    { L"Infinite Yield", L"-- Infinite Yield\n-- Feature-rich admin script for Roblox.\n\nlocal repo = \"https://raw.githubusercontent.com/EdgeIY/infiniteyield/master/source\"\nlocal ok, err = pcall(function()\n    loadstring(game:HttpGet(repo))()\nend)\n\nif not ok then\n    warn(\"[Infinite Yield] failed to load: \" .. tostring(err))\nend\n" },
    { L"Dex Explorer", L"-- Dex Explorer\n-- Runtime instance tree explorer.\n\nlocal Dex = loadstring(game:HttpGet(\"https://raw.githubusercontent.com/infyiff/backup/main/dex.lua\"))()\n\nDex:SetIcon(\"rbxassetid://7734031692\")\n\nlocal root = game:GetService(\"CoreGui\")\nif not root:FindFirstChild(\"Dex\") then\n    Dex:BuildGui()\nend\n\nprint(\"Dex ready: \" .. tostring(Dex.Version))\n" },
    { L"SimpleSpy", L"-- SimpleSpy\n-- Logs and replays incoming and outgoing RemoteEvents.\n\nlocal SimpleSpy = loadstring(game:HttpGet(\"https://raw.githubusercontent.com/1201for/Very-vulnerable/main/SimpleSpy.lua\"))()\n\nSimpleSpy:Init()\n\nlocal function hook(remote)\n    if remote:IsA(\"RemoteEvent\") or remote:IsA(\"RemoteFunction\") then\n        SimpleSpy:HookRemote(remote)\n    end\nend\n\nfor _, obj in ipairs(game:GetDescendants()) do\n    hook(obj)\nend\n" },
    { L"Hydroxide", L"-- Hydroxide\n-- Lightweight Lua runtime with a small utility library.\n\nlocal Hydroxide = loadstring(game:HttpGet(\"https://raw.githubusercontent.com/Upbolt/Hydroxide/master/Hydroxide.lua\"))()\n\nlocal http = Hydroxide.Http\nlocal util = Hydroxide.Util\n\nlocal res = http.Get(\"https://example.com/health\")\nprint(util.Format(\"status: %d, length: %d\", res.StatusCode, #res.Body))\n" },
};

void BuildMenus(App& a, int index, std::vector<MenuEntry>& m);

} // namespace

const wchar_t* const kLibraryNames[4] = { L"Infinite Yield", L"Dex Explorer", L"SimpleSpy", L"Hydroxide" };
bool ContainsStr(const std::wstring& hay, const std::wstring& needle) { return ContainsI(hay, needle); }

// =====================================================================
// Init
// =====================================================================

void App::Init(HWND h) {
    hwnd = h;
    tabs.clear();
    activeTab = 0;
    nextScriptNumber = 1;

    AddCategory(*this, L"General", L"Core app behavior, startup, performance.", Icon::Sliders, {
        Tog(L"autoExecutePrimary", L"Auto-execute primary script", L"Offer to run your primary script.", false),
        Tog(L"alwaysOnTop", L"Always on top", L"Keep Aurion V1 above other windows.", false),
        Tog(L"capturePrivacy", L"Capture privacy", L"Hide Aurion V1 in captures.", false),
        Tog(L"discordRpc", L"Discord Rich Presence", L"Show \"Using Aurion V1\" on your Discord profile.", true),
        Tog(L"autoOpenConsole", L"Auto-open console on output", L"Show console on new output.", true),
        Sld(L"maxConsoleLines", L"Max console lines", L"Trim oldest lines when exceeded.", 100, 5000, 100, 500, L" lines"),
        Tog(L"hardwareAcceleration", L"Hardware acceleration", L"Use the GPU for rendering.", true),
        Tog(L"unlockFps", L"Unlock FPS", L"Let Aurion V1 set Roblox's frame-rate cap, including above 240. Off leaves Roblox's own setting alone.", false),
        Sld(L"fpsCap", L"FPS cap", L"Roblox's frame-rate cap while Unlock FPS is on. All the way right is unlimited.", 30, 480, 10, 240, L" fps"),
        ActR(L"excludeAv", L"Exclude Aurion from the anti-virus", L"Add the Aurion folder to Windows Defender exclusions (asks for administrator approval).", L"Exclude"),
    });

    AddCategory(*this, L"Client", L"Roblox client attachment and execution behavior.", Icon::Plug, {
        Tog(L"multiInstance", L"Multi-instance", L"Allow multiple Roblox clients to run side by side.", false),
        Tog(L"autoAttach", L"Auto-attach on launch", L"Inject Aurion V1 as soon as a Roblox client starts.", true),
        Tog(L"executeOnJoin", L"Execute on join", L"Run the primary script after a place finishes loading.", false),
        Tog(L"blockUpdates", L"Block Roblox updates", L"Keep the installed Roblox build from updating.", false),
        Tog(L"clientOverlay", L"Show attach notifications", L"Display a toast when a client attaches or detaches.", true),
    });

    AddCategory(*this, L"Decompiler", L"Bytecode decompilation and pretty printing.", Icon::Roller, {
        Tog(L"prettyPrint", L"Pretty print output", L"Format decompiled Lua before showing it.", true),
        Tog(L"decompileComments", L"Include comments", L"Keep comments when the bytecode allows.", false),
        Tog(L"resolveNames", L"Resolve service names", L"Map common globals to readable service names.", true),
        Sld(L"decompileDepth", L"Decompile depth", L"Maximum nested function depth to expand.", 1, 10, 1, 4, L" levels"),
        Tog(L"decompileCache", L"Cache decompiled scripts", L"Reuse results for scripts that were already opened.", true),
    });

    AddCategory(*this, L"Editor", L"Script editor appearance and behavior.", Icon::CodeCircle, {
        Tog(L"showScriptExplorer", L"Show script explorer", L"Display the file explorer sidebar.", true),
        Tog(L"showLibraryFolder", L"Show Library folder", L"List bundled library scripts in the explorer.", true),
        Tog(L"showScriptsFolder", L"Show Scripts folder", L"List saved scripts in the explorer.", true),
        Tog(L"showWorkspaceFolder", L"Show Workspace folder", L"List the active workspace in the explorer.", true),
        Tog(L"showAutoExecuteFolder", L"Show Auto Execute folder", L"List scripts that run when a client attaches.", true),
        Chc(L"editorFontFamily", L"Font family", L"Typeface used in the script editor.", { L"IBM Plex Mono", L"Cascadia Mono", L"Consolas" }, 0),
        Sld(L"editorFontSize", L"Font size", L"Text size in the script editor.", 10, 28, 1, 14, L" px"),
        Sld(L"tabSize", L"Tab size", L"Spaces inserted when pressing Tab.", 1, 8, 1, 4, L" spaces"),
        Tog(L"fontLigatures", L"Font ligatures", L"Render combined glyphs like => and !=.", true),
    });

    AddCategory(*this, L"Appearance", L"Theme, colors, and visual settings.", Icon::Palette, {});

    AddCategory(*this, L"Custom CSS", L"Personalize the interface with your own stylesheet.", Icon::FilePen, {
        Tog(L"enableCustomCss", L"Enable custom CSS", L"Load the stylesheet from the Aurion V1 folder on startup.", false),
        Tog(L"cssReload", L"Reload on save", L"Apply edits without restarting Aurion V1.", true),
        Tog(L"cssRemote", L"Allow remote imports", L"@import rules pointing at http(s) URLs.", false),
        ActR(L"cssFile", L"Stylesheet path", L"Located inside the Aurion V1 root folder.", AurionInstall::CustomCssPath()),
    });

    AddCategory(*this, L"MCP server", L"Expose Aurion V1 tools to external MCP clients.", Icon::Server, {
        Tog(L"mcpEnable", L"Enable MCP server", L"Let external tools query Aurion V1 over HTTP.", false),
        Sld(L"mcpPort", L"Port", L"Local port for the MCP endpoint.", 3000, 9000, 1, 8765, L""),
        Tog(L"mcpReadOnly", L"Read-only mode", L"Expose inspection tools only; block execution.", true),
        Chc(L"mcpBind", L"Bind address", L"Network interface the server listens on.", { L"127.0.0.1", L"0.0.0.0" }, 0),
    });

    AddCategory(*this, L"Keybinds", L"Keyboard shortcuts for common actions.", Icon::Keyboard, {
        KeyR(L"keyRun", L"Run script", L"Execute the active editor tab.", L"F5"),
        KeyR(L"keyOpen", L"Open file", L"Open a script from disk.", L"Ctrl+O"),
        KeyR(L"keySave", L"Save file", L"Write the active script to disk.", L"Ctrl+S"),
        KeyR(L"keySaveAs", L"Save as", L"Write the active script to a new path.", L"Ctrl+Shift+S"),
        KeyR(L"keyClose", L"Close tab", L"Close the active editor tab.", L"Ctrl+W"),
        KeyR(L"keySettings", L"Open settings", L"Jump straight to the Settings page.", L"Ctrl+,"),
        KeyR(L"keyHub", L"Open Script Hub", L"Browse community scripts.", L"Ctrl+Shift+H"),
    });

    AddCategory(*this, L"Language", L"Interface language and script dialect.", Icon::Globe, {
        Tog(L"langAuto", L"Auto-detect language", L"Follow the Windows display language.", false),
        Chc(L"langChoice", L"Interface language", L"Language used across the Aurion V1 UI.", { L"English (US)", L"Deutsch", L"Espa\u00f1ol", L"Fran\u00e7ais", L"Portugu\u00eas (BR)", L"\u65e5\u672c\u8a9e" }, 0),
        Chc(L"langDialect", L"Script dialect", L"Parser mode for the script editor.", { L"Luau", L"Lua 5.1" }, 0),
    });

    AddCategory(*this, L"System", L"Startup, updates, and background behavior.", Icon::Shield, {
        Tog(L"startWithWindows", L"Start with Windows", L"Open Aurion V1 when you sign in.", false),
        Tog(L"minimizeTray", L"Minimize to tray", L"Keep Aurion V1 running when the window is closed.", false),
        Tog(L"checkUpdates", L"Check for updates", L"Look for new releases on startup.", true),
        Chc(L"updateChannel", L"Update channel", L"Which release channel to follow.", { L"Stable", L"Beta", L"Nightly" }, 0),
        Chc(L"startupPage", L"Startup page", L"What to show when Aurion V1 opens.", { L"Home", L"Script Hub", L"Editor" }, 0),
    });

    AddCategory(*this, L"Files", L"Workspace paths, saving, and session restore.", Icon::Folder, {
        ActR(L"workspaceFolder", L"Workspace folder", L"Root folder used for scripts and packages.", AurionInstall::RootDirectory()),
        Tog(L"autoSave", L"Auto save", L"Write editor changes to disk after a pause.", true),
        Sld(L"autoSaveDelay", L"Auto save delay", L"Idle time before an auto save.", 250, 5000, 250, 1000, L" ms"),
        Tog(L"confirmClose", L"Confirm before closing tabs", L"Warn when closing a tab with unsaved changes.", false),
        Tog(L"restoreTabs", L"Restore tabs on launch", L"Reopen scripts from the last session.", true),
    });

    AddCategory(*this, L"Account", L"License and Roblox account preferences.", Icon::Key, {
        Tog(L"rememberAccount", L"Remember account", L"Keep the Roblox session between launches.", false),
        Tog(L"syncLicense", L"Sync license automatically", L"Refresh the Aurion V1 license in the background.", true),
        Tog(L"showAccountChip", L"Show account chip on Home", L"Display the ACCOUNT TIME card.", true),
        ActR(L"licenseManage", L"Loader build", L"Aurion V1 Loader v1.1.0 \u2014 Module.dll injection and PDX script execution.", L"Active"),
    });

    for (auto& c : categories) StoreDefaults(*this, c.rows);

    // Appearance sub-tabs defaults
    for (const wchar_t* t : { L"Background", L"Effects", L"Music" }) StoreDefaults(*this, AppearanceRows(t));

    // ---- themes ----
    themes = {
        { L"Aurion V1",        0x1E1E1E, 0x262626, 0x1A1A1A, 0x8A8A8A, { 0xD4D4D4, 0xA8A8A8, 0xE0E0E0, 0x8A8A8A }, 0xF2F2F2, false, false, 0 },
        { L"Obsidian",      0x0B0D10, 0x1B1F27, 0x07090C, 0x8A92A3, { 0xE0E0E0, 0x7AA2F7, 0xA9B1D6, 0x565F89 }, 0xE6E6E6, false, true, 0 },
        { L"Pearl",         0xE9E9EE, 0xF7F7FA, 0xDCDCE4, 0x6B6B76, { 0xC586C0, 0x3B82F6, 0xE07A5F, 0x3F9D63 }, 0x18181B, true, true, 0 },
        { L"Aurora",        0x06231F, 0x0B3B34, 0x041815, 0x7FB8AE, { 0x7DE2D1, 0x63B3ED, 0xF6E05E, 0x5EEAD4 }, 0x34D399, false, true, 0 },
        { L"Ember",         0x1A0D05, 0x3A1B08, 0x120803, 0xA8846B, { 0xFFB86B, 0xFF8A3D, 0xFFD166, 0xF4845F }, 0xF97316, false, true, 0 },
        { L"Silk",          0x16102B, 0x3B2A6B, 0x100B21, 0x9D94C4, { 0xF0ABFC, 0xC4B5FD, 0xF9A8D4, 0xFDA4AF }, 0xE9D5FF, false, true, 0 },
        { L"Nebula",        0x210B33, 0x5B1E6B, 0x160722, 0xB595C9, { 0xF472B6, 0xC084FC, 0xFB7185, 0xFDBA74 }, 0xF472B6, false, true, 0 },
        { L"Lava Lamp",     0x2A0F3D, 0x7A2A1E, 0x1C0A29, 0xC9A0A0, { 0xFFD166, 0xFF8C42, 0xF25C54, 0xF7B267 }, 0xFB923C, false, true, 0 },
        { L"Lagoon",        0x03202B, 0x0B4F5C, 0x021820, 0x7FB3BD, { 0x67E8F9, 0x5EEAD4, 0x93C5FD, 0xA7F3D0 }, 0x2DD4BF, false, true, 0 },
        { L"Borealis",      0x07211C, 0x136B5A, 0x051714, 0x7FBFAE, { 0x86EFAC, 0x6EE7B7, 0x5EEAD4, 0xFDE68A }, 0x34D399, false, true, 0 },
        { L"Glass",         0x0B1220, 0x13203A, 0x070D18, 0x8CA3C7, { 0x93C5FD, 0x7DD3FC, 0xC4B5FD, 0x86EFAC }, 0x60A5FA, false, false, 0 },
        { L"Aurion V1 Classic", 0x101010, 0x1A1A1A, 0x0B0B0B, 0x8A8A8A, { 0xFF8A3D, 0xE6E6E6, 0xFFD166, 0x8A8A8A }, 0xF2F2F2, false, false, 0 },
        { L"Graphite",      0x161616, 0x232323, 0x0F0F0F, 0x8C8C8C, { 0xD4D4D4, 0xA3A3A3, 0xE5E5E5, 0x737373 }, 0xE5E5E5, false, false, 0 },
        { L"Midnight",      0x070B1A, 0x0F1830, 0x050813, 0x8193B8, { 0x60A5FA, 0x818CF8, 0x93C5FD, 0x38BDF8 }, 0x3B82F6, false, false, 0 },
        { L"Nord",          0x2E3440, 0x3B4252, 0x242933, 0x9AA4B8, { 0x88C0D0, 0x81A1C1, 0xA3BE8C, 0xB48EAD }, 0x88C0D0, false, false, 0 },
        { L"Sakura",        0x1F1219, 0x3B2030, 0x150B11, 0xB08A9B, { 0xF9A8D4, 0xFBCFE8, 0xF472B6, 0xFDA4AF }, 0xF9A8D4, false, false, 2 },
        { L"Ocean",         0x041A2B, 0x0A3352, 0x03121E, 0x7FA6C2, { 0x38BDF8, 0x7DD3FC, 0x22D3EE, 0xBAE6FD }, 0x0EA5E9, false, false, 2 },
        { L"Creator Neon",  0x120A2A, 0x2B1466, 0x0B061A, 0xA594D6, { 0xE879F9, 0x22D3EE, 0xFDE047, 0xF472B6 }, 0xE879F9, false, true, 1 },
        { L"Creator Sunset", 0x2A0F1A, 0x7A1F3D, 0x1B0910, 0xCE9AA8, { 0xFDBA74, 0xFB7185, 0xFDE047, 0xF472B6 }, 0xFB7185, false, true, 1 },
        { L"Creator Arcade", 0x071A12, 0x0E4A2F, 0x04100B, 0x86B8A0, { 0x4ADE80, 0xFDE047, 0x38BDF8, 0xF472B6 }, 0x4ADE80, false, true, 1 },
        { L"Noel",          0x160909, 0x3A1414, 0x0C0505, 0xD1B29A, { 0xFCA5A5, 0x86EFAC, 0xFDE68A, 0xF87171 }, 0xEF4444, false, true, 0 },
    };

    // ---- snippets ----
    snippets = {
        { L"Print header", L"-- Script created in Aurion V1\nprint(\"[Aurion V1] loaded\")\n" },
        { L"Player helper", L"local Players = game:GetService(\"Players\")\nlocal LocalPlayer = Players.LocalPlayer\n\nlocal function getCharacter()\n    return LocalPlayer.Character or LocalPlayer.CharacterAdded:Wait()\nend\n" },
        { L"Loop with delay", L"while true do\n    -- your code here\n    task.wait(1)\nend\n" },
        { L"Safe remote call", L"local ok, result = pcall(function()\n    return game:GetService(\"ReplicatedStorage\"):WaitForChild(\"Remote\"):InvokeServer()\nend)\n\nif not ok then\n    warn(\"remote failed: \" .. tostring(result))\nend\n" },
        { L"Get service", L"local ReplicatedStorage = game:GetService(\"ReplicatedStorage\")\nlocal RunService = game:GetService(\"RunService\")\n" },
        { L"Instance from string", L"local function fromString(source)\n    local fn, err = loadstring(source)\n    if not fn then\n        error(err, 2)\n    end\n    return fn()\nend\n" },
    };

    // ---- recent (fresh profile starts empty; entries appear as files are opened or hub scripts run) ----

    // ---- hub scripts ----
    auto addHub = [&](std::wstring source, std::wstring tag, std::wstring title, int views, int likes, bool key, bool verified, bool featured, int art, int age, std::wstring code) {
        HubScript s; s.source = std::move(source); s.sourceTag = std::move(tag); s.title = std::move(title);
        s.views = views; s.likes = likes; s.key = key; s.verified = verified; s.featured = featured; s.art = art; s.age = age;
        // Built-in catalog has no API isPatched field: derive the same rule
        // the Script Hub filter always used for seeded entries.
        s.patched = s.age >= 11 || s.title.find(L"Skysaken") != std::wstring::npos;
        SplitLines(code, s.lines);
        hub.push_back(std::move(s));
    };
    addHub(L"Rscripts", L"[\u2733 UPD] Forsaken", L"Voidware Forsaken Keyless", 63693, 0, false, true, true, 0, 1,
        L"-- Voidware Forsaken Keyless\n-- Rscripts featured script\n\nlocal Players = game:GetService(\"Players\")\nlocal Lighting = game:GetService(\"Lighting\")\n\nLighting.Ambient = Color3.fromRGB(0, 0, 0)\nprint(\"Voidware loaded for \" .. Players.LocalPlayer.Name)\n");
    addHub(L"Rscripts", L"Universal Script \U0001F680", L"FLY V3 / V4 (GUI MOBILE)", 52887, 0, false, true, true, 1, 2,
        L"-- FLY V3 / V4 (GUI MOBILE)\nlocal gui = Instance.new(\"ScreenGui\")\ngui.Name = \"FlyGUI\"\ngui.Parent = game:GetService(\"CoreGui\")\n\nlocal toggle = Instance.new(\"TextButton\")\ntoggle.Text = \"FLY\"\ntoggle.Parent = gui\nprint(\"FLY V4 ready\")\n");
    addHub(L"Rscripts", L"Universal", L"Quantum Onyx Project", 517894, 448, false, false, true, 2, 3,
        L"-- Quantum Onyx Project\nlocal run = game:GetService(\"RunService\")\nlocal player = game:GetService(\"Players\").LocalPlayer\n\nrun.RenderStepped:Connect(function(dt)\n    local char = player.Character\n    if char and char:FindFirstChild(\"HumanoidRootPart\") then\n        char.HumanoidRootPart.CFrame += Vector3.new(0, 0.05 * dt, 0)\n    end\nend)\n");
    addHub(L"Rscripts", L"[ALPHA] \U0001F332 Forsaken", L"Forsaken new script \"Skysaken\" OP auto farm", 44680, 494, false, false, true, 3, 4,
        L"-- Skysaken auto farm\nlocal replicated = game:GetService(\"ReplicatedStorage\")\nlocal remotes = replicated:FindFirstChild(\"Remotes\")\n\nif remotes then\n    for _, remote in ipairs(remotes:GetChildren()) do\n        print(\"hook\", remote.Name)\n    end\nend\n");
    addHub(L"Rscripts", L"Destroy Planets for Powers!", L"[KEYLESS] Cookies Hub \u2014 Destroy Planets for Powers", 1, 0, true, false, false, 2, 5,
        L"-- Cookies Hub : Destroy Planets for Powers\nlocal player = game:GetService(\"Players\").LocalPlayer\nlocal char = player.Character or player.CharacterAdded:Wait()\nlocal hrp = char:WaitForChild(\"HumanoidRootPart\")\n\nprint(\"Cookies Hub loaded\", hrp.Position)\n");
    addHub(L"Rscripts", L"CALAMITY [EARLY ACCESS]", L"THE BEST CALAMITY SCRIPT (MAX LEVEL AUTO FARM)", 147, 0, true, false, false, 2, 6,
        L"-- CALAMITY early access\nlocal VirtualUser = game:GetService(\"VirtualUser\")\n\nVirtualUser:CaptureController()\nVirtualUser:ClickButton1(Vector2.new(0, 0))\nprint(\"CALAMITY loaded\")\n");
    addHub(L"Rscripts", L"Link Start [BETA]", L"THE BEST FREE ZERO ADS LINK START SCRIPT", 2050, 2, true, false, false, 2, 7,
        L"-- Link Start beta\nlocal AurionLib = loadstring(game:HttpGet(\"https://example.com/aurion\"))()\n\nAurionLib:MakeNotification({\n    Name = \"Link Start\",\n    Content = \"Zero ads edition loaded\",\n    Time = 5,\n})\n");
    addHub(L"Rscripts", L"RoSiege [BETA]", L"THE BEST FREE NO RECOIL/AIMBOT ROSIEGE SCRIPT", 3025, 4, true, false, false, 2, 8,
        L"-- RoSiege no recoil\nlocal player = game:GetService(\"Players\").LocalPlayer\n\nlocal function noRecoil()\n    for _, tool in ipairs(player.Backpack:GetChildren()) do\n        if tool:IsA(\"Tool\") then\n            tool:SetAttribute(\"Recoil\", 0)\n        end\n    end\nend\nnoRecoil()\n");
    addHub(L"Rscripts", L"Brookhaven \U0001F3E1 RP", L"Fly, Noclip, Troll, Vehicles, Teleports, Visuals", 11, 1, false, false, false, 2, 9,
        L"-- Brookhaven RP toolkit\nlocal Players = game:GetService(\"Players\")\nlocal player = Players.LocalPlayer\n\nlocal function teleportTo(pos)\n    local hrp = player.Character and player.Character:FindFirstChild(\"HumanoidRootPart\")\n    if hrp then hrp.CFrame = CFrame.new(pos) end\nend\n");
    addHub(L"Rscripts", L"Illegal Soccer", L"Best Auto gk Script Free UPDATED NOT PATCHED", 24, 0, false, false, false, 2, 10,
        L"-- Illegal Soccer auto goalkeeper\nlocal run = game:GetService(\"RunService\")\nlocal player = game:GetService(\"Players\").LocalPlayer\n\nrun.Heartbeat:Connect(function()\n    local ball = workspace:FindFirstChild(\"Ball\")\n    if ball and player.Character then\n        player.Character:PivotTo(ball.CFrame)\n    end\nend)\n");
    addHub(L"Rscripts", L"DOORS \U0001F441", L"ReefHub | Entity ESP, Door ESP, Speed Boost", 15, 1, false, false, false, 2, 11,
        L"-- ReefHub for DOORS\nlocal Players = game:GetService(\"Players\")\n\nfor _, player in ipairs(Players:GetPlayers()) do\n    if player ~= Players.LocalPlayer then\n        print(\"tracking\", player.Name)\n    end\nend\n");
    addHub(L"Rscripts", L"ROB RUSH", L"Neon Scripts | ROB RUSH | Auto Loot, Silent Aim", 34, 0, true, false, false, 2, 12,
        L"-- Neon Scripts : ROB RUSH\nlocal player = game:GetService(\"Players\").LocalPlayer\nlocal function grabLoot()\n    for _, item in ipairs(workspace:GetChildren()) do\n        if item:GetAttribute(\"Loot\") then\n            player.Character:PivotTo(item.CFrame)\n        end\n    end\nend\ntask.spawn(function() while true do grabLoot() task.wait(0.2) end end)\n");

    addHub(L"ScriptBlox", L"Blox Fruits", L"Auto Farm Level & Fruit Sniper", 18420, 96, false, true, false, 4, 3,
        L"-- Blox Fruits auto farm\nlocal player = game:GetService(\"Players\").LocalPlayer\nlocal enemies = workspace:FindFirstChild(\"Enemies\")\n\nif enemies then\n    for _, mob in ipairs(enemies:GetChildren()) do\n        print(\"target\", mob.Name)\n    end\nend\n");
    addHub(L"ScriptBlox", L"Universal", L"Speed, Jump & Teleport Hub", 9030, 41, false, true, false, 5, 5,
        L"-- Universal movement hub\nlocal player = game:GetService(\"Players\").LocalPlayer\nlocal char = player.Character or player.CharacterAdded:Wait()\nchar:WaitForChild(\"Humanoid\").WalkSpeed = 60\nprint(\"Speed set to 60\")\n");
    addHub(L"ScriptBlox", L"Murder Mystery 2", L"Coin Farm & God Mode", 7720, 34, true, false, false, 6, 6,
        L"-- MM2 coin farm\nlocal player = game:GetService(\"Players\").LocalPlayer\n\nlocal function collectCoins()\n    for _, coin in ipairs(workspace:GetChildren()) do\n        if coin.Name:find(\"Coin\") then\n            player.Character:PivotTo(coin.CFrame)\n        end\n    end\nend\ntask.spawn(function() while true do collectCoins() task.wait(0.5) end end)\n");
    addHub(L"ScriptBlox", L"Arsenal", L"Silent Aim & ESP Pack", 5210, 19, true, true, false, 7, 8,
        L"-- Arsenal silent aim\nlocal camera = workspace.CurrentCamera\nlocal mouse = game:GetService(\"Players\").LocalPlayer:GetMouse()\n\nlocal function nearestTarget()\n    return mouse.Target\nend\nprint(camera.FieldOfView, nearestTarget())\n");
    addHub(L"ScriptBlox", L"Pet Simulator 99", L"Auto Hatch & Rank Farm", 4110, 12, false, true, false, 4, 10,
        L"-- Pet Simulator 99 auto hatch\nlocal player = game:GetService(\"Players\").LocalPlayer\nlocal eggs = workspace:FindFirstChild(\"Eggs\")\n\nif eggs then\n    player.Character:PivotTo(eggs:GetChildren()[1].CFrame)\nend\n");

    addHub(L"RobloxScripts", L"Universal", L"Admin Commands Lite", 12400, 77, false, true, false, 5, 2,
        L"-- Admin Commands Lite\nlocal function cmd(message)\n    local fn = loadstring(message)\n    if fn then fn() end\nend\ncmd(\"print('admin ready')\")\n");
    addHub(L"RobloxScripts", L"Jailbreak", L"Auto Robbery & Police Notify", 8800, 33, false, false, false, 6, 7,
        L"-- Jailbreak auto robbery\nlocal player = game:GetService(\"Players\").LocalPlayer\nprint(\"waiting for heist\", player.Name)\n");
    addHub(L"RobloxScripts", L"Universal", L"FPS Booster & Low Graphics", 6400, 58, false, true, false, 4, 9,
        L"-- FPS booster\nlocal Lighting = game:GetService(\"Lighting\")\nLighting.GlobalShadows = false\nLighting.FogEnd = 9e9\nsettings().Rendering.QualityLevel = \"Level01\"\n");
    addHub(L"RobloxScripts", L"Slap Battles", L"Auto Slap & Badge Helper", 3220, 14, true, false, false, 7, 12,
        L"-- Slap Battles helper\nlocal run = game:GetService(\"RunService\")\nlocal player = game:GetService(\"Players\").LocalPlayer\nrun.Heartbeat:Connect(function()\n    local glove = player.Character:FindFirstChildOfClass(\"Tool\")\n    if glove then print(glove.Name) end\nend)\n");
    addHub(L"RobloxScripts", L"Universal", L"Server Hop & Region Finder", 2900, 21, false, true, false, 5, 14,
        L"-- Server hop\nlocal TeleportService = game:GetService(\"TeleportService\")\nlocal placeId = game.PlaceId\n\nlocal servers = TeleportService:GetSortedGamePageServers(0)\nif servers and #servers > 1 then\n    TeleportService:TeleportToPlaceInstance(placeId, servers[2].Id)\nend\n");

    addHub(L"HaxHell", L"Universal", L"HaxHell Loader & Keyless Hub", 5120, 45, false, true, false, 6, 4,
        L"-- HaxHell loader\nlocal hub = loadstring(game:HttpGet(\"https://example.com/haxhell\"))()\n\nhub:SetTitle(\"HaxHell\")\nhub:Notify(\"Keyless session started\")\n");
    addHub(L"HaxHell", L"Blade Ball", L"Auto Parry (Predictive)", 4480, 61, true, false, false, 7, 6,
        L"-- Blade Ball auto parry\nlocal run = game:GetService(\"RunService\")\nlocal player = game:GetService(\"Players\").LocalPlayer\n\nrun.RenderStepped:Connect(function()\n    local ball = workspace:FindFirstChild(\"Ball\")\n    if ball then print(ball:GetPivot().Position) end\nend)\n");
    addHub(L"HaxHell", L"Da Hood", L"Silent Aim & Cash Farm", 3900, 27, true, false, false, 4, 8,
        L"-- Da Hood cash farm\nlocal player = game:GetService(\"Players\").LocalPlayer\nlocal function farm()\n    local atm = workspace:FindFirstChild(\"ATM\", true)\n    if atm and player.Character then player.Character:PivotTo(atm.CFrame) end\nend\ntask.spawn(function() while true do farm() task.wait(1) end end)\n");
    addHub(L"HaxHell", L"Rivals", L"Auto Aim & Wall Check", 2450, 16, true, true, false, 5, 11,
        L"-- Rivals aim assist\nlocal camera = workspace.CurrentCamera\nlocal Players = game:GetService(\"Players\")\n\nlocal function closest()\n    local best, dist = nil, 500\n    for _, p in ipairs(Players:GetPlayers()) do\n        if p ~= Players.LocalPlayer and p.Character then\n            local part = p.Character:FindFirstChild(\"Head\")\n            if part then\n                local d = (part.Position - camera.CFrame.Position).Magnitude\n                if d < dist then best, dist = part, d end\n            end\n        end\n    end\n    return best\nend\nprint(closest())\n");

    addHub(L"Saved", L"Saved", L"Test.lua", 0, 0, false, false, false, 2, 0,
        L"-- Saved script\nprint(\"Hello from Aurion V1!\")\n");

    startupAnimDone = false;
    RebuildSettingsRows();
    LoaderInit(hwnd);
    // Start the clock once init is done so heavy first-run work never eats the
    // loading animation; 8 ms ticks give the fade/progress a 120 Hz cadence.
    startupAnimStart = GetTickCount64();
    backgroundAnimStart = startupAnimStart;
    SetTimer(hwnd, 1, 8, nullptr);
}

void App::Invalidate() {
    if (hwnd) InvalidateRect(hwnd, nullptr, FALSE);
}

int App::HomeTabIndex() const {
    for (size_t i = 0; i < tabs.size(); ++i) if (tabs[i].kind == TabKind::Home) return static_cast<int>(i);
    return -1;
}

void App::AddHit(int action, int arg, const RectF& r) {
    Hit h; h.action = action; h.arg = arg; h.r = r;
    hits.push_back(h);
}

int App::HitAt(float x, float y) const {
    for (int i = static_cast<int>(hits.size()) - 1; i >= 0; --i) {
        if (InRect(hits[static_cast<size_t>(i)].r, x, y)) return i;
    }
    return -1;
}

void App::Toast(const std::wstring& text) {
    toastText = text;
    toastUntil = GetTickCount64() + 3200;
    Invalidate();
}

void App::ResetCaretBlink() {
    caretVisible = true;
    caretResetTick = GetTickCount64();
    caretBlinkPhase = 1;
}

void App::SetFocus(Focus f) {
    focus = f;
    ResetCaretBlink();
}

void App::ClosePopups() {
    openMenu = -1;
    popupSel = -1;
    snippetsOpen = false;
    popup.clear();
}

void App::UpdateCursor() {
    CursorKind k = CursorKind::Arrow;
    for (auto& r : iBeamRects) {
        if (InRect(r, mx, my)) { k = CursorKind::IBeam; break; }
    }
    if (k == CursorKind::Arrow && HitAt(mx, my) >= 0) k = CursorKind::Hand;
    if (k != cursor) {
        cursor = k;
        if (hwnd) {
            HCURSOR cur = cursor == CursorKind::IBeam ? StyledIBeamCursor()
                        : (cursor == CursorKind::Hand ? StyledHandCursor() : StyledArrowCursor());
            if (cur) SetCursor(cur);
        }
    }
}

std::wstring& App::FocusText() {
    switch (focus) {
    case Focus::ExplorerSearch: return explorerSearch;
    case Focus::HubSearch: return hubSearch;
    case Focus::SettingsSearch: return settingsSearch;
    case Focus::ThemeSearch: return themeSearch;
    case Focus::VersionsSearch: return versionsSearch;
    case Focus::VersionsInput: return versionsInput;
    case Focus::AccountsSearch: return accountsSearch;
    case Focus::ConsoleFilter: return consoleFilter;
    default: return explorerSearch;
    }
}

bool App::IsOn(const std::wstring& id) const {
    auto it = toggles.find(id);
    return it != toggles.end() && it->second;
}

int App::Num(const std::wstring& id) const {
    auto it = numbers.find(id);
    return it != numbers.end() ? it->second : 0;
}

const SetRow* App::FindRow(const std::wstring& id) const {
    for (size_t i = 0; i < settingsRows.size(); ++i) if (settingsRows[i].id == id) return &settingsRows[i];
    for (auto& c : categories) for (auto& r : c.rows) if (r.id == id) return &r;
    return nullptr;
}

std::wstring App::ValueText(const SetRow& row) const {
    switch (row.type) {
    case SetType::Toggle: return IsOn(row.id) ? L"On" : L"Off";
    case SetType::Slider: return std::to_wstring(Num(row.id)) + row.suffix;
    case SetType::Choice: {
        int idx = Num(row.id);
        if (idx >= 0 && idx < static_cast<int>(row.choices.size())) return row.choices[static_cast<size_t>(idx)];
        return L"";
    }
    case SetType::Keybind: return row.key;
    case SetType::Action: {
        if (row.id == L"excludeAv" && shared && shared->avExcludeState.load() == 1) return L"Excluding...";
        auto it = actionValues.find(row.id);
        if (it != actionValues.end()) return it->second;
        return row.key;
    }
    }
    return L"";
}

void App::RebuildSettingsRows() {
    settingsRows.clear();
    if (!settingsSearch.empty()) {
        auto matches = [&](const SetRow& r) {
            return ContainsI(r.label, settingsSearch) || ContainsI(r.desc, settingsSearch) ||
                   ContainsI(L10n::Translate(r.label), settingsSearch) || ContainsI(L10n::Translate(r.desc), settingsSearch);
        };
        for (auto& c : categories) {
            for (auto& r : c.rows) {
                if (matches(r)) settingsRows.push_back(r);
            }
        }
        for (const wchar_t* t : { L"Background", L"Effects", L"Music" }) {
            for (auto& r : AppearanceRows(t)) {
                if (matches(r)) settingsRows.push_back(r);
            }
        }
        // Theme cards are searchable too; picking a row applies that theme.
        for (const ThemeDef& th : themes) {
            SetRow r;
            r.id = L"theme:" + th.name;
            r.label = L"Theme: " + th.name;
            r.desc = th.light ? L"Light theme preset." : L"Dark theme preset.";
            r.type = SetType::Action;
            r.key = selectedTheme == th.name ? L"Active" : L"Apply";
            if (matches(r)) settingsRows.push_back(r);
        }
        return;
    }
    if (settingsCategory == L"Appearance") {
        if (appearanceTab != L"Themes") settingsRows = AppearanceRows(appearanceTab);
        return;
    }
    for (auto& c : categories) {
        if (c.name == settingsCategory) { settingsRows = c.rows; return; }
    }
}

void App::ApplyThemePalette(const ThemeDef& th) {
    // RawHex never consults the live palette, so building the new palette from
    // a theme definition is deterministic even while LegacyRemap is enabled.
    const Color bg1 = RawHex(th.bg1);
    const Color bg2 = RawHex(th.bg2);
    const Color panel = RawHex(th.panel);
    const Color text = RawHex(th.light ? 0x18181B : 0xF2F2F2);

    Col::Bg = bg1;
    Col::BgElev = bg2;
    Col::BgActive = MixColor(bg2, text, th.light ? 0.10f : 0.13f);
    Col::BgHover = MixColor(bg2, text, th.light ? 0.06f : 0.07f);
    Col::Line = MixColor(panel, text, th.light ? 0.10f : 0.09f);
    Col::Border = MixColor(panel, text, th.light ? 0.14f : 0.13f);
    Col::Border2 = MixColor(panel, text, th.light ? 0.20f : 0.18f);
    Col::Text = text;
    Col::Text2 = MixColor(text, bg1, 0.22f);
    Col::Text3 = MixColor(text, bg1, 0.46f);
    Col::TextDim = MixColor(text, bg1, 0.36f);
    Col::Disabled = Alpha(text, 0.35f);
    Col::Accent = RawHex(th.accent);
    const float lum = 0.2126f * Col::Accent.r + 0.7152f * Col::Accent.g + 0.0722f * Col::Accent.b;
    Col::AccentFg = lum > 0.58f ? RawHex(0x121212) : RawHex(0xFFFFFF);
    Col::Success = Col::Accent;
    Col::Warning = MixColor(Col::Accent, text, 0.35f);
    Col::Danger = MixColor(Col::Accent, text, 0.55f);
    Col::Info = Col::TextDim;
    Col::LuaBlue = Col::Text2;

    // Opaque flat grey shell: no glass alpha anywhere, so the desktop never
    // shows through the panels, menus, popups or dialogs.
    Col::GlassTitle = MixColor(bg1, bg2, 0.35f);
    Col::GlassRail = panel;
    Col::GlassSide = panel;
    Col::GlassStrip = MixColor(bg1, bg2, 0.20f);
    Col::GlassCrumb = bg1;
    Col::GlassCanvas = bg2;
    Col::GlassPanel = panel;
    Col::GlassFallback = bg1;
    Col::GlassPopup = MixColor(panel, text, 0.06f);
    Col::GlassDialog = MixColor(panel, text, 0.07f);
    const Color ink = RawHex(th.light ? 0x000000 : 0xFFFFFF);
    Col::GlassLine = MixColor(panel, text, th.light ? 0.16f : 0.14f);
    Col::GlassLineSoft = MixColor(panel, text, th.light ? 0.10f : 0.08f);
    Col::Chip = MixColor(panel, text, th.light ? 0.05f : 0.06f);
    Col::ChipHot = MixColor(panel, text, th.light ? 0.09f : 0.10f);
    Col::ChipActive = MixColor(panel, text, th.light ? 0.13f : 0.14f);
    // Widget literals are neutral greys passed through Hex(); enable the
    // neutral remap now that the palette tokens hold the selected theme.
    Col::LegacyRemap = true;
    selectedTheme = th.name;
    noelTheme = th.name == L"Noel";
}

void App::ApplyLanguageConfig() {
    int lang = config.langAuto ? L10n::DetectSystemLanguage() : config.language;
    if (lang < 0 || lang >= L10n::kLanguageCount) lang = L10n::kEnglish;
    L10n::SetLanguage(lang);
    toggles[L"langAuto"] = config.langAuto;
    numbers[L"langChoice"] = lang;
}

void App::ApplyStartWithWindows(bool enabled) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS)
        return;
    if (enabled) {
        std::wstring exePath = AurionInstall::LoaderExePath();
        if (GetFileAttributesW(exePath.c_str()) == INVALID_FILE_ATTRIBUTES) {
            wchar_t module[MAX_PATH]{};
            const DWORD len = GetModuleFileNameW(nullptr, module, MAX_PATH);
            if (len > 0 && len < MAX_PATH) exePath.assign(module, len);
        }
        const std::wstring command = L"\"" + exePath + L"\"";
        RegSetValueExW(key, L"Aurion V1", 0, REG_SZ,
                       reinterpret_cast<const BYTE*>(command.c_str()),
                       static_cast<DWORD>((command.size() + 1) * sizeof(wchar_t)));
    } else {
        RegDeleteValueW(key, L"Aurion V1");
    }
    RegCloseKey(key);
}

void App::PersistSettings() {
    config.mcpEnabled = IsOn(L"mcpEnable");
    config.mcpPort = Num(L"mcpPort");
    config.mcpReadOnly = IsOn(L"mcpReadOnly");
    config.mcpBind = Num(L"mcpBind");
    config.multiInstance = IsOn(L"multiInstance");
    config.themeName = selectedTheme;
    config.language = L10n::Language();
    config.langAuto = IsOn(L"langAuto");
    std::wstring blob;
    blob.reserve(2048);
    for (const auto& kv : toggles) {
        if (kv.first.rfind(L"theme:", 0) == 0) continue;
        blob += kv.first;
        blob += kv.second ? L"=1;" : L"=0;";
    }
    for (const auto& kv : numbers) {
        if (kv.first.rfind(L"theme:", 0) == 0) continue;
        blob += kv.first;
        blob += L"=";
        blob += std::to_wstring(kv.second);
        blob += L";";
    }
    if (blob.size() > 12000) blob.resize(12000);
    config.settings = blob;
    SaveConfig(config);
}

void App::LoadPersistedSettings() {
    const std::wstring& blob = config.settings;
    size_t start = 0;
    while (start < blob.size()) {
        size_t end = blob.find(L';', start);
        if (end == std::wstring::npos) end = blob.size();
        const std::wstring pair = blob.substr(start, end - start);
        start = end + 1;
        const size_t eq = pair.find(L'=');
        if (eq == std::wstring::npos || eq == 0) continue;
        const std::wstring id = pair.substr(0, eq);
        const std::wstring value = pair.substr(eq + 1);
        auto togIt = toggles.find(id);
        if (togIt != toggles.end()) {
            togIt->second = value == L"1" || value == L"true";
            continue;
        }
        auto numIt = numbers.find(id);
        if (numIt != numbers.end()) {
            numIt->second = _wtoi(value.c_str());
            continue;
        }
    }
    auto clampRows = [&](const std::vector<SetRow>& rows) {
        for (const SetRow& row : rows) {
            auto numIt = numbers.find(row.id);
            if (numIt == numbers.end()) continue;
            if (row.type == SetType::Slider) numIt->second = std::clamp(numIt->second, row.minV, row.maxV);
            else if (row.type == SetType::Choice && !row.choices.empty())
                numIt->second = std::clamp(numIt->second, 0, static_cast<int>(row.choices.size()) - 1);
        }
    };
    for (const SetCategory& c : categories) clampRows(c.rows);
    for (const wchar_t* tab : { L"Background", L"Effects", L"Music" }) clampRows(AppearanceRows(tab));
}

void App::OpenExplorerFile(int index) {
    if (index < 0 || index >= static_cast<int>(explorerFiles.size())) return;
    const std::wstring path = explorerFiles[static_cast<size_t>(index)];
    std::wstring content;
    if (LoadFile(path, content)) {
        const size_t slash = path.find_last_of(L"\\/");
        NewScript(slash == std::wstring::npos ? path : path.substr(slash + 1), content, path);
    } else {
        Toast(L"Could not open file: " + path);
    }
}

std::vector<std::wstring> App::FilteredVersions() const {
    std::vector<std::wstring> out;
    const std::wstring query = Lower(versionsSearch);
    const std::wstring latest = installedVersions.empty() ? std::wstring() : installedVersions.front();
    for (const std::wstring& version : installedVersions) {
        const bool running = VersionRunning(*this, version);
        if (verSideSel == 2 && !running) continue;
        if (verSideSel == 3 && running) continue;
        if (verRunning && !running) continue;
        if (verLatest && version != latest) continue;
        if (!query.empty() && Lower(version).find(query) == std::wstring::npos) continue;
        out.push_back(version);
    }
    return out;
}

std::wstring App::SerializeAccounts() const {
    std::wstring out;
    for (size_t i = 0; i < accounts.size(); ++i) {
        const AccountEntry& a = accounts[i];
        if (i) out += L';';
        out += SanitizeAccountField(a.name);
        out += L'|';
        out += SanitizeAccountField(a.id);
        out += L'|';
        out += SanitizeAccountField(a.note);
        out += L'|';
        out += std::to_wstring(a.lastUsed);
    }
    return out;
}

void App::ParseAccounts(const std::wstring& data) {
    accounts.clear();
    if (!data.empty()) {
        for (const std::wstring& chunk : SplitFields(data, L';')) {
            if (chunk.empty()) continue;
            const std::vector<std::wstring> fields = SplitFields(chunk, L'|');
            if (fields.size() < 4 || fields[0].empty()) continue;
            AccountEntry a;
            a.name = fields[0];
            a.id = fields[1];
            a.note = fields[2];
            a.lastUsed = wcstoull(fields[3].c_str(), nullptr, 10);
            const bool duplicate = std::any_of(accounts.begin(), accounts.end(),
                                               [&](const AccountEntry& x) { return x.name == a.name; });
            if (!duplicate && accounts.size() < 64) accounts.push_back(std::move(a));
        }
    }
    accNextNumber = 1;
    for (const AccountEntry& a : accounts) {
        if (a.name.rfind(L"Account ", 0) == 0) {
            const long n = wcstol(a.name.c_str() + 8, nullptr, 10);
            if (n >= accNextNumber) accNextNumber = static_cast<int>(n) + 1;
        }
    }
}

void App::PersistAccounts() {
    config.accounts = SerializeAccounts();
    config.activeAccount = activeAccount;
    SaveConfig(config);
}

void App::RefreshAccountState() {
    if (activeAccount.empty() && !accounts.empty()) activeAccount = accounts.front().name;
    const bool activeExists = std::any_of(accounts.begin(), accounts.end(),
                                          [&](const AccountEntry& a) { return a.name == activeAccount; });
    if (!activeExists) activeAccount.clear();
}

std::vector<int> App::FilteredAccounts() const {
    std::vector<int> out;
    const std::wstring query = Lower(accountsSearch);
    for (size_t i = 0; i < accounts.size(); ++i) {
        const AccountEntry& a = accounts[i];
        const bool running = AccountRunning(*this, a);
        const bool attention = a.id.empty();
        if (accFilter == 1 && !running) continue;
        if (accFilter == 2 && running) continue;
        if (accFilter == 3 && !attention) continue;
        if (!query.empty() && Lower(a.name).find(query) == std::wstring::npos &&
            Lower(a.id).find(query) == std::wstring::npos && Lower(a.note).find(query) == std::wstring::npos)
            continue;
        out.push_back(static_cast<int>(i));
    }
    std::sort(out.begin(), out.end(), [&](int lhs, int rhs) {
        const AccountEntry& a = accounts[static_cast<size_t>(lhs)];
        const AccountEntry& b = accounts[static_cast<size_t>(rhs)];
        if (accSort == 1) return Lower(a.name) < Lower(b.name);
        if (accSort == 2) {
            if (a.lastUsed != b.lastUsed) return a.lastUsed > b.lastUsed;
            return Lower(a.name) < Lower(b.name);
        }
        if (a.lastUsed != b.lastUsed) return a.lastUsed > b.lastUsed;
        return Lower(a.name) < Lower(b.name);
    });
    return out;
}

// =====================================================================
// Menus
// =====================================================================

namespace {
MenuEntry Item(std::wstring label, std::wstring shortcut, int action, int arg = 0, bool enabled = true, bool checked = false) {
    MenuEntry e; e.label = std::move(label); e.shortcut = std::move(shortcut); e.action = action; e.arg = arg; e.enabled = enabled; e.checked = checked; return e;
}
MenuEntry Sep() { MenuEntry e; e.separator = true; return e; }
MenuEntry WithIcon(MenuEntry e, Icon ic) { e.icon = ic; e.hasIcon = true; return e; }

void BuildMenus(App& a, int index, std::vector<MenuEntry>& m) {
    m.clear();
    bool script = a.ActiveIsScript();
    switch (index) {
    case 0: // File
        m = {
            Item(L"New Script", L"Ctrl+N", ActNewScript),
            Item(L"Open File\u2026", L"Ctrl+O", ActOpenFile),
            Sep(),
            Item(L"Save", L"Ctrl+S", ActTbSave, 0, script),
            Item(L"Save As\u2026", L"Ctrl+Shift+S", ActSaveAs, 0, script),
            Sep(),
            Item(L"Close Tab", L"Ctrl+W", ActCloseCurrent, 0, a.tabs.size() > 1),
            Item(L"Close All Tabs", L"Ctrl+Shift+W", ActCloseAll, 0, a.tabs.size() > 1),
            Sep(),
            Item(L"Settings", L"Ctrl+,", ActNavSettings),
        };
        break;
    case 1: // Edit
        m = {
            Item(L"Undo", L"Ctrl+Z", ActUndo, 0, script),
            Item(L"Redo", L"Ctrl+Y", ActRedo, 0, script),
            Sep(),
            Item(L"Cut", L"Ctrl+X", ActCut, 0, script),
            Item(L"Copy", L"Ctrl+C", ActCopyAll, 0, script),
            Item(L"Paste", L"Ctrl+V", ActPaste, 0, script),
            Sep(),
            Item(L"Select All", L"Ctrl+A", ActSelectAll, 0, script),
        };
        break;
    case 2: // Selection
        m = {
            Item(L"Select All", L"Ctrl+A", ActSelectAll, 0, script),
            Item(L"Copy Selection", L"Ctrl+C", ActCopyAll, 0, script),
            Item(L"Clear Buffer", L"", ActClearBuf, 0, script),
        };
        break;
    case 3: // View
        m = {
            Item(L"Activity Bar", L"", ActToggleActivity, 0, true, a.showActivityBar),
            Item(L"Explorer", L"", ActToggleExplorer, 0, true, a.IsOn(L"showScriptExplorer")),
            Item(L"Status Bar", L"", ActToggleStatus, 0, true, a.showStatusBar),
            Sep(),
            Item(L"Appearance", L"", ActQuickAppearance),
            Item(L"Full Screen", L"F11", ActFullScreen),
        };
        break;
    case 4: // Go
        m = {
            Item(L"Home", L"", ActGoHome),
            Item(L"Editor", L"", ActNavEditor),
            Sep(),
            Item(L"Script Hub", L"Ctrl+Shift+H", ActNavHub),
            Item(L"Settings", L"Ctrl+,", ActNavSettings),
        };
        break;
    case 5: // Run
        m = {
            Item(L"Run Script", L"F5", ActTbRun, 0, script),
            Item(L"Execute on Targets", L"Ctrl+Enter", ActRunScript, 0, script),
            Item(L"Clear Output", L"", ActClearOutput),
            Sep(),
            Item(L"Copy Script", L"", ActCopyAll, 0, script),
            Item(L"Close All Tabs", L"Ctrl+Shift+W", ActCloseAll, 0, a.tabs.size() > 1),
        };
        break;
    case 6: // Terminal
        m = {
            Item(L"Toggle Console", L"Ctrl+`", ActToggleConsole),
            Item(L"Copy Output", L"", ActCopyOutput, 0, (a.logView && !a.logView->empty())),
            Item(L"Clear Console", L"", ActClearOutput),
        };
        break;
    case 7: // Help
        m = {
            Item(L"About Aurion V1", L"", ActAbout),
            Item(L"Join the Discord", L"", ActDiscord),
            Item(L"Open Logs Folder", L"", ActOpenLogs),
            Sep(),
            Item(L"Aurion V1 Loader v1.1.0", L"", 0, 0, false),
        };
        break;
    case 8: // Layout customize
        m = {
            WithIcon(Item(L"Activity Bar", L"", ActToggleActivity, 0, true, a.showActivityBar), Icon::PanelLeft),
            WithIcon(Item(L"Explorer", L"", ActToggleExplorer, 0, true, a.IsOn(L"showScriptExplorer")), Icon::Folder),
            WithIcon(Item(L"Console", L"", ActToggleConsole, 0, true, a.showConsole), Icon::PanelBottom),
            WithIcon(Item(L"Status Bar", L"", ActToggleStatus, 0, true, a.showStatusBar), Icon::Sliders),
            Sep(),
            Item(L"Portrait", L"1080x1680", ActWinPortrait, 0, true, a.winH > a.winW),
            Item(L"Landscape", L"1520x1020", ActWinLandscape, 0, true, a.winW >= a.winH),
        };
        break;
    case 9: // Toolbar overflow: every editor/loader command in one compact menu
        m = {
            WithIcon(Item(L"Open\u2026", L"Ctrl+O", ActOpenFile), Icon::FolderOpen),
            WithIcon(Item(L"Save", L"Ctrl+S", ActTbSave, 0, script), Icon::Save),
            WithIcon(Item(L"Save As\u2026", L"Ctrl+Shift+S", ActSaveAs, 0, script), Icon::Save),
            WithIcon(Item(L"Clear Editor", L"", ActClearBuf, 0, script), Icon::Trash),
            Sep(),
            WithIcon(Item(L"Inject Module.dll", L"", ActLoaderInject, 0, a.selectedPid != 0), Icon::Syringe),
            WithIcon(Item(L"Script Hub", L"Ctrl+Shift+H", ActScriptHub), Icon::Compass),
            a.processes.empty()
                ? WithIcon(Item(L"Launch", L"", ActRobloxLaunch), Icon::Roblox)
                : WithIcon(Item(L"Close Roblox", L"", ActRobloxClose), Icon::X),
            a.RobloxInstalled()
                ? WithIcon(Item(L"Delete Roblox", L"", ActRobloxDelete), Icon::Trash)
                : WithIcon(Item(L"Download Roblox", L"", ActRobloxDownload), Icon::Download),
        };
        m.push_back(WithIcon(Item(L"Ping Instances", L"", ActLoaderPing, 0, !a.instances.empty()), Icon::RadioOn));
        m.push_back(WithIcon(Item(L"Refresh Targets", L"", ActLoaderRefresh), Icon::Refresh));
        m.push_back(Sep());
        m.push_back(WithIcon(Item(L"Copy Output", L"", ActCopyOutput, 0, (a.logView && !a.logView->empty())), Icon::Copy));
        m.push_back(WithIcon(Item(L"Clear Output", L"", ActClearOutput), Icon::Trash));
        m.push_back(WithIcon(Item(L"Snippets", L"", ActTbSnippets, 0, script), Icon::Sparkles));
        break;
    case 10: // Instance chip: execution targets and instance checklist.
        // Rendered by RenderInstanceMenu with a segmented mode switch and
        // dedicated rows; entries exist here for hit routing and refresh.
        m = {
            Item(L"All instances", L"", ActLoaderToggleAll, 1, !a.instances.empty()),
            Item(L"Selected only", L"", ActLoaderToggleAll, 0, !a.instances.empty()),
            Sep(),
        };
        for (size_t i = 0; i < a.instances.size() && i < static_cast<size_t>(Metrics::MaxInstanceRows); ++i) {
            const InstanceRecord& inst = a.instances[i];
            std::wstring label = L"Instance #" + std::to_wstring(i + 1) + L"  \u00B7  PID " + std::to_wstring(inst.pid);
            const bool checked = a.targetAll || a.selectedInstances.count(inst.id) != 0;
            m.push_back(Item(label, L"", ActLoaderInstance, static_cast<int>(i), true, checked));
        }
        m.push_back(Sep());
        m.push_back(Item(L"Refresh targets", L"", ActLoaderRefresh));
        break;
    case 11: { // Tab strip overflow: hidden tabs stay reachable.
        for (int idx : a.overflowTabIndices) {
            if (idx < 0 || idx >= static_cast<int>(a.tabs.size())) continue;
            const Tab& t = a.tabs[static_cast<size_t>(idx)];
            if (t.kind != TabKind::Script) continue;
            m.push_back(Item(t.title, L"", ActTabSelect, idx, true, idx == a.activeTab && !a.showHome));
        }
        if (m.empty()) m.push_back(Item(L"No hidden tabs", L"", 0, 0, false));
        break;
    }
    default: break;
    }
}

} // namespace

void App::OpenMenu(int index) {
    if (openMenu == index) { ClosePopups(); return; }
    snippetsOpen = false;
    openMenu = index;
    popupSel = -1;
    BuildMenus(*this, index, popup);
    Invalidate();
}

void App::GoPage(Page p) {
    page = p;
    if (p == Page::Editor) showHome = false;
    ClosePopups();
    if (p == Page::Editor) {
        focus = ActiveIsScript() ? Focus::Editor : Focus::None;
    } else if (p == Page::Settings) {
        if (settingsCategory != L"Appearance" || appearanceTab == L"Themes") RebuildSettingsRows();
        focus = Focus::None;
    } else {
        focus = Focus::None;
    }
    UpdateCursor();
    Invalidate();
}

// =====================================================================
// Actions
// =====================================================================

void App::ResizeWindowDip(float dipW, float dipH)
{
    if (!hwnd || IsZoomed(hwnd))
        return;
    RECT wr{};
    if (!GetWindowRect(hwnd, &wr))
        return;
    const float scale = dpi > 0.0f ? dpi / 96.0f : 1.0f;
    int pxW = static_cast<int>(std::lround(dipW * scale));
    int pxH = static_cast<int>(std::lround(dipH * scale));
    HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (mon && GetMonitorInfoW(mon, &mi))
    {
        pxW = std::min(pxW, static_cast<int>(mi.rcWork.right - mi.rcWork.left));
        pxH = std::min(pxH, static_cast<int>(mi.rcWork.bottom - mi.rcWork.top));
        const int cx = (wr.left + wr.right) / 2;
        const int cy = (wr.top + wr.bottom) / 2;
        const int workL = static_cast<int>(mi.rcWork.left);
        const int workT = static_cast<int>(mi.rcWork.top);
        const int workR = static_cast<int>(mi.rcWork.right);
        const int workB = static_cast<int>(mi.rcWork.bottom);
        const int x = std::clamp(cx - pxW / 2, workL, std::max(workL, workR - pxW));
        const int y = std::clamp(cy - pxH / 2, workT, std::max(workT, workB - pxH));
        SetWindowPos(hwnd, nullptr, x, y, pxW, pxH, SWP_NOZORDER | SWP_NOACTIVATE);
    }
    else
    {
        SetWindowPos(hwnd, nullptr, wr.left, wr.top, pxW, pxH, SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }
    Invalidate();
}

void App::Do(int action, int arg) {
    switch (action) {
    case ActNone: return;
    case ActTitleMenu:
        OpenMenu(arg);
        return;
    case ActPopupItem: {
        if (arg < 0 || arg >= static_cast<int>(popup.size())) return;
        MenuEntry e = popup[static_cast<size_t>(arg)];
        if (!e.enabled || e.action == 0) return;
        // Target mode and instance ticks keep the menu open so the checklist
        // updates in place; every other item closes it like a normal menu.
        const bool liveToggle = openMenu == 10 &&
            (e.action == ActLoaderInstance || e.action == ActLoaderToggleAll);
        if (!liveToggle) ClosePopups();
        Do(e.action, e.arg);
        if (liveToggle && openMenu == 10) {
            BuildMenus(*this, 10, popup);
            Invalidate();
        }
        return;
    }
    case ActToggleLayout: OpenMenu(8); return;
    case ActToggleActivity: showActivityBar = !showActivityBar; ClosePopups(); break;
    case ActToggleExplorer:
        toggles[L"showScriptExplorer"] = !IsOn(L"showScriptExplorer");
        if (!settingsSearch.empty()) RebuildSettingsRows();
        ClosePopups();
        break;
    case ActToggleStatus: showStatusBar = !showStatusBar; ClosePopups(); break;
    case ActToggleConsole: ToggleConsole(); return;
    case ActWinMin: if (hwnd) PostMessageW(hwnd, WM_SYSCOMMAND, SC_MINIMIZE, 0); return;
    case ActWinMax: if (hwnd) ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE); return;
    case ActWinClose: if (hwnd) PostMessage(hwnd, WM_CLOSE, 0, 0); return;
    case ActWinPortrait: ResizeWindowDip(1080.0f, 1680.0f); ClosePopups(); break;
    case ActWinLandscape: ResizeWindowDip(1520.0f, 1020.0f); ClosePopups(); break;
    case ActNavEditor: GoPage(Page::Editor); return;
    case ActNavHub:
        GoPage(Page::Hub);
        if (hubSource == 2 && !hubLoaded.load())
            StartHubFetch(false);
        return;
    case ActNavVersions: GoPage(Page::Versions); return;
    case ActNavAccounts: GoPage(Page::Accounts); return;
    case ActNavSettings: GoPage(Page::Settings); return;
    case ActGoHome:
    case ActHomeTab:
        showHome = true;
        page = Page::Editor;
        focus = Focus::None;
        ClosePopups();
        break;
    case ActFullScreen: {
        if (!hwnd) return;
        static bool full = false;
        static LONG_PTR savedStyle = 0;
        static RECT savedRect{};
        static bool hasSaved = false;
        full = !full;
        if (full) {
            savedStyle = GetWindowLongPtr(hwnd, GWL_STYLE);
            GetWindowRect(hwnd, &savedRect);
            hasSaved = true;
            MONITORINFO mi{ sizeof(mi) };
            GetMonitorInfo(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi);
            SetWindowLongPtr(hwnd, GWL_STYLE, savedStyle & ~WS_CAPTION);
            SetWindowPos(hwnd, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top,
                         mi.rcMonitor.right - mi.rcMonitor.left, mi.rcMonitor.bottom - mi.rcMonitor.top,
                         SWP_FRAMECHANGED | SWP_NOACTIVATE);
        } else if (hasSaved) {
            SetWindowLongPtr(hwnd, GWL_STYLE, savedStyle);
            SetWindowPos(hwnd, nullptr, savedRect.left, savedRect.top, savedRect.right - savedRect.left, savedRect.bottom - savedRect.top,
                         SWP_FRAMECHANGED | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        ClosePopups();
        break;
    }
    case ActExplorerSection:
        switch (arg) {
        case 0: libOpen = !libOpen; break;
        case 1: scriptsOpen = !scriptsOpen; break;
        case 2: workspaceOpen = !workspaceOpen; break;
        case 3: autoOpen = !autoOpen; break;
        default: break;
        }
        break;
    case ActExplorerSearch: SetFocus(Focus::ExplorerSearch); break;
    case ActLibraryItem: OpenLibraryItem(arg); return;
    case ActTabSelect:
        if (arg >= 0 && arg < static_cast<int>(tabs.size())) {
            activeTab = arg;
            showHome = false;
            page = Page::Editor;
            focus = ActiveIsScript() ? Focus::Editor : Focus::None;
            ResetCaretBlink();
            ClosePopups();
            SaveTabSession();
        }
        break;
    case ActTabClose: CloseTab(arg); break;
    case ActNewTab:
    case ActNewScript: NewScript(); return;
    case ActCloseCurrent: if (ActiveIsScript()) CloseTab(activeTab); break;
    case ActCloseAll: CloseAllScripts(); break;
    case ActTbRun: StartExecute(); return;
    case ActTbClear: ClearActive(); return;
    case ActTbOpen: OpenFileDialog(); return;
    case ActOpenFile: OpenFileDialog(); return;
    case ActTbSave: SaveActive(false); return;
    case ActSaveAs: SaveActive(true); return;
    case ActTbCopy: CopyActive(); break;
    case ActCopyAll: CopyActive(); break;
    case ActCut: CutActive(); break;
    case ActPaste: PasteActive(); break;
    case ActUndo: UndoActive(); break;
    case ActRedo: RedoActive(); break;
    case ActSelectAll:
        if (ActiveIsScript()) {
            Tab& t = ActiveTab();
            t.anchorLine = 0; t.anchorCol = 0; t.hasSel = true;
            t.caretLine = static_cast<int>(t.lines.size()) - 1;
            t.caretCol = LineLen(t.lines.back());
            ResetCaretBlink();
        }
        break;
    case ActClearBuf:
        ClearActive();
        return;
    case ActTbSnippets:
        if (!ActiveIsScript()) break;
        if (openMenu >= 0) { openMenu = -1; popup.clear(); }
        snippetsOpen = !snippetsOpen;
        break;
    case ActSnippetItem:
        snippetsOpen = false;
        if (arg >= 0 && arg < static_cast<int>(snippets.size()) && ActiveIsScript()) {
            Tab& t = ActiveTab();
            PushUndo(t);
            DeleteSelection(t);
            // Insert snippet as block starting on a fresh line if caret is mid-line.
            if (t.caretCol > 0) {
                std::wstring rest = t.lines[static_cast<size_t>(t.caretLine)].substr(static_cast<size_t>(t.caretCol));
                t.lines[static_cast<size_t>(t.caretLine)].resize(static_cast<size_t>(t.caretCol));
                t.lines.insert(t.lines.begin() + t.caretLine + 1, rest);
                ++t.caretLine; t.caretCol = 0;
            }
            InsertText(snippets[static_cast<size_t>(arg)].code);
            t.dirty = true;
            EnsureCaretVisible();
            Toast(L"Inserted snippet: " + snippets[static_cast<size_t>(arg)].name);
            break;
        }
        break;
    case ActTbClients:
        RefreshNow();
        Toast(L"Process and instance lists refreshed.");
        return;
    case ActTbLaunch:
        StartInject(selectedPid);
        return;
    case ActRunScript: StartExecute(); return;
    case ActClearOutput: ClearOutput(); return;
    case ActCopyOutput: CopyOutput(); return;
    case ActHomeCard:
        switch (arg) {
        case 0: NewScript(); break;
        case 1: GoPage(Page::Hub); break;
        case 2: StartInject(selectedPid); return;
        case 3: GoPage(Page::Settings); break;
        case 4:
            if (RobloxInstalled()) StartRobloxDelete();
            else StartRobloxDownload();
            return;
        default: break;
        }
        return;
    case ActHomeQuick:
        switch (arg) {
        case 0: OpenFileDialog(); return;
        case 1: NewScript(); return;
        case 2: StartInject(selectedPid); return;
        case 3: Do(ActQuickAppearance, 0); return;
        case 4:
            SetClipboardText(hwnd, L"https://discord.gg/xZpganKWrg");
            Toast(L"Discord invite copied to clipboard.");
            break;
        default: break;
        }
        break;
    case ActQuickAppearance:
        settingsCategory = L"Appearance"; appearanceTab = L"Themes"; settingsSearch.clear(); RebuildSettingsRows(); settingsScroll = 0;
        GoPage(Page::Settings);
        return;
    case ActRecentItem:
        if (arg >= 0 && arg < static_cast<int>(recent.size())) {
            std::wstring path = recent[static_cast<size_t>(arg)].path;
            std::wstring content;
            if (!path.empty() && LoadFile(path, content)) {
                std::wstring title = recent[static_cast<size_t>(arg)].title;
                NewScript(title, content, path);
            } else {
                Toast(L"Could not open recent file: " + (path.empty() ? L"(no path)" : path));
            }
        }
        return;
    case ActHomeDiscord:
        SetClipboardText(hwnd, L"https://discord.gg/xZpganKWrg");
        Toast(L"Discord invite copied to clipboard.");
        break;
    case ActDiscord:
        SetClipboardText(hwnd, L"https://discord.gg/xZpganKWrg");
        Toast(L"Discord invite copied to clipboard.");
        break;
    case ActAbout:
        Toast(L"Aurion V1 Loader v1.1.0 \u2014 native Aurion V1 interface");
        break;
    case ActOpenLogs: {
        const std::wstring dir = AurionInstall::LogsDirectory();
        std::error_code ec;
        std::filesystem::create_directories(dir, ec);
        const HINSTANCE launched = ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(launched) > 32) Toast(L"Opened logs folder: " + dir);
        else Toast(L"Logs folder: " + dir);
        break;
    }
    case ActSettingsCategory:
        if (arg >= 0 && arg < static_cast<int>(categories.size())) {
            settingsCategory = categories[static_cast<size_t>(arg)].name;
            settingsSearch.clear();
            if (settingsCategory == L"Appearance") {
                // keep current appearance tab, default Themes
                if (appearanceTab.empty()) appearanceTab = L"Themes";
            }
            settingsScroll = 0;
            RebuildSettingsRows();
            if (focus == Focus::SettingsSearch) focus = Focus::None;
        }
        break;
    case ActSettingsReset:
        for (auto& c : categories) {
            for (auto& r : c.rows) {
                switch (r.type) {
                case SetType::Toggle: toggles[r.id] = (r.minV != 0); break;
                case SetType::Slider: numbers[r.id] = _wtoi(r.key.c_str()); break;
                case SetType::Choice: numbers[r.id] = r.minV; break;
                case SetType::Action: actionValues[r.id] = r.key; break;
                case SetType::Keybind: break;
                }
            }
        }
        for (const wchar_t* t : { L"Background", L"Effects", L"Music" }) {
            for (auto& r : AppearanceRows(t)) {
                if (r.type == SetType::Toggle) toggles[r.id] = (r.minV != 0);
                else if (r.type == SetType::Slider) numbers[r.id] = _wtoi(r.key.c_str());
            }
        }
        selectedTheme = L"Aurion V1";
        if (!themes.empty()) ApplyThemePalette(themes.front());
        multiInstance = IsOn(L"multiInstance");
        config.mcpEnabled = IsOn(L"mcpEnable");
        config.mcpPort = Num(L"mcpPort");
        config.mcpReadOnly = IsOn(L"mcpReadOnly");
        config.mcpBind = Num(L"mcpBind");
        config.themeName = selectedTheme;
        config.multiInstance = multiInstance;
        config.language = L10n::kEnglish;
        config.langAuto = false;
        L10n::SetLanguage(config.language);
        toggles[L"langAuto"] = false;
        numbers[L"langChoice"] = config.language;
        ApplyStartWithWindows(false);
        AurionMusic::Shutdown();
        SetMcpMarker(config.mcpEnabled);
        PersistSettings();
        settingsScroll = 0;
        RebuildSettingsRows();
        Toast(L"Preferences reset to defaults.");
        break;
    case ActSettingsSearch: SetFocus(Focus::SettingsSearch); break;
    case ActSetToggle:
    case ActSetSlider:
    case ActSetChoice:
    case ActSetAction:
    case ActSetKeybind: {
        if (arg < 0 || arg >= static_cast<int>(settingsRows.size())) break;
        SetRow row = settingsRows[static_cast<size_t>(arg)];
        if (action == ActSetToggle) {
            bool on = !IsOn(row.id);
            toggles[row.id] = on;
            if (row.id == L"mcpEnable") {
                config.mcpEnabled = on;
                SetMcpMarker(on);
            } else if (row.id == L"alwaysOnTop" && hwnd) {
                SetWindowPos(hwnd, on ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
            } else if (row.id == L"capturePrivacy" && hwnd) {
                SetWindowDisplayAffinity(hwnd, on ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE);
            } else if (row.id == L"showAccountChip") {
                // reflected on Home
            } else if (row.id == L"multiInstance") {
                multiInstance = on;
                config.multiInstance = on;
            } else if (row.id == L"langAuto") {
                config.langAuto = on;
                if (on) {
                    const int lang = L10n::DetectSystemLanguage();
                    L10n::SetLanguage(lang);
                    numbers[L"langChoice"] = lang;
                }
                config.language = L10n::Language();
                Toast(on ? L"Language set to auto-detect." : L"Language set to manual.");
            } else if (row.id == L"startWithWindows") {
                ApplyStartWithWindows(on);
            }
            PersistSettings();
        } else if (action == ActSetChoice || action == ActSetAction) {
            if (row.type == SetType::Choice && !row.choices.empty()) {
                int next = (Num(row.id) + 1) % static_cast<int>(row.choices.size());
                numbers[row.id] = next;
                if (row.id == L"langChoice") {
                    L10n::SetLanguage(next);
                    config.language = next;
                    config.langAuto = false;
                    toggles[L"langAuto"] = false;
                    Toast(L"Language applied.");
                }
                PersistSettings();
            } else if (row.type == SetType::Action) {
                if (row.id.rfind(L"theme:", 0) == 0) {
                    const std::wstring themeName = row.id.substr(6);
                    const auto it = std::find_if(themes.begin(), themes.end(), [&](const ThemeDef& th) {
                        return th.name == themeName;
                    });
                    if (it != themes.end()) {
                        ApplyThemePalette(*it);
                        PersistSettings();
                        RebuildSettingsRows();
                        Toast(L"Theme applied: " + selectedTheme);
                    }
                } else if (row.id == L"workspaceFolder") {
                    std::error_code ec;
                    std::filesystem::create_directories(AurionInstall::RootDirectory(), ec);
                    ShellExecuteW(nullptr, L"open", AurionInstall::RootDirectory().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    Toast(L"Workspace folder: " + AurionInstall::RootDirectory());
                } else if (row.id == L"cssFile") {
                    std::error_code ec;
                    std::filesystem::create_directories(AurionInstall::RootDirectory(), ec);
                    if (GetFileAttributesW(AurionInstall::CustomCssPath().c_str()) == INVALID_FILE_ATTRIBUTES) {
                        HANDLE f = CreateFileW(AurionInstall::CustomCssPath().c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
                        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
                    }
                    ShellExecuteW(nullptr, L"open", AurionInstall::CustomCssPath().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    Toast(L"Stylesheet: " + AurionInstall::CustomCssPath());
                } else if (row.id == L"excludeAv") {
                    StartExcludeFromAntivirus();
                } else if (row.id == L"licenseManage") Toast(L"Aurion V1 Loader v1.1.0");
            }
        } else if (action == ActSetKeybind) {
            Toast(L"Shortcut: " + row.key);
        }
        break;
    }
    case ActThemeCard: {
        if (arg >= 0 && arg < static_cast<int>(themes.size())) {
            ApplyThemePalette(themes[static_cast<size_t>(arg)]);
            PersistSettings();
            Toast(L"Theme applied: " + selectedTheme);
        }
        break;
    }
    case ActAppearanceTab: {
        static const wchar_t* tabsApp[] = { L"Themes", L"Background", L"Effects", L"Music" };
        if (arg >= 0 && arg < 4) {
            appearanceTab = tabsApp[arg];
            settingsScroll = 0;
            if (appearanceTab == L"Themes") themeSearch.clear();
            RebuildSettingsRows();
        }
        break;
    }
    case ActAppearanceFilter:
        appearanceFilter = arg;
        settingsScroll = 0;
        break;
    case ActThemeSearch: SetFocus(Focus::ThemeSearch); break;
    case ActThemeAction: {
        if (themes.empty()) {
            Toast(L"No theme definitions are loaded.");
            break;
        }
        if (arg == 0) {
            std::error_code ec;
            std::filesystem::create_directories(AurionInstall::ThemesDirectory(), ec);
            auto parseColor = [](const nlohmann::json& j, const char* key, unsigned& out) {
                if (!j.contains(key)) return;
                const auto& v = j[key];
                try {
                    if (v.is_number_integer() || v.is_number_unsigned()) {
                        out = static_cast<unsigned>(v.get<long long>()) & 0xFFFFFFu;
                    } else if (v.is_string()) {
                        std::string s = v.get<std::string>();
                        if (!s.empty() && s[0] == '#') s = s.substr(1);
                        if (!s.empty()) out = static_cast<unsigned>(std::stoul(s, nullptr, 16)) & 0xFFFFFFu;
                    }
                } catch (...) {
                }
            };
            size_t firstIdx = static_cast<size_t>(-1);
            int imported = 0;
            for (const auto& entry : std::filesystem::directory_iterator(AurionInstall::ThemesDirectory(), ec)) {
                if (ec) break;
                if (!entry.is_regular_file(ec)) continue;
                std::wstring ext = entry.path().extension().wstring();
                for (auto& c : ext) c = static_cast<wchar_t>(towlower(c));
                if (ext != L".json") continue;
                std::ifstream in(entry.path(), std::ios::binary);
                if (!in) continue;
                try {
                    nlohmann::json j;
                    in >> j;
                    ThemeDef t = themes.empty() ? ThemeDef{} : themes[0];
                    if (j.contains("name") && j["name"].is_string()) t.name = WideFromUtf8(j["name"].get<std::string>());
                    if (t.name.empty()) t.name = entry.path().stem().wstring();
                    parseColor(j, "bg1", t.bg1);
                    parseColor(j, "bg2", t.bg2);
                    parseColor(j, "panel", t.panel);
                    parseColor(j, "accent", t.accent);
                    parseColor(j, "sidebarText", t.sidebarText);
                    if (j.contains("light") && j["light"].is_boolean()) t.light = j["light"].get<bool>();
                    if (j.contains("animated") && j["animated"].is_boolean()) t.animated = j["animated"].get<bool>();
                    if (j.contains("code") && j["code"].is_array()) {
                        const auto& arr = j["code"];
                        for (size_t i = 0; i < arr.size() && i < 4; ++i) {
                            unsigned c = t.code[i];
                            if (arr[i].is_number_integer() || arr[i].is_number_unsigned()) c = static_cast<unsigned>(arr[i].get<long long>()) & 0xFFFFFFu;
                            else if (arr[i].is_string()) {
                                std::string s = arr[i].get<std::string>();
                                if (!s.empty() && s[0] == '#') s = s.substr(1);
                                try { if (!s.empty()) c = static_cast<unsigned>(std::stoul(s, nullptr, 16)) & 0xFFFFFFu; } catch (...) {}
                            }
                            t.code[i] = c;
                        }
                    }
                    t.cat = 3;
                    const auto exists = std::find_if(themes.begin(), themes.end(), [&](const ThemeDef& th) { return th.name == t.name; });
                    if (exists != themes.end()) continue;
                    themes.push_back(t);
                    if (firstIdx == static_cast<size_t>(-1)) firstIdx = themes.size() - 1;
                    ++imported;
                } catch (...) {
                    continue;
                }
            }
            if (imported > 0 && firstIdx != static_cast<size_t>(-1)) {
                ApplyThemePalette(themes[firstIdx]);
                PersistSettings();
                appearanceFilter = 0;
                RebuildSettingsRows();
                Toast(L"Imported " + std::to_wstring(imported) + L" theme(s) from " + AurionInstall::ThemesDirectory());
            } else {
                Toast(L"Theme import: no new .json theme files found in " + AurionInstall::ThemesDirectory() + L".");
            }
        } else if (arg == 1) {
            std::wstring clip = GetClipboardText(hwnd);
            if (clip.find(L'{') != std::wstring::npos && clip.find(L'}') != std::wstring::npos) {
                ThemeDef t = themes[0];
                t.name = L"Pasted Theme " + std::to_wstring(themes.size() + 1);
                t.cat = 3;
                t.animated = true;
                t.accent = 0xF472B6;
                themes.push_back(t);
                ApplyThemePalette(t);
                PersistSettings();
                Toast(L"Created custom theme: " + t.name);
            } else {
                Toast(L"Clipboard does not contain a theme definition.");
            }
        } else {
            ThemeDef t = themes[0];
            int n = 1;
            for (auto& th : themes) if (th.cat == 3) ++n;
            t.name = L"Custom Theme " + std::to_wstring(n);
            t.cat = 3;
            if (n % 2 == 1) { t.bg1 = 0x101826; t.bg2 = 0x24406B; t.panel = 0x0A101A; t.accent = 0x60A5FA; t.code[0] = 0x93C5FD; t.code[1] = 0xFDE047; t.code[2] = 0xF9A8D4; t.code[3] = 0x86EFAC; }
            else { t.bg1 = 0x1B1024; t.bg2 = 0x4A1D6B; t.panel = 0x120A18; t.accent = 0xE879F9; t.code[0] = 0xF0ABFC; t.code[1] = 0x67E8F9; t.code[2] = 0xFDE047; t.code[3] = 0x86EFAC; }
            themes.push_back(t);
            ApplyThemePalette(t);
            PersistSettings();
            appearanceFilter = 0;
            Toast(L"Created custom theme: " + t.name);
        }
        break;
    }
    case ActHubSource:
        hubSource = arg;
        hubScroll = 0;
        // Entering ScriptBlox for the first time loads the live catalog;
        // previously the source only switched to the seeded placeholders.
        if (hubSource == 2 && !hubLoaded.load())
            StartHubFetch(false);
        break;
    case ActHubFilter:
        if (arg == 0) hubVerifiedOnly = !hubVerifiedOnly;
        else if (arg == 1) hubNoKey = !hubNoKey;
        else if (arg == 2) hubNotPatched = !hubNotPatched;
        hubScroll = 0;
        break;
    case ActHubSort: hubSort = arg; hubScroll = 0; break;
    case ActHubFeaturedToggle: hubFeaturedOpen = !hubFeaturedOpen; hubScroll = 0; break;
    case ActHubPlay: HubPlay(arg); return;
    case ActHubCopy: HubCopyScript(arg); return;
    case ActHubSearch: SetFocus(Focus::HubSearch); break;
    case ActHubRefresh:
        hubScroll = 0;
        StartHubFetch(true);
        break;
    case ActVerTab: verTab = arg; verListScroll = 0; break;
    case ActVerFilter:
        verSideSel = arg;
        verListScroll = 0;
        break;
    case ActVerCheck:
        if (arg == 0) verRunning = !verRunning;
        else if (arg == 1) verLatest = !verLatest;
        verListScroll = 0;
        break;
    case ActVerRefresh:
        RefreshInstalledVersions();
        verListScroll = 0;
        Toast(L"Version list refreshed \u2014 " + std::to_wstring(installedVersions.size()) + L" installed build" +
              (installedVersions.size() == 1 ? L"." : L"s."));
        break;
    case ActVerKill:
        if (processes.empty()) {
            Toast(L"Kill Roblox: no Roblox client is running.");
        } else {
            StartRobloxClose();
            return;
        }
        break;
    case ActVerInput: SetFocus(Focus::VersionsInput); break;
    case ActVerSearch: SetFocus(Focus::VersionsSearch); break;
    case ActVerPreset:
        versionsInput = L"version-43c2aca1168645f1";
        SetFocus(Focus::VersionsInput);
        Toast(L"Recommended version selected.");
        break;
    case ActVerGetIt:
        SetFocus(Focus::VersionsInput);
        break;
    case ActVerDownload: {
        std::wstring hash = versionsInput;
        while (!hash.empty() && (hash.back() == L' ' || hash.back() == L'\t')) hash.pop_back();
        size_t start = 0;
        while (start < hash.size() && hash[start] == L' ') ++start;
        hash = hash.substr(start);
        if (hash.empty()) {
            Toast(L"Enter a version hash, for example version-43c2aca1168645f1.");
        } else if (hash.rfind(L"version-", 0) != 0 || hash.size() < 12) {
            Toast(L"Version hashes start with \"version-\" followed by the build id.");
        } else if (std::find(installedVersions.begin(), installedVersions.end(), hash) != installedVersions.end() ||
                   IsRobloxVersionDetected(hash)) {
            RefreshInstalledVersions();
            Toast(hash + L" is already installed locally.");
        } else {
            Toast(hash + L" is not installed locally. Use Download Roblox in the toolbar or install that build through Roblox first.");
        }
        break;
    }
    case ActAccMulti:
        multiInstance = !multiInstance;
        toggles[L"multiInstance"] = multiInstance;
        config.multiInstance = multiInstance;
        SaveConfig(config);
        break;
    case ActAccRefresh:
        RefreshAccountState();
        accListScroll = 0;
        Toast(L"Account list refreshed \u2014 " + std::to_wstring(accounts.size()) + L" local profile" +
              (accounts.size() == 1 ? L"." : L"s."));
        break;
    case ActAccAdd: {
        std::wstring name;
        do {
            name = L"Account " + std::to_wstring(accNextNumber++);
        } while (std::any_of(accounts.begin(), accounts.end(), [&](const AccountEntry& a) { return a.name == name; }));
        AccountEntry entry;
        entry.name = name;
        entry.id = L"local-" + std::to_wstring(accNextNumber - 1);
        entry.note = L"Local profile";
        entry.lastUsed = GetTickCount64();
        accounts.push_back(entry);
        if (activeAccount.empty()) activeAccount = entry.name;
        accFilter = 0;
        accountsSearch.clear();
        accListScroll = 0;
        PersistAccounts();
        Toast(L"Added local account profile: " + entry.name);
        break;
    }
    case ActAccSearch: SetFocus(Focus::AccountsSearch); break;
    case ActAccFilter: accFilter = arg; accListScroll = 0; break;
    case ActAccSort: accSort = (accSort + 1) % 3; accListScroll = 0; break;
    case ActAccUse:
        if (arg >= 0 && arg < static_cast<int>(accounts.size())) {
            accounts[static_cast<size_t>(arg)].lastUsed = GetTickCount64();
            activeAccount = accounts[static_cast<size_t>(arg)].name;
            PersistAccounts();
            Toast(L"Active account: " + activeAccount);
        }
        break;
    case ActAccRemove:
        if (arg >= 0 && arg < static_cast<int>(accounts.size())) {
            const std::wstring removed = accounts[static_cast<size_t>(arg)].name;
            accounts.erase(accounts.begin() + arg);
            if (activeAccount == removed) activeAccount.clear();
            RefreshAccountState();
            accListScroll = 0;
            PersistAccounts();
            Toast(L"Removed account: " + removed);
        }
        break;
    // ---- loader actions ----
    case ActLoaderProcess: {
        const uint64_t now = GetTickCount64();
        const bool dbl = (lastProcessClickArg == arg &&
                          now - lastProcessClickTick <= static_cast<uint64_t>(GetDoubleClickTime()));
        lastProcessClickArg = arg;
        lastProcessClickTick = now;
        selectedPid = static_cast<uint32_t>(arg);
        if (dbl) { StartInject(selectedPid); return; }
        break;
    }
    case ActLoaderInject:
        StartInject(selectedPid);
        return;
    case ActLoaderInjectAt:
        StartInject(static_cast<uint32_t>(arg));
        return;
    case ActLoaderInstance:
        if (arg >= 0 && arg < static_cast<int>(instances.size())) {
            const std::string& id = instances[static_cast<size_t>(arg)].id;
            if (targetAll) {
                // Picking a row while "All instances" is active narrows the
                // target to just that instance instead of silently ticking it
                // behind the global mode.
                targetAll = false;
                selectedInstances.clear();
                selectedInstances.insert(id);
            } else if (selectedInstances.count(id) != 0) {
                selectedInstances.erase(id);
            } else {
                selectedInstances.insert(id);
            }
        }
        break;
    case ActLoaderToggleAll:
        targetAll = arg != 0;
        break;
    case ActLoaderPing:
        StartPing();
        return;
    case ActLoaderRefresh:
        RefreshNow();
        Toast(L"Process and instance lists refreshed.");
        return;
    case ActLoaderFollow:
        autoScrollLog = !autoScrollLog;
        config.autoScroll = autoScrollLog;
        SaveConfig(config);
        break;
    case ActRobloxDownload:
        StartRobloxDownload();
        return;
    case ActRobloxLaunch:
        StartRobloxLaunch();
        return;
    case ActRobloxClose:
        StartRobloxClose();
        return;
    case ActRobloxDelete:
        StartRobloxDelete();
        return;
    case ActScriptHub:
        hubSource = 2; // ScriptBlox
        hubScroll = 0;
        GoPage(Page::Hub);
        StartHubFetch(false);
        return;
    case ActInstanceMenu:
        OpenMenu(10);
        return;
    case ActConsoleSearch:
        SetFocus(Focus::ConsoleFilter);
        break;
    case ActAutoToggle:
        if (arg == 0) {
            toggles[L"autoExecutePrimary"] = !IsOn(L"autoExecutePrimary");
            Toast(IsOn(L"autoExecutePrimary") ? L"Auto-execute primary script enabled." : L"Auto-execute primary script disabled.");
        } else {
            toggles[L"executeOnJoin"] = !IsOn(L"executeOnJoin");
            Toast(IsOn(L"executeOnJoin") ? L"Execute on join enabled." : L"Execute on join disabled.");
        }
        break;
    case ActConfirmSave:
        ResolveConfirm(2);
        return;
    case ActConfirmDiscard:
        ResolveConfirm(1);
        return;
    case ActConfirmCancel:
        ResolveConfirm(0);
        return;
    case ActStartupOk:
        startupPopup = false;
        break;
    case ActStartupJoin:
        ShellExecuteW(nullptr, L"open", L"https://discord.gg/xZpganKWrg", nullptr, nullptr, SW_SHOWNORMAL);
        startupPopup = false;
        break;
    case ActStartupCopy:
        if (SetClipboardText(hwnd, L"https://discord.gg/xZpganKWrg"))
            startupCopiedUntil = GetTickCount64() + 1600;
        break;
    case ActExcludeAv:
        StartExcludeFromAntivirus();
        break;
    case ActExplorerFile:
        OpenExplorerFile(arg);
        return;
    case ActExplorerFolder: {
        std::error_code ec;
        std::wstring dir = arg == 1 ? AurionInstall::AutoExecuteDirectory()
                        : arg == 2 ? AurionInstall::WorkspaceDirectory()
                        : arg == 3 ? AurionInstall::RootDirectory()
                                   : AurionInstall::ScriptDirectory();
        std::filesystem::create_directories(dir, ec);
        ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        Toast(L"Opened folder: " + dir);
        break;
    }
    default: break;
    }
    UpdateCursor();
    Invalidate();
}

// =====================================================================
// Editor operations
// =====================================================================

void App::PushUndo(Tab& t) {
    Tab::Snap s; s.lines = t.lines; s.line = t.caretLine; s.col = t.caretCol;
    t.undo.push_back(std::move(s));
    if (t.undo.size() > 200) t.undo.erase(t.undo.begin());
    t.redo.clear();
}

void App::NewScript(const std::wstring& title, const std::wstring& content, const std::wstring& path) {
    Tab t;
    t.kind = TabKind::Script;
    if (title.empty()) {
        t.title = L"Script #" + std::to_wstring(nextScriptNumber++);
    } else {
        t.title = title;
    }
    t.path = path;
    SplitLines(content, t.lines);
    t.caretLine = 0; t.caretCol = 0;
    tabs.push_back(std::move(t));
    activeTab = static_cast<int>(tabs.size()) - 1;
    showHome = false;
    page = Page::Editor;
    SetFocus(Focus::Editor);
    ClosePopups();
    if (!path.empty()) {
        std::wstring fileName = path;
        size_t slash = fileName.find_last_of(L"\\/");
        if (slash != std::wstring::npos) fileName = fileName.substr(slash + 1);
        AddRecent(fileName, path);
    }
    SaveTabSession();
    Invalidate();
}

void App::OpenLibraryItem(int index) {
    const int count = static_cast<int>(sizeof(kLibrary) / sizeof(kLibrary[0]));
    if (index < 0 || index >= count) return;
    NewScript(kLibrary[index].name, kLibrary[index].source, L"");
    Toast(std::wstring(L"Loaded library script: ") + kLibrary[index].name);
}

bool App::LoadFile(const std::wstring& path, std::wstring& content) {
    HANDLE f = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER size{};
    if (!GetFileSizeEx(f, &size) || size.QuadPart > 8LL * 1024 * 1024) { CloseHandle(f); return false; }
    std::string bytes(static_cast<size_t>(size.QuadPart), '\0');
    DWORD read = 0;
    if (size.QuadPart > 0 && !ReadFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &read, nullptr)) {
        CloseHandle(f);
        return false;
    }
    CloseHandle(f);
    bytes.resize(read);
    int wlen = MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), nullptr, 0);
    content.assign(static_cast<size_t>(wlen), L'\0');
    if (wlen > 0) MultiByteToWideChar(CP_UTF8, 0, bytes.data(), static_cast<int>(bytes.size()), content.data(), wlen);
    if (content.size() >= 1 && content[0] == 0xFEFF) content.erase(0, 1);
    return true;
}

bool App::SaveFile(const std::wstring& path, const std::wstring& content) {
    int len = WideCharToMultiByte(CP_UTF8, 0, content.data(), static_cast<int>(content.size()), nullptr, 0, nullptr, nullptr);
    std::string bytes(static_cast<size_t>(len), '\0');
    if (len > 0) WideCharToMultiByte(CP_UTF8, 0, content.data(), static_cast<int>(content.size()), bytes.data(), len, nullptr, nullptr);
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    DWORD written = 0;
    BOOL ok = WriteFile(f, bytes.data(), static_cast<DWORD>(bytes.size()), &written, nullptr);
    CloseHandle(f);
    return ok && written == bytes.size();
}

void App::AddRecent(const std::wstring& title, const std::wstring& path) {
    for (size_t i = 0; i < recent.size(); ++i) {
        if (recent[i].path == path) { recent.erase(recent.begin() + static_cast<ptrdiff_t>(i)); break; }
    }
    recent.insert(recent.begin(), RecentItem{ title, path });
    if (recent.size() > 6) recent.pop_back();
}

void App::OpenFileDialog() {
    ClosePopups();
    if (ActiveIsScript() && ActiveTab().dirty) {
        PromptConfirm(ConfirmKind::OpenFile, -1);
        return;
    }
    OpenScriptFromDialog();
}

void App::SaveActive(bool saveAs) {
    if (!ActiveIsScript()) return;
    SaveActiveScript(saveAs);
}

void App::CloseTab(int index) {
    AutosaveDirtyTabs(true);
    if (index < 0 || index >= static_cast<int>(tabs.size())) return;
    if (tabs.size() <= 1) return;
    const Tab& tab = tabs[static_cast<size_t>(index)];
    if (tab.kind == TabKind::Script && tab.dirty) {
        PromptConfirm(ConfirmKind::CloseTab, index);
        return;
    }
    CloseTabNow(index);
}

void App::CloseAllScripts() {
    AutosaveDirtyTabs(true);
    bool anyScript = false;
    for (const Tab& t : tabs) if (t.kind == TabKind::Script) { anyScript = true; break; }
    if (!anyScript) return;
    if (AnyDirty()) {
        PromptConfirm(ConfirmKind::CloseAll, -1);
        return;
    }
    CloseAllNow();
}

void App::InsertText(const std::wstring& text) {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    DeleteSelection(t);
    int tabSpaces = std::max(1, Num(L"tabSize"));
    for (wchar_t ch : text) {
        if (ch == L'\r') continue;
        if (ch == L'\n') {
            std::wstring& line = t.lines[static_cast<size_t>(t.caretLine)];
            int col = std::clamp(t.caretCol, 0, LineLen(line));
            std::wstring rest = line.substr(static_cast<size_t>(col));
            line.resize(static_cast<size_t>(col));
            t.lines.insert(t.lines.begin() + t.caretLine + 1, rest);
            ++t.caretLine;
            t.caretCol = 0;
        } else if (ch == L'\t') {
            int add = tabSpaces - (t.caretCol % tabSpaces);
            std::wstring spaces(static_cast<size_t>(add), L' ');
            std::wstring& line = t.lines[static_cast<size_t>(t.caretLine)];
            int col = std::clamp(t.caretCol, 0, LineLen(line));
            line.insert(static_cast<size_t>(col), spaces);
            t.caretCol = col + add;
        } else if (ch >= 32) {
            std::wstring& line = t.lines[static_cast<size_t>(t.caretLine)];
            int col = std::clamp(t.caretCol, 0, LineLen(line));
            line.insert(static_cast<size_t>(col), 1, ch);
            t.caretCol = col + 1;
        }
    }
    ClearSelection(t);
    t.dirty = true;
    EnsureCaretVisible();
}

void App::ClearActive() {
    if (!ActiveIsScript()) return;
    if (ActiveTab().dirty) {
        PromptConfirm(ConfirmKind::ClearScript, -1);
        return;
    }
    ClearActiveScript();
}

void App::CopyActive() {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    std::wstring text = HasSelection(t) ? SelectionText(t) : JoinLines(t.lines);
    if (SetClipboardText(hwnd, text)) Toast(HasSelection(t) ? L"Selection copied." : L"Script copied to clipboard.");
}

void App::CopyOutput() {
    if (!shared) return;
    // Copy the whole console log (unfiltered, newest snapshot from the sink),
    // one "[time] LEVEL message" line per entry for pasting into a report.
    const auto entries = shared->log.snapshot();
    if (!entries || entries->empty()) {
        Toast(L"No console logs to copy.");
        return;
    }
    auto tag = [](LogLevel level) -> const wchar_t* {
        switch (level) {
        case LogLevel::Success: return L"OK";
        case LogLevel::Warn:    return L"WARN";
        case LogLevel::Error:   return L"ERR";
        case LogLevel::Info:
        default:                return L"INFO";
        }
    };
    std::wstring text;
    text.reserve(entries->size() * 96);
    for (const LogEntry& entry : *entries) {
        text += L"[";
        text += WideFromUtf8(entry.time);
        text += L"] ";
        text += tag(entry.level);
        text += L" ";
        text += WideFromUtf8(entry.text);
        text += L"\r\n";
    }
    text.resize(text.size() - 2);
    if (SetClipboardText(hwnd, text))
        Toast(L"Console logs copied (" + std::to_wstring(entries->size()) + L" entries).");
    else
        Toast(L"Could not copy console logs.");
}

void App::CutActive() {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    std::wstring text = HasSelection(t) ? SelectionText(t) : JoinLines(t.lines);
    if (!SetClipboardText(hwnd, text)) return;
    if (HasSelection(t)) {
        PushUndo(t);
        DeleteSelection(t);
        t.dirty = true;
        EnsureCaretVisible();
        Toast(L"Selection cut.");
    } else {
        ClearActive();
    }
}

void App::PasteActive() {
    if (!ActiveIsScript()) return;
    std::wstring text = GetClipboardText(hwnd);
    if (text.empty()) { Toast(L"Clipboard is empty."); return; }
    Tab& t = ActiveTab();
    PushUndo(t);
    InsertText(text);
    Toast(L"Pasted.");
}

void App::UndoActive() {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    if (t.undo.empty()) { Toast(L"Nothing to undo."); return; }
    Tab::Snap cur; cur.lines = t.lines; cur.line = t.caretLine; cur.col = t.caretCol;
    t.redo.push_back(std::move(cur));
    Tab::Snap s = std::move(t.undo.back());
    t.undo.pop_back();
    t.lines = std::move(s.lines);
    t.caretLine = std::clamp(s.line, 0, static_cast<int>(t.lines.size()) - 1);
    t.caretCol = std::clamp(s.col, 0, LineLen(t.lines[static_cast<size_t>(t.caretLine)]));
    ClearSelection(t);
    t.dirty = true;
    EnsureCaretVisible();
}

void App::RedoActive() {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    if (t.redo.empty()) { Toast(L"Nothing to redo."); return; }
    Tab::Snap cur; cur.lines = t.lines; cur.line = t.caretLine; cur.col = t.caretCol;
    t.undo.push_back(std::move(cur));
    Tab::Snap s = std::move(t.redo.back());
    t.redo.pop_back();
    t.lines = std::move(s.lines);
    t.caretLine = std::clamp(s.line, 0, static_cast<int>(t.lines.size()) - 1);
    t.caretCol = std::clamp(s.col, 0, LineLen(t.lines[static_cast<size_t>(t.caretLine)]));
    ClearSelection(t);
    t.dirty = true;
    EnsureCaretVisible();
}

void App::RunActive() {
    StartExecute();
}

void App::HubPlay(int hubIndex) {
    HubScript s;
    {
        std::lock_guard<std::mutex> lock(hubMutex);
        if (hubIndex < 0 || hubIndex >= static_cast<int>(hub.size())) return;
        s = hub[static_cast<size_t>(hubIndex)];
    }
    std::wstring title = s.title;
    if (title.size() > 32) title = title.substr(0, 30) + L"\u2026";
    if (s.source == L"ScriptBlox") {
        // ScriptBlox entries launch straight from the card: one click executes
        // the fetched source on the selected targets, no editor round-trip.
        if (StartExecuteText(JoinLines(s.lines), false))
            Toast(L"Launching \"" + title + L"\"");
        Invalidate();
        return;
    }
    NewScript(title, JoinLines(s.lines), L"");
    Toast(L"Opened \"" + title + L"\" in the editor.");
}

void App::HubCopyScript(int hubIndex) {
    HubScript s;
    {
        std::lock_guard<std::mutex> lock(hubMutex);
        if (hubIndex < 0 || hubIndex >= static_cast<int>(hub.size())) return;
        s = hub[static_cast<size_t>(hubIndex)];
    }
    if (SetClipboardText(hwnd, JoinLines(s.lines))) Toast(L"Script copied to clipboard.");
}

void App::EnsureCaretVisible() {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    int vis = std::max(1, edVisibleLines);
    if (t.caretLine < t.scrollLine) t.scrollLine = t.caretLine;
    if (t.caretLine >= t.scrollLine + vis) t.scrollLine = t.caretLine - vis + 1;
    if (t.scrollLine < 0) t.scrollLine = 0;
}

void App::SetCaretFromPoint(float x, float y) {
    if (!ActiveIsScript()) return;
    Tab& t = ActiveTab();
    int line = static_cast<int>((y - edTextTop) / edLineH) + t.scrollLine;
    line = std::clamp(line, 0, static_cast<int>(t.lines.size()) - 1);
    float colPos = (x - edTextX) / std::max(1.0f, edCharW);
    int col = std::clamp(static_cast<int>(std::lround(colPos)), 0, LineLen(t.lines[static_cast<size_t>(line)]));
    t.caretLine = line;
    t.caretCol = col;
    ResetCaretBlink();
}

void App::ApplySliderX(float x) {
    auto itTrack = sliderTracks.find(dragSliderId);
    if (itTrack == sliderTracks.end()) return;
    const SetRow* row = nullptr;
    for (auto& r : settingsRows) if (r.id == dragSliderId) { row = &r; break; }
    if (!row) {
        for (auto& r : AppearanceRows(appearanceTab)) if (r.id == dragSliderId) { row = &r; break; }
    }
    if (!row) return;
    const RectF& track = itTrack->second;
    float frac = std::clamp((x - track.left) / std::max(1.0f, W(track)), 0.0f, 1.0f);
    int span = row->maxV - row->minV;
    int step = std::max(1, row->step);
    int value = row->minV + static_cast<int>(std::lround(frac * span / step)) * step;
    value = std::clamp(value, row->minV, row->maxV);
    numbers[dragSliderId] = value;
}

// =====================================================================
// Input
// =====================================================================

void App::OnMouseMove(float x, float y) {
    mx = x; my = y;
    if (openMenu >= 0 && !popup.empty()) {
        int nextSel = -1;
        const int hi = HitAt(x, y);
        if (hi >= 0 && hits[static_cast<size_t>(hi)].action == ActPopupItem)
            nextSel = hits[static_cast<size_t>(hi)].arg;
        if (nextSel != popupSel) {
            popupSel = nextSel;
            Invalidate();
        }
    }
    if (mouseDown && !dragSliderId.empty()) {
        ApplySliderX(x);
        Invalidate();
    } else if (mouseDown && draggingEditor && ActiveIsScript()) {
        Tab& t = ActiveTab();
        int oldLine = t.caretLine, oldCol = t.caretCol;
        SetCaretFromPoint(x, y);
        if (t.caretLine != oldLine || t.caretCol != oldCol) {
            if (!t.hasSel) { t.anchorLine = oldLine; t.anchorCol = oldCol; t.hasSel = true; }
            Invalidate();
        }
    }
    UpdateCursor();
}

void App::OnMouseDown(float x, float y) {
    mx = x; my = y;
    if (StartupAnimating()) {
        FinishStartupAnimation();
        return;
    }
    mouseDown = true;
    int hi = HitAt(x, y);

    if (confirmKind != ConfirmKind::None) {
        if (hi >= 0) {
            const Hit& h = hits[static_cast<size_t>(hi)];
            if (h.action == ActConfirmSave || h.action == ActConfirmDiscard || h.action == ActConfirmCancel)
                Do(h.action, h.arg);
        }
        return;
    }

    if (startupPopup) {
        if (hi >= 0) {
            const Hit& h = hits[static_cast<size_t>(hi)];
            if (h.action == ActStartupOk || h.action == ActStartupJoin || h.action == ActStartupCopy)
                Do(h.action, h.arg);
        }
        return;
    }

    if (openMenu >= 0 || snippetsOpen) {
        if (hi >= 0) {
            const Hit& h = hits[static_cast<size_t>(hi)];
            if (h.action == ActPopupItem || h.action == ActSnippetItem) {
                Do(h.action, h.arg);
                return;
            }
            // Clicking a menu trigger while a popup is open either closes that popup or switches menus.
            if (h.action == ActTitleMenu || h.action == ActToggleLayout || h.action == ActInstanceMenu) {
                Do(h.action, h.arg);
                return;
            }
        }
        if ((openMenu >= 0 && InRect(popupRect, x, y)) || (snippetsOpen && InRect(snippetsRect, x, y))) return;
        ClosePopups();
        Invalidate();
        return;
    }

    if (hi >= 0) {
        const Hit h = hits[static_cast<size_t>(hi)];
        if (h.action == ActSetSlider) {
            if (h.arg >= 0 && h.arg < static_cast<int>(settingsRows.size())) {
                dragSliderId = settingsRows[static_cast<size_t>(h.arg)].id;
                ApplySliderX(x);
                Invalidate();
                return;
            }
        }
        if (h.action == ActExplorerSearch) { SetFocus(Focus::ExplorerSearch); Do(ActNone, 0); Invalidate(); return; }
        if (h.action == ActConsoleSearch) { SetFocus(Focus::ConsoleFilter); Invalidate(); return; }
        if (h.action == ActHubSearch) { SetFocus(Focus::HubSearch); Invalidate(); return; }
        if (h.action == ActSettingsSearch) { SetFocus(Focus::SettingsSearch); Invalidate(); return; }
        if (h.action == ActVerSearch) { SetFocus(Focus::VersionsSearch); Invalidate(); return; }
        if (h.action == ActVerInput) { SetFocus(Focus::VersionsInput); Invalidate(); return; }
        if (h.action == ActAccSearch) { SetFocus(Focus::AccountsSearch); Invalidate(); return; }
        Do(h.action, h.arg);
        return;
    }

    // Click into editor text area
    if (page == Page::Editor && ActiveIsScript() && InRect(editorArea, x, y)) {
        SetFocus(Focus::Editor);
        SetCaretFromPoint(x, y);
        ActiveTab().hasSel = false;
        ActiveTab().anchorLine = ActiveTab().caretLine;
        ActiveTab().anchorCol = ActiveTab().caretCol;
        draggingEditor = true;
        Invalidate();
        return;
    }

    // Clicking empty space clears text-input focus.
    if (focus != Focus::Editor) focus = Focus::None;
    Invalidate();
}

void App::OnMouseUp() {
    mouseDown = false;
    if (!dragSliderId.empty()) {
        PersistSettings();
        dragSliderId.clear();
    }
    draggingEditor = false;
}

void App::OnMouseLeave() {
    mx = -1000.0f; my = -1000.0f;
    UpdateCursor();
    Invalidate();
}

void App::OnWheel(float x, float y, float delta) {
    if (startupPopup) return;
    float notches = delta / 120.0f;
    if (confirmKind != ConfirmKind::None) return;
    if (page == Page::Editor && x < EditorMainX(*this)) {
        if (InRect(sidebarScrollArea, x, y) && sidebarMaxScroll > 0.0f) {
            sidebarScroll = std::clamp(sidebarScroll - notches * 54.0f, 0.0f, sidebarMaxScroll);
            Invalidate();
        }
        return;
    }
    if (page == Page::Editor && showConsole && InRect(consoleArea, x, y)) {
        if (delta > 0.0f && autoScrollLog) {
            autoScrollLog = false;
            config.autoScroll = false;
        }
        consoleScroll = std::clamp(consoleScroll + notches * 54.0f, 0.0f, consoleMaxScroll);
        Invalidate();
        return;
    }
    if (page == Page::Editor) {
        if (ActiveIsScript()) {
            Tab& t = ActiveTab();
            t.scrollLine -= static_cast<int>(notches * 3.0f);
            int maxScroll = std::max(0, static_cast<int>(t.lines.size()) - std::max(1, edVisibleLines));
            t.scrollLine = std::clamp(t.scrollLine, 0, maxScroll);
        } else {
            welcomeScroll = std::clamp(welcomeScroll - notches * 70.0f, 0.0f, welcomeMaxScroll);
        }
    } else if (page == Page::Hub) {
        hubScroll = std::clamp(hubScroll - notches * 80.0f, 0.0f, hubMaxScroll);
    } else if (page == Page::Settings) {
        settingsScroll = std::clamp(settingsScroll - notches * 80.0f, 0.0f, settingsMaxScroll);
    } else if (page == Page::Versions && InRect(verListArea, x, y)) {
        verListScroll = std::clamp(verListScroll - notches * 54.0f, 0.0f, verListMaxScroll);
    } else if (page == Page::Accounts && InRect(accListArea, x, y)) {
        accListScroll = std::clamp(accListScroll - notches * 54.0f, 0.0f, accListMaxScroll);
    }
    Invalidate();
}

void App::OnChar(wchar_t ch) {
    if (startupPopup) return;
    if (focus == Focus::Editor) {
        if (ch >= 32 && ch != 127) {
            if (!ActiveIsScript()) return;
            Tab& t = ActiveTab();
            PushUndo(t);
            InsertText(std::wstring(1, ch));
            ResetCaretBlink();
            Invalidate();
        }
        return;
    }
    if (focus == Focus::None) return;
    if (focus == Focus::VersionsInput) {
        if (ch >= 32 && ch != 127) {
            versionsInput.push_back(ch);
            ResetCaretBlink();
            Invalidate();
        }
        return;
    }
    if (ch >= 32 && ch != 127) {
        FocusText().push_back(ch);
        if (focus == Focus::SettingsSearch) {
            RebuildSettingsRows();
            settingsScroll = 0;
        } else if (focus == Focus::VersionsSearch) {
            verListScroll = 0;
        } else if (focus == Focus::AccountsSearch) {
            accListScroll = 0;
        }
        ResetCaretBlink();
        Invalidate();
    }
}

void App::OnKeyDown(int vk, bool ctrl, bool shift, bool alt) {
    (void)alt;
    if (StartupAnimating()) {
        FinishStartupAnimation();
        return;
    }
    if (startupPopup) {
        if (vk == VK_RETURN || vk == VK_ESCAPE || vk == VK_SPACE) {
            startupPopup = false;
            UpdateCursor();
            Invalidate();
        }
        return;
    }
    if (confirmKind != ConfirmKind::None) {
        if (vk == VK_ESCAPE) ResolveConfirm(0);
        else if (vk == VK_RETURN) ResolveConfirm(2);
        return;
    }
    // Global shortcuts
    if (ctrl && vk == VK_RETURN) { StartExecute(); return; }
    if (ctrl && vk == VK_OEM_3) { ToggleConsole(); return; }
    if (ctrl && !shift && vk == 'N') { Do(ActNewScript, 0); return; }
    if (ctrl && vk == 'O') { OpenFileDialog(); return; }
    if (ctrl && vk == 'S') { SaveActive(shift); return; }
    if (ctrl && vk == 'W') {
        if (shift) CloseAllScripts();
        else { int cur = activeTab; if (ActiveIsScript()) CloseTab(cur); }
        return;
    }
    if (ctrl && vk == 0xBC /* VK_OEM_COMMA */) { GoPage(Page::Settings); return; }
    if (ctrl && shift && vk == 'H') { hubSource = 2; hubScroll = 0; GoPage(Page::Hub); StartHubFetch(false); return; }
    if (vk == VK_OEM_2 && page == Page::Hub && focus == Focus::None) { SetFocus(Focus::HubSearch); Invalidate(); return; }
    if (vk == VK_F5) { RunActive(); return; }
    if (vk == VK_F11) { Do(ActFullScreen, 0); return; }
    if (vk == VK_ESCAPE) {
        if (openMenu >= 0 || snippetsOpen) { ClosePopups(); Invalidate(); return; }
        if (focus != Focus::None && focus != Focus::Editor) {
            focus = Focus::None;
            Invalidate();
            return;
        }
        return;
    }

    // Popup keyboard nav: Up/Down cycle enabled rows, Enter activates.
    if (openMenu >= 0 && !popup.empty()) {
        if (vk == VK_DOWN || vk == VK_UP) {
            const int count = static_cast<int>(popup.size());
            if (count > 0) {
                int idx = popupSel;
                for (int step = 0; step < count; ++step) {
                    idx = (vk == VK_DOWN) ? (idx + 1) % count : (idx <= 0 ? count - 1 : idx - 1);
                    if (idx < 0) idx = count - 1;
                    const MenuEntry& e = popup[static_cast<size_t>(idx)];
                    if (!e.separator && e.enabled && e.action != 0) {
                        popupSel = idx;
                        Invalidate();
                        return;
                    }
                }
            }
        } else if (vk == VK_RETURN && popupSel >= 0 && popupSel < static_cast<int>(popup.size())) {
            const MenuEntry& e = popup[static_cast<size_t>(popupSel)];
            if (!e.separator && e.enabled && e.action != 0) {
                Do(ActPopupItem, popupSel);
                return;
            }
        }
    }

    // Non-editor text inputs
    if (focus != Focus::Editor && focus != Focus::None) {
        if (vk == VK_BACK) {
            std::wstring& text = FocusText();
            if (!text.empty()) {
                text.pop_back();
                if (focus == Focus::SettingsSearch) { RebuildSettingsRows(); settingsScroll = 0; }
                else if (focus == Focus::VersionsSearch) verListScroll = 0;
                else if (focus == Focus::AccountsSearch) accListScroll = 0;
                ResetCaretBlink();
                Invalidate();
            }
            return;
        }
        if (vk == VK_RETURN) {
            if (focus == Focus::VersionsInput) Do(ActVerDownload, 0);
            else if (focus == Focus::HubSearch) {
                // Catalog search is local over the fully prefetched ScriptBlox
                // catalog; Enter just commits the filter and releases focus.
                hubScroll = 0;
                focus = Focus::None;
                Invalidate();
            } else {
                focus = Focus::None;
                Invalidate();
            }
            return;
        }
        if (ctrl && vk == 'V') {
            std::wstring clip = GetClipboardText(hwnd);
            for (auto& c : clip) if (c == L'\r' || c == L'\n') c = L' ';
            FocusText() += clip;
            if (focus == Focus::SettingsSearch) RebuildSettingsRows();
            ResetCaretBlink();
            Invalidate();
            return;
        }
        if (ctrl && vk == 'A') {
            // select-all not supported in single-line fields; no-op
            return;
        }
        return;
    }

    if (focus != Focus::Editor || !ActiveIsScript()) return;
    Tab& t = ActiveTab();

    if (ctrl && vk == 'A') {
        t.anchorLine = 0; t.anchorCol = 0; t.hasSel = true;
        t.caretLine = static_cast<int>(t.lines.size()) - 1;
        t.caretCol = LineLen(t.lines.back());
        ResetCaretBlink();
        Invalidate();
        return;
    }
    if (ctrl && vk == 'C') { CopyActive(); return; }
    if (ctrl && vk == 'X') { CutActive(); return; }
    if (ctrl && vk == 'V') { PasteActive(); return; }
    if (ctrl && vk == 'Z') { if (shift) RedoActive(); else UndoActive(); Invalidate(); return; }
    if (ctrl && vk == 'Y') { RedoActive(); Invalidate(); return; }

    auto beginEdit = [&]() {
        PushUndo(t);
        DeleteSelection(t);
    };
    auto moveCaret = [&](int nl, int nc, bool extend) {
        nl = std::clamp(nl, 0, static_cast<int>(t.lines.size()) - 1);
        nc = std::clamp(nc, 0, LineLen(t.lines[static_cast<size_t>(nl)]));
        if (extend) {
            if (!t.hasSel) { t.anchorLine = t.caretLine; t.anchorCol = t.caretCol; t.hasSel = true; }
            t.caretLine = nl; t.caretCol = nc;
        } else {
            t.caretLine = nl; t.caretCol = nc;
            ClearSelection(t);
        }
        ResetCaretBlink();
        EnsureCaretVisible();
    };

    switch (vk) {
    case VK_BACK:
        if (HasSelection(t)) { beginEdit(); t.dirty = true; }
        else if (t.caretCol > 0) {
            PushUndo(t);
            t.lines[static_cast<size_t>(t.caretLine)].erase(static_cast<size_t>(t.caretCol - 1), 1);
            --t.caretCol; t.dirty = true;
        } else if (t.caretLine > 0) {
            PushUndo(t);
            int prev = t.caretLine - 1;
            int col = LineLen(t.lines[static_cast<size_t>(prev)]);
            t.lines[static_cast<size_t>(prev)] += t.lines[static_cast<size_t>(t.caretLine)];
            t.lines.erase(t.lines.begin() + t.caretLine);
            t.caretLine = prev; t.caretCol = col; t.dirty = true;
        }
        break;
    case VK_DELETE:
        if (HasSelection(t)) { beginEdit(); t.dirty = true; }
        else if (t.caretCol < LineLen(t.lines[static_cast<size_t>(t.caretLine)])) {
            PushUndo(t);
            t.lines[static_cast<size_t>(t.caretLine)].erase(static_cast<size_t>(t.caretCol), 1);
            t.dirty = true;
        } else if (t.caretLine + 1 < static_cast<int>(t.lines.size())) {
            PushUndo(t);
            t.lines[static_cast<size_t>(t.caretLine)] += t.lines[static_cast<size_t>(t.caretLine + 1)];
            t.lines.erase(t.lines.begin() + t.caretLine + 1);
            t.dirty = true;
        }
        break;
    case VK_RETURN: {
        PushUndo(t);
        DeleteSelection(t);
        std::wstring& line = t.lines[static_cast<size_t>(t.caretLine)];
        int col = std::clamp(t.caretCol, 0, LineLen(line));
        // Auto-indent: carry leading whitespace of the current line.
        int indent = 0;
        while (indent < col && (line[static_cast<size_t>(indent)] == L' ' || line[static_cast<size_t>(indent)] == L'\t')) ++indent;
        std::wstring rest = line.substr(static_cast<size_t>(col));
        line.resize(static_cast<size_t>(col));
        std::wstring next = line.substr(0, static_cast<size_t>(indent)) + rest;
        t.lines.insert(t.lines.begin() + t.caretLine + 1, next);
        ++t.caretLine;
        t.caretCol = indent;
        t.dirty = true;
        EnsureCaretVisible();
        break;
    }
    case VK_TAB: {
        PushUndo(t);
        DeleteSelection(t);
        int tabSpaces = std::max(1, Num(L"tabSize"));
        int add = tabSpaces - (t.caretCol % tabSpaces);
        t.lines[static_cast<size_t>(t.caretLine)].insert(static_cast<size_t>(t.caretCol), static_cast<size_t>(add), L' ');
        t.caretCol += add;
        t.dirty = true;
        break;
    }
    case VK_LEFT:
        if (!shift && HasSelection(t)) { int sl, sc, el, ec; NormalizeSel(t, sl, sc, el, ec); (void)el; (void)ec; moveCaret(sl, sc, false); }
        else if (ctrl) {
            int col = t.caretCol;
            const std::wstring& line = t.lines[static_cast<size_t>(t.caretLine)];
            while (col > 0 && line[static_cast<size_t>(col - 1)] == L' ') --col;
            while (col > 0 && line[static_cast<size_t>(col - 1)] != L' ') --col;
            moveCaret(t.caretLine, col, shift);
        } else if (t.caretCol > 0) moveCaret(t.caretLine, t.caretCol - 1, shift);
        else if (t.caretLine > 0) moveCaret(t.caretLine - 1, LineLen(t.lines[static_cast<size_t>(t.caretLine - 1)]), shift);
        break;
    case VK_RIGHT:
        if (!shift && HasSelection(t)) { int sl, sc, el, ec; NormalizeSel(t, sl, sc, el, ec); moveCaret(el, ec, false); }
        else if (ctrl) {
            int col = t.caretCol;
            int len = LineLen(t.lines[static_cast<size_t>(t.caretLine)]);
            const std::wstring& line = t.lines[static_cast<size_t>(t.caretLine)];
            while (col < len && line[static_cast<size_t>(col)] == L' ') ++col;
            while (col < len && line[static_cast<size_t>(col)] != L' ') ++col;
            moveCaret(t.caretLine, col, shift);
        } else if (t.caretCol < LineLen(t.lines[static_cast<size_t>(t.caretLine)])) moveCaret(t.caretLine, t.caretCol + 1, shift);
        else if (t.caretLine + 1 < static_cast<int>(t.lines.size())) moveCaret(t.caretLine + 1, 0, shift);
        break;
    case VK_UP:
        if (t.caretLine > 0) moveCaret(t.caretLine - 1, t.caretCol, shift);
        break;
    case VK_DOWN:
        if (t.caretLine + 1 < static_cast<int>(t.lines.size())) moveCaret(t.caretLine + 1, t.caretCol, shift);
        break;
    case VK_HOME:
        if (ctrl) moveCaret(0, 0, shift);
        else moveCaret(t.caretLine, 0, shift);
        break;
    case VK_END:
        if (ctrl) moveCaret(static_cast<int>(t.lines.size()) - 1, LineLen(t.lines.back()), shift);
        else moveCaret(t.caretLine, LineLen(t.lines[static_cast<size_t>(t.caretLine)]), shift);
        break;
    case VK_PRIOR: { // Page Up
        int nl = std::max(0, t.caretLine - std::max(1, edVisibleLines - 1));
        moveCaret(nl, t.caretCol, shift);
        break;
    }
    case VK_NEXT: { // Page Down
        int nl = std::min(static_cast<int>(t.lines.size()) - 1, t.caretLine + std::max(1, edVisibleLines - 1));
        moveCaret(nl, t.caretCol, shift);
        break;
    }
    default:
        return;
    }
    UpdateCursor();
    Invalidate();
}
