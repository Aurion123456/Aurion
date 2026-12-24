#include "renderer/graphics.hpp"

#include "client/env/libs/drawing/drawing.hpp"
#include "client/env/libs/drawing/helpers/immediate.hpp"
#include "client/env/libs/luaui/luaui.hpp"
#include "core/diagnostics/log.hpp"
#include "core/features/feature_gates.hpp"
#include "core/scheduler/scheduler.hpp"
#include "renderer/render_chain.hpp"
#include "renderer/ui/ui.hpp"

#include <imgui/addons/imgui_notify.h>
#include <intrin.h>
#include <tlhelp32.h>
#include <wincodec.h>

#include <filesystem>
#include <fstream>
#include <thread>

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

std::atomic<float> module::core::graphics::c_graphics::dpi_scale{1.0f};
std::atomic<bool> module::core::graphics::c_graphics::show_ui{false};
std::atomic<int> module::core::graphics::c_graphics::vsync_override{-1};
std::atomic<bool> module::core::graphics::c_graphics::capturing_toggle_key{false};

namespace
{
std::atomic<UINT> g_toggle_key{VK_INSERT};
std::atomic<bool> g_toggle_key_loaded{false};

std::filesystem::path get_toggle_key_path()
{
    if (!Shared::workspace_folder.empty())
        return Shared::workspace_folder.parent_path() / "toggle_key.txt";
    return {};
}
} // namespace

UINT module::core::graphics::c_graphics::get_toggle_key()
{
    if (!g_toggle_key_loaded.exchange(true, std::memory_order_acq_rel))
    {
        const auto path = get_toggle_key_path();
        if (!path.empty())
        {
            std::ifstream in(path);
            unsigned int saved = 0;
            if (in >> saved && saved >= 0x08 && saved <= 0xFE)
                g_toggle_key.store(static_cast<UINT>(saved), std::memory_order_release);
        }
    }
    return g_toggle_key.load(std::memory_order_acquire);
}

void module::core::graphics::c_graphics::set_toggle_key(UINT vk)
{
    if (vk < 0x08 || vk > 0xFE || vk == VK_ESCAPE)
        return;
    g_toggle_key.store(vk, std::memory_order_release);
    g_toggle_key_loaded.store(true, std::memory_order_release);
    const auto path = get_toggle_key_path();
    if (!path.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(path.parent_path(), ec);
        std::ofstream out(path, std::ios::trunc);
        if (out)
            out << static_cast<unsigned int>(vk);
    }
}

std::string module::core::graphics::c_graphics::get_toggle_key_name(UINT vk)
{
    switch (vk)
    {
    case VK_INSERT:
        return "Insert";
    case VK_DELETE:
        return "Delete";
    case VK_HOME:
        return "Home";
    case VK_END:
        return "End";
    case VK_PRIOR:
        return "PageUp";
    case VK_NEXT:
        return "PageDown";
    case VK_RSHIFT:
        return "Right Shift";
    case VK_LSHIFT:
        return "Left Shift";
    case VK_SHIFT:
        return "Shift";
    case VK_RCONTROL:
        return "Right Ctrl";
    case VK_CONTROL:
        return "Ctrl";
    case VK_RMENU:
        return "Right Alt";
    case VK_MENU:
        return "Alt";
    case VK_TAB:
        return "Tab";
    case VK_OEM_3:
        return "~";
    default:
        break;
    }
    if (vk >= VK_F1 && vk <= VK_F12)
        return "F" + std::to_string(vk - VK_F1 + 1);
    const UINT scan = MapVirtualKeyA(vk, MAPVK_VK_TO_VSC);
    char name[64] = {};
    if (scan && GetKeyNameTextA(static_cast<LONG>(scan << 16), name, sizeof(name)) > 0)
        return std::string(name);
    char buf[32] = {};
    snprintf(buf, sizeof(buf), "VK 0x%02X", vk);
    return buf;
}

