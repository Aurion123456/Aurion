#pragma once

#include "core/globals.hpp"
#include "core/roblox/offsets/update.hpp"

#include <d3d11.h>
#include <dxgi.h>
#include <imgui/backends/imgui_impl_dx11.h>
#include <imgui/backends/imgui_impl_win32.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace module::core::graphics
{
struct c_graphics
{
    IDXGISwapChain* swapchain = nullptr;
    ID3D11Device* d3d11_device = nullptr;
    ID3D11DeviceContext* d3d11_devicecontext = nullptr;
    ID3D11RenderTargetView* d3d11_rendertargetview = nullptr;
    std::mutex rtvMutex;
    HWND window_handle = nullptr;

    // Written from the window thread (hk_wndproc), read from the render, Lua
    // and input-hook threads.
    static std::atomic<float> dpi_scale;
    static std::atomic<bool> show_ui;
    // Present sync interval override: -1 keeps the caller's value, 0/1
    // force vsync off/on (imgui.setvsync).
    static std::atomic<int> vsync_override;
    static std::atomic<bool> capturing_toggle_key;

    static UINT get_toggle_key();
    static void set_toggle_key(UINT vk);
    static std::string get_toggle_key_name(UINT vk);

    using present_t = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT);
    using resize_buffer_t = HRESULT(WINAPI*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);

    present_t org_present = nullptr;
    resize_buffer_t org_resize_buffer = nullptr;
    WNDPROC org_window_proc = nullptr;

    // Shadow vtable copied from the live swapchain; reused across device
    // resets so a recreated swapchain can be re-hooked without a new alloc.
    void** shadow_vtable = nullptr;
    std::atomic<bool> device_lost{false};
    std::atomic<bool> recovery_started{false};

    bool is_initialized = false;
    bool is_imgui_initialized = false;

    void initialize();
    bool initialize_imgui();
    bool try_reacquire();

    static HRESULT WINAPI hk_present(IDXGISwapChain* swapchain, UINT sync, UINT flags);
    static HRESULT WINAPI hk_resize_buffers(IDXGISwapChain* swapchain, UINT buffer_count, UINT width, UINT height,
                                            DXGI_FORMAT fmt, UINT flags);
    static LRESULT CALLBACK hk_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

    static ImFont* get_font(int id);
    static float get_dpi_scale()
    {
        return dpi_scale.load(std::memory_order_relaxed);
    }
    static ID3D11Device* get_device();

    template <typename T> void safe_release(T*& ptr)
    {
        if (ptr)
        {
            ptr->Release();
            ptr = nullptr;
        }
    }
};

inline std::unique_ptr<c_graphics> graphics = std::make_unique<c_graphics>();
} // namespace module::core::graphics