namespace
{
void install_raw_input_hooks();
void set_overlay_cursor(bool enabled);

template <typename T> void release_probe_reference(T*& object)
{
    T* owned = object;
    object = nullptr;
    if (!owned)
        return;
    __try
    {
        owned->Release();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

bool acquire_render_device(IDXGISwapChain* swapchain, DXGI_SWAP_CHAIN_DESC& desc, ID3D11Device*& device,
                           ID3D11DeviceContext*& context)
{
    device = nullptr;
    context = nullptr;
    desc = {};
    bool acquired = false;
    // Keep SEH in this leaf helper; initialization owns C++ objects.
    __try
    {
        if (SUCCEEDED(swapchain->GetDesc(&desc)) && IsWindow(desc.OutputWindow) &&
            SUCCEEDED(swapchain->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&device))) && device)
        {
            device->GetImmediateContext(&context);
            acquired = context != nullptr;
        }
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
        acquired = false;
    }
    if (!acquired)
    {
        release_probe_reference(context);
        release_probe_reference(device);
    }
    return acquired;
}

// Decodes an image byte string (PNG, JPEG, BMP, GIF, ...) through WIC and
// uploads it as a D3D11 shader resource view for Drawing.Image objects.
void* upload_drawing_image(const void* data, size_t size, int* out_w, int* out_h)
{
    if (out_w)
        *out_w = 0;
    if (out_h)
        *out_h = 0;

    auto* renderer = module::core::graphics::graphics.get();
    if (!data || size == 0 || size > MAXDWORD || !renderer || !renderer->d3d11_device)
        return nullptr;

    const HRESULT com_result = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    const bool com_initialized = SUCCEEDED(com_result);

    IWICImagingFactory* factory = nullptr;
    IWICStream* stream = nullptr;
    IWICBitmapDecoder* decoder = nullptr;
    IWICBitmapFrameDecode* frame = nullptr;
    IWICFormatConverter* converter = nullptr;
    ID3D11Texture2D* texture = nullptr;
    ID3D11ShaderResourceView* view = nullptr;
    std::vector<BYTE> pixels;

    do
    {
        if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
            break;
        if (FAILED(factory->CreateStream(&stream)))
            break;
        if (FAILED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<void*>(data)),
                                                static_cast<DWORD>(size))))
            break;
        if (FAILED(factory->CreateDecoderFromStream(stream, nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
            break;
        if (FAILED(decoder->GetFrame(0, &frame)))
            break;
        if (FAILED(factory->CreateFormatConverter(&converter)))
            break;
        if (FAILED(converter->Initialize(frame, GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0,
                                         WICBitmapPaletteTypeCustom)))
            break;

        UINT width = 0;
        UINT height = 0;
        if (FAILED(converter->GetSize(&width, &height)) || width == 0 || height == 0 || width > 16384 || height > 16384)
            break;
        if (static_cast<uint64_t>(width) * height > 64ull * 1024 * 1024)
            break;

        const UINT stride = width * 4;
        const UINT byte_count = stride * height;
        try
        {
            pixels.resize(byte_count);
        }
        catch (...)
        {
            break;
        }
        if (FAILED(converter->CopyPixels(nullptr, stride, byte_count, pixels.data())))
            break;

        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA sub{};
        sub.pSysMem = pixels.data();
        sub.SysMemPitch = stride;

        if (FAILED(renderer->d3d11_device->CreateTexture2D(&desc, &sub, &texture)))
            break;
        if (FAILED(renderer->d3d11_device->CreateShaderResourceView(texture, nullptr, &view)))
            break;

        if (out_w)
            *out_w = static_cast<int>(width);
        if (out_h)
            *out_h = static_cast<int>(height);
    } while (false);

    if (texture)
        texture->Release();
    if (converter)
        converter->Release();
    if (frame)
        frame->Release();
    if (decoder)
        decoder->Release();
    if (stream)
        stream->Release();
    if (factory)
        factory->Release();
    if (com_initialized)
        CoUninitialize();

    return view;
}

void release_drawing_image(void* resource)
{
    if (resource)
        static_cast<ID3D11ShaderResourceView*>(resource)->Release();
}

// ImGui_ImplDX11_* run against a device that may already be dead after
// DXGI_ERROR_DEVICE_REMOVED; SEH-guard so a stale backend pointer can't take
// the render thread down with it.
void imgui_dx11_shutdown_safe()
{
    __try
    {
        ImGui_ImplDX11_Shutdown();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

void imgui_dx11_init_safe(ID3D11Device* device, ID3D11DeviceContext* context)
{
    __try
    {
        ImGui_ImplDX11_Init(device, context);
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}

void imgui_dx11_device_objects_safe(bool create)
{
    __try
    {
        if (create)
            ImGui_ImplDX11_CreateDeviceObjects();
        else
            ImGui_ImplDX11_InvalidateDeviceObjects();
    }
    __except (EXCEPTION_EXECUTE_HANDLER)
    {
    }
}
} // namespace

ID3D11Device* module::core::graphics::c_graphics::get_device()
{
    return graphics->d3d11_device;
}

void module::core::graphics::c_graphics::initialize()
{
    if (is_initialized)
        return;

    detail::SwapChainCandidate candidate{};
    DXGI_SWAP_CHAIN_DESC desc{};
    ID3D11Device* acquired_device = nullptr;
    ID3D11DeviceContext* acquired_context = nullptr;
    bool ready = false;
    constexpr size_t maximum_attempts = 300;
    for (size_t attempt = 0; attempt < maximum_attempts; ++attempt)
    {
        const uintptr_t render_job = task_scheduler::GetJobByTypeName("RenderJob");
        if (detail::resolve_swapchain(render_job, candidate) &&
            acquire_render_device(candidate.swapchain, desc, acquired_device, acquired_context))
        {
            ready = true;
            break;
        }
        Sleep(100);
    }
    if (!ready)
    {
        LOGF("Graphics", "RenderJob swapchain was not ready after 30 seconds; initialization skipped");
        return;
    }
    swapchain = candidate.swapchain;
    window_handle = desc.OutputWindow;
    d3d11_device = acquired_device;
    d3d11_devicecontext = acquired_context;

    void** orig_vtable = candidate.vtable;
    constexpr size_t vtable_size = 18;

    if (!shadow_vtable)
        shadow_vtable = new void*[vtable_size];
    memcpy(shadow_vtable, orig_vtable, sizeof(void*) * vtable_size);

    org_present = reinterpret_cast<present_t>(orig_vtable[8]);
    shadow_vtable[8] = reinterpret_cast<void*>(&hk_present);

    org_resize_buffer = reinterpret_cast<resize_buffer_t>(orig_vtable[13]);
    shadow_vtable[13] = reinterpret_cast<void*>(&hk_resize_buffers);

    *reinterpret_cast<void***>(swapchain) = shadow_vtable;

    org_window_proc = reinterpret_cast<WNDPROC>(
        SetWindowLongPtrW(window_handle, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hk_wndproc)));

    install_raw_input_hooks();

    is_initialized = true;
    LOGF("Graphics", "Renderer initialized with the current RenderView offsets");
}

bool module::core::graphics::c_graphics::initialize_imgui()
{
    static bool init_failed = false;
    if (init_failed)
        return false;

    if (!ImGui::GetCurrentContext())
        ImGui::CreateContext();

    ImGuiIO& io = ImGui::GetIO();
    io.ConfigFlags |= ImGuiConfigFlags_DockingEnable;
    io.ConfigDockingWithShift = false;
    io.ConfigDockingTransparentPayload = true;
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;

    // GetDeviceCaps returns 0 for a null/invalid DC; a zero scale would make
    // every font and style size zero and poison the layout.
    int dpi = 96;
    if (HDC hdc = GetDC(window_handle))
    {
        const int measured = GetDeviceCaps(hdc, LOGPIXELSX);
        ReleaseDC(window_handle, hdc);
        if (measured >= 48 && measured <= 768)
            dpi = measured;
    }
    dpi_scale.store(dpi / 96.0f, std::memory_order_relaxed);

    {
        std::lock_guard<std::mutex> lock(rtvMutex);
        if (!d3d11_rendertargetview)
        {
            ID3D11Texture2D* bb = nullptr;
            if (FAILED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))))
                return false;
            const HRESULT createHr = d3d11_device->CreateRenderTargetView(bb, nullptr, &d3d11_rendertargetview);
            bb->Release();
            if (FAILED(createHr))
                return false;
        }
    }

    ImGui_ImplWin32_Init(window_handle);
    ImGui_ImplDX11_Init(d3d11_device, d3d11_devicecontext);

    // Real's menu draws with Segoe UI and merges Segoe UI Emoji over it, which
    // is what gives its labels the coloured icons; the editor uses Consolas.
    // Everything is loaded defensively so a machine without a font still runs
    // with the built-in bitmap font instead of asserting.
    static auto font_exists = [](const char* path) -> bool
    {
        const DWORD attributes = GetFileAttributesA(path);
        return attributes != INVALID_FILE_ATTRIBUTES;
    };

    static const ImWchar ui_ranges[] = {
        0x0020, 0x00FF, // basic latin + latin supplement
        0x0100, 0x024F, // latin extended
        0x0370, 0x03FF, // greek
        0x0400, 0x04FF, // cyrillic
        0x2000, 0x206F, // general punctuation
        0x20A0, 0x20CF, // currency
        0x2190, 0x21FF, // arrows
        0x2200, 0x22FF, // math
        0x2500, 0x257F, // box drawing
        0,
    };
    static const ImWchar icon_ranges[] = {
        0xE700,
        0xEC00, // Segoe MDL2 Assets private-use icon block
        0,
    };

    const float scale = dpi_scale.load(std::memory_order_relaxed);
    const float font_size = 15.5f * scale;

    ImFontConfig main_cfg;
    main_cfg.OversampleH = 3;
    main_cfg.OversampleV = 2;
    main_cfg.PixelSnapH = true;
    main_cfg.RasterizerMultiply = 1.12f;

    ImFont* ui_font = nullptr;
    if (font_exists("C:\\Windows\\Fonts\\seguisb.ttf"))
        ui_font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\seguisb.ttf", font_size, &main_cfg, ui_ranges);
    else if (font_exists("C:\\Windows\\Fonts\\segoeui.ttf"))
        ui_font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", font_size, &main_cfg, ui_ranges);

    if (!ui_font)
        ui_font = io.Fonts->AddFontDefault();

    if (font_exists("C:\\Windows\\Fonts\\segmdl2.ttf"))
    {
        ImFontConfig icon_cfg;
        icon_cfg.MergeMode = true;
        icon_cfg.OversampleH = 2;
        icon_cfg.OversampleV = 2;
        icon_cfg.PixelSnapH = true;
        io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segmdl2.ttf", font_size, &icon_cfg, icon_ranges);
    }

    ImFont* mono_font = nullptr;
    if (font_exists("C:\\Windows\\Fonts\\consola.ttf"))
    {
        ImFontConfig mono_cfg;
        mono_cfg.OversampleH = 3;
        mono_cfg.OversampleV = 2;
        mono_cfg.PixelSnapH = true;
        mono_font =
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\consola.ttf", 14.5f * scale, &mono_cfg, ui_ranges);
    }

    ImFont* bold_font = nullptr;
    if (font_exists("C:\\Windows\\Fonts\\segoeuib.ttf"))
    {
        ImFontConfig bold_cfg;
        bold_cfg.OversampleH = 3;
        bold_cfg.OversampleV = 2;
        bold_cfg.PixelSnapH = true;
        bold_cfg.RasterizerMultiply = 1.15f;
        bold_font =
            io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeuib.ttf", 16.0f * dpi_scale.load(std::memory_order_relaxed),
                                         &bold_cfg, ui_ranges);
    }

    // Appended last so the indices used by the rest of the UI remain stable.
    // Regular Segoe UI backs the "System" font and, as a substitute for the
    // unavailable IBM Plex Sans, "Plex" as well.
    ImFont* system_font = nullptr;
    if (font_exists("C:\\Windows\\Fonts\\segoeui.ttf"))
        system_font = io.Fonts->AddFontFromFileTTF("C:\\Windows\\Fonts\\segoeui.ttf", font_size, &main_cfg, ui_ranges);

    if (!io.Fonts->Build())
    {
        // Backends are already initialised; retrying would re-add fonts and
        // leak backend state on every frame.
        init_failed = true;
        LOGF("Graphics", "ImGui font atlas build failed; overlay disabled");
        return false;
    }

    // Hook the standard Drawing library up to the renderer. Drawing objects
    // use screen-space coordinates, matching Camera.ViewportSize, so no DPI
    // scaling is applied to their positions.
    Drawing::g_dpiScale = 1.0f;
    Drawing::g_UploadImageFn = &upload_drawing_image;
    Drawing::g_ReleaseImageFn = &release_drawing_image;
    ImFont* fallback_font = ui_font ? ui_font : (io.Fonts->Fonts.Size > 0 ? io.Fonts->Fonts[0] : nullptr);
    Drawing::g_Fonts[0] = fallback_font;
    Drawing::g_Fonts[1] = system_font ? system_font : fallback_font;
    Drawing::g_Fonts[2] = system_font ? system_font : fallback_font;
    Drawing::g_Fonts[3] = mono_font ? mono_font : fallback_font;
    (void)bold_font;

    ImGuiStyle& style = ImGui::GetStyle();

    // Aurion V1 palette: charcoal surfaces (#121212 / #1A1A1A), #262626 hairlines,
    // #F2F2F2 text and a single Lua-blue accent (#4FC1FF) for script glyphs.
    style.WindowPadding = ImVec2(16.0f, 12.0f);
    style.FramePadding = ImVec2(10.0f, 5.0f);
    style.CellPadding = ImVec2(8.0f, 4.0f);
    style.ItemSpacing = ImVec2(10.0f, 8.0f);
    style.ItemInnerSpacing = ImVec2(8.0f, 6.0f);
    style.IndentSpacing = 16.0f;
    style.ScrollbarSize = 9.0f;
    style.GrabMinSize = 9.0f;

    style.WindowRounding = 6.0f;
    style.ChildRounding = 5.0f;
    style.FrameRounding = 4.0f;
    style.PopupRounding = 6.0f;
    style.ScrollbarRounding = 6.0f;
    style.GrabRounding = 4.0f;
    style.TabRounding = 4.0f;

    style.WindowBorderSize = 1.0f;
    style.ChildBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.FrameBorderSize = 0.0f;

    style.Alpha = 1.0f;
    style.AntiAliasedLines = true;
    style.AntiAliasedFill = true;

    style.WindowTitleAlign = ImVec2(0.0f, 0.5f);

    ImVec4* colors = style.Colors;
    colors[ImGuiCol_Text] = ImVec4(0.949f, 0.949f, 0.949f, 1.00f);         // #f2f2f2
    colors[ImGuiCol_TextDisabled] = ImVec4(0.486f, 0.486f, 0.486f, 1.00f); // #7c7c7c
    colors[ImGuiCol_WindowBg] = ImVec4(0.063f, 0.063f, 0.063f, 1.00f);     // #101010
    colors[ImGuiCol_ChildBg] = ImVec4(0.071f, 0.071f, 0.071f, 1.00f);      // #121212
    colors[ImGuiCol_PopupBg] = ImVec4(0.102f, 0.102f, 0.102f, 1.00f);      // #1a1a1a
    colors[ImGuiCol_Border] = ImVec4(0.149f, 0.149f, 0.149f, 1.00f);       // #262626
    colors[ImGuiCol_BorderShadow] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_FrameBg] = ImVec4(0.102f, 0.102f, 0.102f, 1.00f);        // #1a1a1a
    colors[ImGuiCol_FrameBgHovered] = ImVec4(0.137f, 0.137f, 0.137f, 1.00f); // #232323
    colors[ImGuiCol_FrameBgActive] = ImVec4(0.180f, 0.180f, 0.180f, 1.00f);  // #2e2e2e
    colors[ImGuiCol_TitleBg] = ImVec4(0.063f, 0.063f, 0.063f, 1.00f);
    colors[ImGuiCol_TitleBgActive] = ImVec4(0.102f, 0.102f, 0.102f, 1.00f);
    colors[ImGuiCol_TitleBgCollapsed] = ImVec4(0.063f, 0.063f, 0.063f, 1.00f);
    colors[ImGuiCol_MenuBarBg] = ImVec4(0.063f, 0.063f, 0.063f, 1.00f);
    colors[ImGuiCol_ScrollbarBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_ScrollbarGrab] = ImVec4(0.204f, 0.204f, 0.204f, 1.00f);        // #343434
    colors[ImGuiCol_ScrollbarGrabHovered] = ImVec4(0.263f, 0.263f, 0.263f, 1.00f); // #434343
    colors[ImGuiCol_ScrollbarGrabActive] = ImVec4(0.330f, 0.330f, 0.330f, 1.00f);  // #545454
    colors[ImGuiCol_CheckMark] = ImVec4(0.310f, 0.757f, 1.000f, 1.00f); // #4fc1ff
    colors[ImGuiCol_SliderGrab] = ImVec4(0.310f, 0.757f, 1.000f, 1.00f); // #4fc1ff
    colors[ImGuiCol_SliderGrabActive] = ImVec4(0.478f, 0.824f, 1.00f, 1.00f);
    colors[ImGuiCol_Button] = ImVec4(0.102f, 0.102f, 0.102f, 1.00f);        // #1a1a1a
    colors[ImGuiCol_ButtonHovered] = ImVec4(0.153f, 0.153f, 0.153f, 1.00f); // #272727
    colors[ImGuiCol_ButtonActive] = ImVec4(0.196f, 0.196f, 0.196f, 1.00f);  // #323232
    colors[ImGuiCol_Header] = ImVec4(0.137f, 0.137f, 0.137f, 1.00f);        // #232323
    colors[ImGuiCol_HeaderHovered] = ImVec4(0.165f, 0.165f, 0.165f, 1.00f);
    colors[ImGuiCol_HeaderActive] = ImVec4(0.196f, 0.196f, 0.196f, 1.00f);
    colors[ImGuiCol_Separator] = ImVec4(0.149f, 0.149f, 0.149f, 1.00f); // #262626
    colors[ImGuiCol_SeparatorHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
    colors[ImGuiCol_SeparatorActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    colors[ImGuiCol_ResizeGrip] = ImVec4(1.00f, 1.00f, 1.00f, 0.00f);
    colors[ImGuiCol_ResizeGripHovered] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);
    colors[ImGuiCol_ResizeGripActive] = ImVec4(1.00f, 1.00f, 1.00f, 0.20f);
    colors[ImGuiCol_Tab] = ImVec4(0.102f, 0.102f, 0.102f, 1.00f);
    colors[ImGuiCol_TabHovered] = ImVec4(0.180f, 0.180f, 0.180f, 1.00f);
    colors[ImGuiCol_TabActive] = ImVec4(0.137f, 0.137f, 0.137f, 1.00f);
    colors[ImGuiCol_TabUnfocused] = ImVec4(0.071f, 0.071f, 0.071f, 1.00f);
    colors[ImGuiCol_TabUnfocusedActive] = ImVec4(0.102f, 0.102f, 0.102f, 1.00f);
    colors[ImGuiCol_PlotLines] = ImVec4(0.85f, 0.85f, 0.86f, 1.00f);
    colors[ImGuiCol_PlotLinesHovered] = ImVec4(1.00f, 1.00f, 1.00f, 1.00f);
    colors[ImGuiCol_PlotHistogram] = ImVec4(0.75f, 0.75f, 0.77f, 1.00f);
    colors[ImGuiCol_PlotHistogramHovered] = ImVec4(0.92f, 0.92f, 0.93f, 1.00f);
    colors[ImGuiCol_TableHeaderBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.04f);
    colors[ImGuiCol_TableBorderStrong] = ImVec4(1.00f, 1.00f, 1.00f, 0.12f);
    colors[ImGuiCol_TableBorderLight] = ImVec4(1.00f, 1.00f, 1.00f, 0.06f);
    colors[ImGuiCol_TableRowBg] = ImVec4(0.00f, 0.00f, 0.00f, 0.00f);
    colors[ImGuiCol_TableRowBgAlt] = ImVec4(1.00f, 1.00f, 1.00f, 0.03f);
    colors[ImGuiCol_TextSelectedBg] = ImVec4(1.00f, 1.00f, 1.00f, 0.16f);
    colors[ImGuiCol_DragDropTarget] = ImVec4(0.95f, 0.95f, 0.96f, 0.90f);
    colors[ImGuiCol_NavHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.24f);
    colors[ImGuiCol_NavWindowingHighlight] = ImVec4(1.00f, 1.00f, 1.00f, 0.70f);
    colors[ImGuiCol_NavWindowingDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.40f);
    colors[ImGuiCol_ModalWindowDimBg] = ImVec4(0.05f, 0.05f, 0.05f, 0.55f);

    style.ScaleAllSizes(scale);

    // Upload the Hugeicons atlas once. Every icon in the menu comes from this
    // single immutable texture, so the UI no longer depends on which icon font
    // happens to be installed on the machine.
    {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = (UINT)ui::icon_atlas_width;
        desc.Height = (UINT)ui::icon_atlas_height;
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_IMMUTABLE;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

        D3D11_SUBRESOURCE_DATA data{};
        data.pSysMem = ui::icon_atlas_rgba;
        data.SysMemPitch = (UINT)ui::icon_atlas_width * 4;

        ID3D11Texture2D* texture = nullptr;
        if (SUCCEEDED(d3d11_device->CreateTexture2D(&desc, &data, &texture)))
        {
            ID3D11ShaderResourceView* view = nullptr;
            if (SUCCEEDED(d3d11_device->CreateShaderResourceView(texture, nullptr, &view)))
                ui::c_ui::icon_atlas = view;
            texture->Release();
        }
    }

    ui::c_ui::initialize();

    return true;
}

// Re-resolves the RenderJob swapchain after DXGI device loss and re-hooks it.
// Returns false while the chain still points at the dead device/swapchain so
// callers keep polling; true once a new live chain is hooked and ImGui's D3D11
// backend has been restarted on the new device.
bool module::core::graphics::c_graphics::try_reacquire()
{
    detail::SwapChainCandidate candidate{};
    DXGI_SWAP_CHAIN_DESC desc{};
    ID3D11Device* dev = nullptr;
    ID3D11DeviceContext* ctx = nullptr;
    const uintptr_t render_job = task_scheduler::GetJobByTypeName("RenderJob");
    if (!detail::resolve_swapchain(render_job, candidate) ||
        !acquire_render_device(candidate.swapchain, desc, dev, ctx) || !dev || !ctx)
        return false;

    // Same chain and same device means the reset hasn't produced anything new
    // yet; release our refs and keep polling.
    if (candidate.swapchain == swapchain && dev == d3d11_device)
    {
        release_probe_reference(ctx);
        release_probe_reference(dev);
        return false;
    }

    if (!shadow_vtable)
        shadow_vtable = new void*[18];
    void** orig_vtable = candidate.vtable;
    memcpy(shadow_vtable, orig_vtable, sizeof(void*) * 18);
    org_present = reinterpret_cast<present_t>(orig_vtable[8]);
    shadow_vtable[8] = reinterpret_cast<void*>(&hk_present);
    org_resize_buffer = reinterpret_cast<resize_buffer_t>(orig_vtable[13]);
    shadow_vtable[13] = reinterpret_cast<void*>(&hk_resize_buffers);
    *reinterpret_cast<void***>(candidate.swapchain) = shadow_vtable;

    HWND old_window = window_handle;
    const HWND new_window = desc.OutputWindow;
    const bool window_changed = new_window && new_window != old_window;

    if (is_imgui_initialized)
    {
        std::unique_lock<std::shared_mutex> deviceLock(Drawing::g_fontMutex);
        // Backend still points at the old device; it stays alive via our ref
        // until safe_release below, so Shutdown can release its objects cleanly.
        imgui_dx11_shutdown_safe();
        if (window_changed)
        {
            ImGui_ImplWin32_Shutdown();
            ImGui_ImplWin32_Init(new_window);
        }
        imgui_dx11_init_safe(dev, ctx);
    }

    {
        std::lock_guard<std::mutex> lock(rtvMutex);
        safe_release(d3d11_rendertargetview);
    }
    safe_release(d3d11_devicecontext);
    safe_release(d3d11_device);

    swapchain = candidate.swapchain;
    window_handle = new_window;
    d3d11_device = dev;
    d3d11_devicecontext = ctx;

    if (window_changed && new_window)
        org_window_proc = reinterpret_cast<WNDPROC>(
            SetWindowLongPtrW(new_window, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&hk_wndproc)));

    device_lost.store(false, std::memory_order_release);
    LOGF("Graphics", "Render device reacquired after reset");
    return true;
}

HRESULT WINAPI module::core::graphics::c_graphics::hk_present(IDXGISwapChain* swapchain, UINT sync, UINT flags)
{
    if (Shared::ModuleUnloading.load(std::memory_order_acquire))
        return graphics->org_present(swapchain, sync, flags);

    // Fast path: the device came back while we still hold the old chain.
    if (graphics->device_lost.load(std::memory_order_acquire) && graphics->try_reacquire())
    {
        // fall through to a normal frame on the new chain
    }
    else if (graphics->device_lost.load(std::memory_order_acquire))
    {
        // Still dead: pass the frame through untouched, no ImGui/D3D work.
        return graphics->org_present(swapchain, sync, flags);
    }
    // The whole ImGui frame reads the font atlas (NewFrame, text draw commands,
    // texture upload); DrawFont.Register mutates it under the exclusive side.
    // Initialisation builds the atlas, so it needs the exclusive side too: a
    // shared lock here would race a Register and still let this thread mutate
    // the atlas.
    if (!graphics->is_imgui_initialized)
    {
        std::unique_lock<std::shared_mutex> initLock(Drawing::g_fontMutex);
        if (!graphics->is_imgui_initialized)
            graphics->is_imgui_initialized = graphics->initialize_imgui();
    }
    std::shared_lock<std::shared_mutex> fontLock(Drawing::g_fontMutex);
    if (!graphics->is_imgui_initialized)
    {
        fontLock.unlock();
        return graphics->org_present(swapchain, sync, flags);
    }

    // Snapshot the RTV under the mutex (AddRef keeps it alive across a
    // concurrent ResizeBuffers release) before starting the ImGui frame.
    ID3D11RenderTargetView* rtv = nullptr;
    {
        std::lock_guard<std::mutex> lock(graphics->rtvMutex);
        if (!graphics->d3d11_rendertargetview)
        {
            ID3D11Texture2D* bb = nullptr;
            if (SUCCEEDED(swapchain->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&bb))))
            {
                const HRESULT createHr =
                    graphics->d3d11_device->CreateRenderTargetView(bb, nullptr, &graphics->d3d11_rendertargetview);
                bb->Release();
                if (FAILED(createHr))
                    graphics->d3d11_rendertargetview = nullptr;
            }
        }
        rtv = graphics->d3d11_rendertargetview;
        if (rtv)
            rtv->AddRef();
    }
    if (!rtv)
    {
        fontLock.unlock();
        return graphics->org_present(swapchain, sync, flags);
    }

    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
    ImGui::NewFrame();
    {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        Luaui::note_frame(mouse.x, mouse.y);
        ui::snapshot_lua_frame_state();
    }

    // Toasts queued by game-thread code are inserted here, the only thread
    // that touches ImGui.
    ui::c_ui::flush_toasts();

    Drawing::RenderAll(ImGui::GetBackgroundDrawList());
    DrawingImmediate::RenderOverlay();

    if (!FeatureGates::InternalUI())
        show_ui = false;

    // draw() runs every frame so the panel can fade out after show_ui flips
    // off; it returns immediately once the fade has settled at zero.
    ui::c_ui::draw();

    // Lua-created windows are independent of the main panel and stay up
    // while the internal UI feature is enabled.
    if (FeatureGates::InternalUI())
        ui::c_ui::draw_lua_ui();

    // Sync focus transitions even when show_ui is toggled from inside ui.cpp (e.g. close/hide button).
    static bool last_show_ui = false;
    if (show_ui != last_show_ui && graphics->org_window_proc && graphics->window_handle)
    {
        last_show_ui = show_ui;
        set_overlay_cursor(show_ui);
        if (show_ui)
            CallWindowProc(graphics->org_window_proc, graphics->window_handle, WM_KILLFOCUS, 0, 0);
        else
            CallWindowProc(graphics->org_window_proc, graphics->window_handle, WM_SETFOCUS, 0, 0);
    }

    ImGui::RenderNotifications();

    ImGui::Render();

    // Global fade: scale every vertex's alpha by the panel's eased opacity.
    const float ui_alpha = ui::c_ui::ui_alpha;
    if (ui_alpha < 0.999f && ImGui::GetDrawData())
    {
        ImDrawData* draw_data = ImGui::GetDrawData();
        const float clamped = ui_alpha < 0.0f ? 0.0f : ui_alpha;
        for (int list_index = 0; list_index < draw_data->CmdListsCount; ++list_index)
        {
            ImDrawList* list = draw_data->CmdLists[list_index];
            // Notifications stay visible even while the main UI panel is
            // hidden/faded out.
            if (ImGui::IsNotificationDrawList(list))
                continue;
            for (int v = 0; v < list->VtxBuffer.Size; ++v)
            {
                ImDrawVert& vertex = list->VtxBuffer[v];
                const ImU32 alpha = (vertex.col >> IM_COL32_A_SHIFT) & 0xFF;
                const ImU32 scaled = static_cast<ImU32>(alpha * clamped + 0.5f);
                vertex.col = (vertex.col & ~IM_COL32_A_MASK) | (scaled << IM_COL32_A_SHIFT);
            }
        }
    }

    graphics->d3d11_devicecontext->OMSetRenderTargets(1, &rtv, nullptr);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    Drawing::RenderShaders();
    rtv->Release();

    fontLock.unlock();
    if (c_graphics::vsync_override >= 0)
        sync = static_cast<UINT>(c_graphics::vsync_override);
    const HRESULT presentHr = graphics->org_present(swapchain, sync, flags);
    if (presentHr == DXGI_ERROR_DEVICE_REMOVED || presentHr == DXGI_ERROR_DEVICE_RESET)
    {
        {
            std::lock_guard<std::mutex> lock(graphics->rtvMutex);
            graphics->safe_release(graphics->d3d11_rendertargetview);
        }
        // The backend texture state is shared with DrawFont.Register (which
        // invalidates it under the exclusive lock); match that discipline.
        {
            std::unique_lock<std::shared_mutex> deviceLock(Drawing::g_fontMutex);
            imgui_dx11_device_objects_safe(false);
        }
        graphics->device_lost.store(true, std::memory_order_release);
        // The dead swapchain stops calling us once Roblox drops it, so the
        // re-hook can't rely on Present alone: poll the RenderJob chain from a
        // watcher until a new device/swapchain shows up (or we unload).
        if (!graphics->recovery_started.exchange(true, std::memory_order_acq_rel))
        {
            std::thread(
                []()
                {
                    for (int attempt = 0; attempt < 240 && !Shared::ModuleUnloading.load(std::memory_order_acquire);
                         ++attempt)
                    {
                        Sleep(500);
                        if (graphics->try_reacquire())
                            break;
                    }
                    graphics->recovery_started.store(false, std::memory_order_release);
                })
                .detach();
        }
    }
    return presentHr;
}

HRESULT WINAPI module::core::graphics::c_graphics::hk_resize_buffers(IDXGISwapChain* swapchain, UINT buffer_count,
                                                                     UINT width, UINT height, DXGI_FORMAT fmt,
                                                                     UINT flags)
{
    {
        std::lock_guard<std::mutex> lock(graphics->rtvMutex);
        graphics->safe_release(graphics->d3d11_rendertargetview);
    }
    // imgui_impl_dx11 caches a render target view on the old backbuffer;
    // without invalidate/create it renders into a released texture.
    if (graphics->is_imgui_initialized)
    {
        std::unique_lock<std::shared_mutex> deviceLock(Drawing::g_fontMutex);
        imgui_dx11_device_objects_safe(false);
        const HRESULT hr = graphics->org_resize_buffer(swapchain, buffer_count, width, height, fmt, flags);
        if (SUCCEEDED(hr))
            imgui_dx11_device_objects_safe(true);
        return hr;
    }
    return graphics->org_resize_buffer(swapchain, buffer_count, width, height, fmt, flags);
}

namespace
{
using get_raw_input_data_t = UINT(WINAPI*)(HRAWINPUT, UINT, LPVOID, PUINT, UINT);
using get_raw_input_buffer_t = UINT(WINAPI*)(PRAWINPUT, PUINT, UINT);
using get_async_key_state_t = SHORT(WINAPI*)(int);
using get_key_state_t = SHORT(WINAPI*)(int);

get_raw_input_data_t org_get_raw_input_data = nullptr;
get_raw_input_buffer_t org_get_raw_input_buffer = nullptr;
get_async_key_state_t org_get_async_key_state = nullptr;
get_key_state_t org_get_key_state = nullptr;

// Address range of Module.dll itself. ImGui's Win32 backend (statically linked
// into this module) polls GetKeyState for Ctrl/Shift/Alt every frame, so calls
// coming from our own image must always reach the real functions; only calls
// from Roblox's code are filtered while the overlay is open.
uintptr_t g_self_base = 0;
uintptr_t g_self_end = 0;

__forceinline bool caller_is_overlay()
{
    const uintptr_t ret = reinterpret_cast<uintptr_t>(_ReturnAddress());
    return ret >= g_self_base && ret < g_self_end;
}

// Roblox reads mouse and keyboard through Raw Input and polls key state
// directly, which bypasses WM_* messages entirely. While the overlay is up
// these user32 hooks report "nothing pressed / no data" so clicks, wheel
// steps and keystrokes land in ImGui and never reach the game.
UINT WINAPI hk_get_raw_input_data(HRAWINPUT raw_input, UINT command, LPVOID data, PUINT size, UINT header_size)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
    {
        if (size)
            *size = 0;
        return 0;
    }
    return org_get_raw_input_data ? org_get_raw_input_data(raw_input, command, data, size, header_size) : 0;
}

UINT WINAPI hk_get_raw_input_buffer(PRAWINPUT data, PUINT size, UINT header_size)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
    {
        if (size)
            *size = 0;
        return 0;
    }
    return org_get_raw_input_buffer ? org_get_raw_input_buffer(data, size, header_size) : 0;
}

SHORT WINAPI hk_get_async_key_state(int vk)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
        return 0;
    return org_get_async_key_state ? org_get_async_key_state(vk) : 0;
}

SHORT WINAPI hk_get_key_state(int vk)
{
    if (module::core::graphics::c_graphics::show_ui && !caller_is_overlay())
        return 0;
    return org_get_key_state ? org_get_key_state(vk) : 0;
}

// Conservative x86-64 instruction length decoder for the prologue copier.
// It understands the integer/SSE instructions that show up in ordinary
// function prologues and refuses everything else (VEX/EVEX, relative control
// flow, RIP-relative operands, unknown opcodes). A refusal just skips the
// hook; blindly copying bytes without instruction boundaries would jump into
// the middle of an instruction or execute a relocated rip-relative jump.
bool DecodeInsn(const uint8_t* code, size_t available, size_t& outLen)
{
    if (!code || available == 0)
        return false;
    size_t pos = 0;
    bool opsize16 = false;
    bool addrsize32 = false;
    bool rexW = false;

    auto isLegacyPrefix = [](uint8_t b)
    {
        switch (b)
        {
        case 0x66:
        case 0x67:
        case 0xF0:
        case 0xF2:
        case 0xF3:
        case 0x2E:
        case 0x36:
        case 0x3E:
        case 0x26:
        case 0x64:
        case 0x65:
            return true;
        default:
            return false;
        }
    };

    while (pos < available && pos < 15)
    {
        const uint8_t b = code[pos];
        if (isLegacyPrefix(b))
        {
            if (b == 0x66)
                opsize16 = true;
            if (b == 0x67)
                addrsize32 = true;
            ++pos;
            continue;
        }
        if (b >= 0x40 && b <= 0x4F)
        {
            rexW = (b & 0x08) != 0;
            ++pos;
            continue;
        }
        break;
    }
    if (pos >= available || pos >= 15)
        return false;

    const uint8_t op = code[pos++];
    const auto immSize = [&]() -> size_t { return opsize16 ? 2u : 4u; };

    bool hasModrm = false;
    size_t immBytes = 0;
    bool groupF6 = false;
    bool groupF7 = false;

    if (op == 0x0F)
    {
        if (pos >= available)
            return false;
        const uint8_t op2 = code[pos++];
        if (op2 >= 0x80 && op2 <= 0x8F)
            return false; // jcc rel32
        if (op2 == 0x38)
        {
            if (pos >= available)
                return false;
            ++pos; // opcode byte
            hasModrm = true;
        }
        else if (op2 == 0x3A)
        {
            if (pos >= available)
                return false;
            ++pos; // opcode byte
            hasModrm = true;
            immBytes = 1;
        }
        else if (op2 == 0x05 || op2 == 0x07 || op2 == 0x08 || op2 == 0x09 || op2 == 0x0B || op2 == 0x0E ||
                 op2 == 0x30 || op2 == 0x31 || op2 == 0x32 || op2 == 0x33 || op2 == 0x34 || op2 == 0x35 ||
                 op2 == 0x37 || op2 == 0x77 || op2 == 0xA0 || op2 == 0xA1 || op2 == 0xA2 || op2 == 0xA8 ||
                 op2 == 0xA9 || op2 == 0xAA || (op2 >= 0xC8 && op2 <= 0xCF))
        {
            // No operands.
        }
        else if (op2 == 0x70 || op2 == 0x71 || op2 == 0x72 || op2 == 0x73 || op2 == 0x74 || op2 == 0x75 ||
                 op2 == 0x76 || op2 == 0x0F || op2 == 0xA4 || op2 == 0xAC || op2 == 0xBA || op2 == 0xC2 ||
                 op2 == 0xC4 || op2 == 0xC5 || op2 == 0xC6)
        {
            hasModrm = true;
            immBytes = 1;
        }
        else if ((op2 >= 0x40 && op2 <= 0x6F) || (op2 >= 0x7C && op2 <= 0x7F) ||
                 (op2 >= 0x90 && op2 <= 0x9F) || op2 == 0x00 || op2 == 0x01 || op2 == 0x02 || op2 == 0x03 ||
                 (op2 >= 0x10 && op2 <= 0x17) || (op2 >= 0x18 && op2 <= 0x1F) ||
                 (op2 >= 0x20 && op2 <= 0x23) || (op2 >= 0x28 && op2 <= 0x2F) || op2 == 0xA3 || op2 == 0xA5 ||
                 op2 == 0xAB || op2 == 0xAD || op2 == 0xAE || op2 == 0xAF || op2 == 0xB0 || op2 == 0xB1 ||
                 op2 == 0xB2 || op2 == 0xB3 || op2 == 0xB4 || op2 == 0xB5 || op2 == 0xB6 || op2 == 0xB7 ||
                 op2 == 0xBB || op2 == 0xBC || op2 == 0xBD || op2 == 0xBE || op2 == 0xBF || op2 == 0xC0 ||
                 op2 == 0xC1 || op2 == 0xC7 || (op2 >= 0xD0 && op2 <= 0xFF))
        {
            hasModrm = true;
        }
        else
        {
            return false;
        }
    }
    else if (op == 0x62 || op == 0xC4 || op == 0xC5)
    {
        return false; // EVEX / VEX or legacy invalid in long mode
    }
    else if (op == 0xE8 || op == 0xE9 || op == 0xEB || (op >= 0x70 && op <= 0x7F) || (op >= 0xE0 && op <= 0xE3))
    {
        return false; // relative control transfer
    }
    else if ((op >= 0x50 && op <= 0x5F) || (op >= 0x90 && op <= 0x9F) || op == 0xA4 || op == 0xA5 || op == 0xA6 ||
             op == 0xA7 || op == 0xAA || op == 0xAB || op == 0xAC || op == 0xAD || op == 0xAE || op == 0xAF ||
             op == 0xC3 || op == 0xC9 || op == 0xCC || op == 0xCE || op == 0xCF || op == 0xD7 ||
             (op >= 0xEC && op <= 0xEF) || op == 0xF1 || op == 0xF4 || op == 0xF5 || (op >= 0xF8 && op <= 0xFD) ||
             op == 0x06 || op == 0x07 || op == 0x0E || op == 0x16 || op == 0x17 || op == 0x1E || op == 0x1F ||
             op == 0x27 || op == 0x2F || op == 0x37 || op == 0x3F || op == 0x60 || op == 0x61 || op == 0x9B ||
             op == 0xFA || op == 0xFB)
    {
        // No operands.
    }
    else if (op == 0x04 || op == 0x0C || op == 0x14 || op == 0x1C || op == 0x24 || op == 0x2C || op == 0x34 ||
             op == 0x3C || op == 0xA8 || op == 0x6A || op == 0xCD || (op >= 0xE4 && op <= 0xE7) || op == 0xD4 ||
             op == 0xD5 || (op >= 0xB0 && op <= 0xB7))
    {
        immBytes = 1;
    }
    else if (op == 0x05 || op == 0x0D || op == 0x15 || op == 0x1D || op == 0x25 || op == 0x2D || op == 0x35 ||
             op == 0x3D || op == 0xA9 || op == 0x68)
    {
        immBytes = immSize();
    }
    else if (op >= 0xB8 && op <= 0xBF)
    {
        immBytes = rexW ? 8u : immSize();
    }
    else if (op == 0xC2 || op == 0xCA)
    {
        immBytes = 2;
    }
    else if (op == 0xC8)
    {
        immBytes = 3;
    }
    else if (op == 0xA0 || op == 0xA1 || op == 0xA2 || op == 0xA3)
    {
        immBytes = addrsize32 ? 4u : 8u; // moffs
    }
    else if (op == 0x69 || op == 0x81 || op == 0xC7)
    {
        hasModrm = true;
        immBytes = immSize();
    }
    else if (op == 0x6B || op == 0x80 || op == 0x82 || op == 0x83 || op == 0xC0 || op == 0xC1 || op == 0xC6)
    {
        hasModrm = true;
        immBytes = 1;
    }
    else if (op == 0xF6)
    {
        hasModrm = true;
        groupF6 = true;
    }
    else if (op == 0xF7)
    {
        hasModrm = true;
        groupF7 = true;
    }
    else if (op == 0x00 || op == 0x01 || op == 0x02 || op == 0x03 || (op >= 0x08 && op <= 0x0B) ||
             (op >= 0x10 && op <= 0x13) || (op >= 0x18 && op <= 0x1B) || (op >= 0x20 && op <= 0x23) ||
             (op >= 0x28 && op <= 0x2B) || (op >= 0x30 && op <= 0x33) || (op >= 0x38 && op <= 0x3B) ||
             op == 0x63 || (op >= 0x84 && op <= 0x8F) || (op >= 0xD0 && op <= 0xD3) ||
             (op >= 0xD8 && op <= 0xDF) || op == 0xFE || op == 0xFF)
    {
        hasModrm = true;
    }
    else
    {
        return false;
    }

    if (hasModrm)
    {
        if (pos >= available)
            return false;
        const uint8_t modrm = code[pos++];
        const int mod = modrm >> 6;
        const int reg = (modrm >> 3) & 7;
        const int rm = modrm & 7;
        if (groupF6 && (reg == 0 || reg == 1))
            immBytes = 1;
        if (groupF7 && (reg == 0 || reg == 1))
            immBytes = immSize();
        if (mod != 3)
        {
            if (rm == 4)
            {
                if (pos >= available)
                    return false;
                const uint8_t sib = code[pos++];
                const int base = sib & 7;
                if (mod == 0 && base == 5)
                    pos += 4; // disp32
            }
            if (mod == 0 && rm == 5)
                return false; // RIP-relative disp32 cannot be copied verbatim
            if (mod == 1)
                pos += 1;
            else if (mod == 2)
                pos += 4;
        }
    }

    pos += immBytes;
    if (pos > available || pos > 15)
        return false;
    outLen = pos;
    return true;
}

// Minimal inline detour: a 14-byte absolute jump at the entry with a
// copied-instruction trampoline that resumes the original function. The
// prologue is decoded so the trampoline only contains whole, position
// independent instructions; the trampoline pointer is published before the
// entry point is patched so a concurrent call through the hook never sees a
// null original.
bool install_jump_detour(void* target, void* replacement, void** out_trampoline)
{
    if (!target || !replacement || !out_trampoline)
        return false;

    auto* entry = static_cast<const uint8_t*>(target);
    size_t copied = 0;
    while (copied < 14)
    {
        const size_t window = (32 - copied) < 15 ? (32 - copied) : 15;
        size_t length = 0;
        if (copied >= 32 || !DecodeInsn(entry + copied, window, length))
            return false;
        copied += length;
    }
    if (copied > 32)
        return false;

    auto* trampoline =
        static_cast<uint8_t*>(VirtualAlloc(nullptr, 64, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!trampoline)
        return false;
    memcpy(trampoline, target, copied);
    uint8_t* jmp_back = trampoline + copied;
    jmp_back[0] = 0xFF;
    jmp_back[1] = 0x25;
    jmp_back[2] = jmp_back[3] = jmp_back[4] = jmp_back[5] = 0;
    void* resume = static_cast<uint8_t*>(target) + copied;
    memcpy(jmp_back + 6, &resume, sizeof(resume));
    FlushInstructionCache(GetCurrentProcess(), trampoline, copied + 14);

    uint8_t patch[14] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(patch + 6, &replacement, sizeof(replacement));

    DWORD previous = 0;
    if (!VirtualProtect(target, copied, PAGE_EXECUTE_READWRITE, &previous))
    {
        VirtualFree(trampoline, 0, MEM_RELEASE);
        return false;
    }
    *out_trampoline = trampoline;
    std::atomic_thread_fence(std::memory_order_release);
    memcpy(target, patch, sizeof(patch));
    FlushInstructionCache(GetCurrentProcess(), target, copied);
    VirtualProtect(target, copied, previous, &previous);
    return true;
}

// GetRawInputData in user32 is a hotpatch thunk (`jmp [rip+rel]`) forwarding
// to win32u, so redirect the pointer it jumps through instead of its bytes.
bool redirect_jmp_thunk(void* thunk, void* replacement, void** out_original)
{
    auto* bytes = static_cast<uint8_t*>(thunk);
    if (bytes[0] != 0xFF || bytes[1] != 0x25)
        return false;
    int32_t rel = 0;
    memcpy(&rel, bytes + 2, sizeof(rel));
    void** slot = reinterpret_cast<void**>(bytes + 6 + rel);
    // A real hotpatch thunk's slot lives in the same image and holds a code
    // pointer. Anything else means fn wasn't a thunk; writing through a bogus
    // slot would corrupt arbitrary memory, so refuse and let the caller fall
    // back to a plain detour.
    uintptr_t slot_original = 0;
    if (!module::core::graphics::detail::read_pointer(reinterpret_cast<uintptr_t>(slot), slot_original) ||
        !module::core::graphics::detail::executable(slot_original))
        return false;
    DWORD previous = 0;
    if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &previous))
        return false;
    *out_original = reinterpret_cast<void*>(slot_original);
    std::atomic_thread_fence(std::memory_order_release);
    *slot = replacement;
    VirtualProtect(slot, sizeof(void*), previous, &previous);
    return true;
}

void install_raw_input_hooks()
{
    static std::once_flag once;
    std::call_once(once,
                   []()
                   {
                       // Module.dll is manually mapped, so GetModuleHandleExW does not see it.
                       // Walk every region belonging to the allocation that holds one of
                       // our own functions, so a module split across several regions still
                       // covers the statically linked ImGui backend.
                       MEMORY_BASIC_INFORMATION mbi{};
                       if (VirtualQuery(reinterpret_cast<LPCVOID>(&caller_is_overlay), &mbi, sizeof(mbi)))
                       {
                           const uintptr_t base = reinterpret_cast<uintptr_t>(mbi.AllocationBase);
                           uintptr_t cursor = base;
                           uintptr_t end = base + mbi.RegionSize;
                           for (int guard = 0; guard < 256; ++guard)
                           {
                               MEMORY_BASIC_INFORMATION probe{};
                               if (!VirtualQuery(reinterpret_cast<LPCVOID>(cursor), &probe, sizeof(probe)))
                                   break;
                               if (reinterpret_cast<uintptr_t>(probe.AllocationBase) != base)
                                   break;
                               const uintptr_t regionEnd = reinterpret_cast<uintptr_t>(probe.BaseAddress) + probe.RegionSize;
                               if (regionEnd <= end)
                                   break;
                               end = regionEnd;
                               cursor = regionEnd;
                           }
                           g_self_base = base;
                           g_self_end = end;
                       }

                       HMODULE user32 = GetModuleHandleW(L"user32.dll");
                       if (!user32)
                           return;
                       int installed = 0;

                       if (void* fn = reinterpret_cast<void*>(GetProcAddress(user32, "GetRawInputData")))
                       {
                           if (redirect_jmp_thunk(fn, reinterpret_cast<void*>(&hk_get_raw_input_data),
                                                  reinterpret_cast<void**>(&org_get_raw_input_data)) ||
                               install_jump_detour(fn, reinterpret_cast<void*>(&hk_get_raw_input_data),
                                                   reinterpret_cast<void**>(&org_get_raw_input_data)))
                               ++installed;
                       }
                       if (void* fn = reinterpret_cast<void*>(GetProcAddress(user32, "GetRawInputBuffer")))
                       {
                           if (redirect_jmp_thunk(fn, reinterpret_cast<void*>(&hk_get_raw_input_buffer),
                                                  reinterpret_cast<void**>(&org_get_raw_input_buffer)) ||
                               install_jump_detour(fn, reinterpret_cast<void*>(&hk_get_raw_input_buffer),
                                                   reinterpret_cast<void**>(&org_get_raw_input_buffer)))
                               ++installed;
                       }
                       if (void* fn = reinterpret_cast<void*>(GetProcAddress(user32, "GetAsyncKeyState")))
                       {
                           if (redirect_jmp_thunk(fn, reinterpret_cast<void*>(&hk_get_async_key_state),
                                                  reinterpret_cast<void**>(&org_get_async_key_state)) ||
                               install_jump_detour(fn, reinterpret_cast<void*>(&hk_get_async_key_state),
                                                   reinterpret_cast<void**>(&org_get_async_key_state)))
                               ++installed;
                       }
                       if (void* fn = reinterpret_cast<void*>(GetProcAddress(user32, "GetKeyState")))
                       {
                           if (redirect_jmp_thunk(fn, reinterpret_cast<void*>(&hk_get_key_state),
                                                  reinterpret_cast<void**>(&org_get_key_state)) ||
                               install_jump_detour(fn, reinterpret_cast<void*>(&hk_get_key_state),
                                                   reinterpret_cast<void**>(&org_get_key_state)))
                               ++installed;
                       }
                       LOGF("Graphics", "raw input hooks installed: %d user32 functions hooked", installed);
                   });
}

// The overlay needs a visible, unclipped cursor. ShowCursor works on a
// process-wide counter, so every increment made while opening is undone when
// the panel closes to leave Roblox's own cursor state untouched.
int g_cursor_hidden_increments = 0;

void set_overlay_cursor(bool enabled)
{
    static bool unlocked = false;
    if (enabled == unlocked)
        return;
    unlocked = enabled;

    if (enabled)
    {
        ClipCursor(nullptr);
        g_cursor_hidden_increments = 0;
        int display_count = ShowCursor(TRUE);
        while (display_count < 0 && g_cursor_hidden_increments < 32)
        {
            ++g_cursor_hidden_increments;
            display_count = ShowCursor(TRUE);
        }
        ++g_cursor_hidden_increments;
    }
    else
    {
        for (int i = 0; i < g_cursor_hidden_increments; ++i)
            ShowCursor(FALSE);
        g_cursor_hidden_increments = 0;
    }
}

void release_held_game_inputs(HWND hwnd, WNDPROC org_proc)
{
    if (!org_proc)
        return;

    const UINT toggle_vk = module::core::graphics::c_graphics::get_toggle_key();
    for (UINT vk = 0x08; vk < 0xFF; ++vk)
    {
        // END/F2 are legacy aliases that only apply while the toggle key is
        // still the default Insert; with a custom toggle they are normal keys
        // and must be released like anything else.
        if (vk == toggle_vk || (toggle_vk == VK_INSERT && (vk == VK_END || vk == VK_F2)))
            continue;
        if (GetAsyncKeyState(static_cast<int>(vk)) & 0x8000)
        {
            const UINT sc = MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
            const LPARAM up_lparam = static_cast<LPARAM>(1u | ((sc & 0xFFu) << 16) | (1u << 30) | (1u << 31));
            CallWindowProc(org_proc, hwnd, WM_KEYUP, vk, up_lparam);
        }
    }

    if (GetAsyncKeyState(VK_LBUTTON) & 0x8000)
        CallWindowProc(org_proc, hwnd, WM_LBUTTONUP, 0, 0);
    if (GetAsyncKeyState(VK_RBUTTON) & 0x8000)
        CallWindowProc(org_proc, hwnd, WM_RBUTTONUP, 0, 0);
    if (GetAsyncKeyState(VK_MBUTTON) & 0x8000)
        CallWindowProc(org_proc, hwnd, WM_MBUTTONUP, 0, 0);

    // Flush Roblox's internal UserInputService / RawInput held-key state immediately.
    CallWindowProc(org_proc, hwnd, WM_KILLFOCUS, 0, 0);
}
} // namespace

LRESULT CALLBACK module::core::graphics::c_graphics::hk_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (Shared::ModuleUnloading.load(std::memory_order_acquire) && graphics->org_window_proc)
        return CallWindowProc(graphics->org_window_proc, hwnd, msg, wparam, lparam);

    if (msg == WM_KEYDOWN)
    {
        if (capturing_toggle_key.load(std::memory_order_acquire))
        {
            if (wparam == VK_ESCAPE)
            {
                capturing_toggle_key.store(false, std::memory_order_release);
                return true;
            }
            if (wparam >= 0x08 && wparam <= 0xFE)
            {
                set_toggle_key(static_cast<UINT>(wparam));
                capturing_toggle_key.store(false, std::memory_order_release);
                return true;
            }
        }
        const UINT toggle_vk = get_toggle_key();
        const bool is_repeat = (lparam & (1LL << 30)) != 0;
        // VK_END / VK_F2 are legacy aliases that only apply while the toggle
        // key is still the default Insert.
        const bool is_toggle = (wparam == toggle_vk) ||
                               (toggle_vk == VK_INSERT && (wparam == VK_END || wparam == VK_F2));
        if (is_toggle && !is_repeat && FeatureGates::InternalUI())
        {
            const bool opening = !show_ui.load(std::memory_order_relaxed);
            show_ui.store(opening, std::memory_order_relaxed);
            if (opening)
                release_held_game_inputs(hwnd, graphics->org_window_proc);
            else if (graphics->org_window_proc)
                CallWindowProc(graphics->org_window_proc, hwnd, WM_SETFOCUS, 0, 0);
            return TRUE;
        }
    }

    if (msg == WM_DPICHANGED)
    {
        dpi_scale = LOWORD(wparam) / 96.0f;
    }

    if (show_ui && ImGui::GetCurrentContext())
    {
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam);

        switch (msg)
        {
        case WM_KEYDOWN:
            // F9 is Roblox's developer console. The panel has no binding on it,
            // so swallow it here and the console never opens while the panel is up.
            return true;
        case WM_SYSKEYDOWN:
        case WM_CHAR:
        case WM_DEADCHAR:
        case WM_SYSCHAR:
        case WM_INPUT:
        case WM_MOUSEMOVE:
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN:
        case WM_XBUTTONDBLCLK:
        case WM_MOUSEWHEEL:
        case WM_MOUSEHWHEEL:
        case WM_SETCURSOR:
            return TRUE;
        // Let WM_KEYUP / WM_SYSKEYUP / mouse-up messages pass through so Roblox
        // never gets stuck thinking a key or button is still held down.
        default:
            break;
        }
    }

    return CallWindowProc(graphics->org_window_proc, hwnd, msg, wparam, lparam);
}