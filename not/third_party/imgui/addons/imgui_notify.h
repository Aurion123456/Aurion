// imgui-notify by patrickcjk
// https://github.com/patrickcjk/imgui-notify

#ifndef IMGUI_NOTIFY
#define IMGUI_NOTIFY

#pragma once
#include <vector>
#include <string>
#include <chrono>
#include "../imgui.h"
#include "renderer/ui/blaze_theme.hpp"

#define NOTIFY_MAX_MSG_LENGTH			4096		// Max message content length
#define NOTIFY_PADDING_X				20.f		// Bottom-left X padding
#define NOTIFY_PADDING_Y				20.f		// Bottom-left Y padding
#define NOTIFY_PADDING_MESSAGE_Y		10.f		// Padding Y between each message
#define NOTIFY_FADE_IN_OUT_TIME			150			// Fade in and out duration
#define NOTIFY_DEFAULT_DISMISS			3000		// Auto dismiss after X ms (default, applied only if no data provided in constructors)
#define NOTIFY_OPACITY					1.0f		// 0-1 Toast opacity
#define NOTIFY_TOAST_FLAGS				ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoInputs | ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoBringToFrontOnFocus | ImGuiWindowFlags_NoFocusOnAppearing
// Comment out if you don't want any separator between title and content
#define NOTIFY_USE_SEPARATOR

#define NOTIFY_INLINE					inline
#define NOTIFY_NULL_OR_EMPTY(str)		(!str ||! strlen(str))
#define NOTIFY_FORMAT(fn, format, ...)	if (format) { va_list args; va_start(args, format); fn(format, args, ##__VA_ARGS__); va_end(args); }

typedef int ImGuiToastType;
typedef int ImGuiToastPhase;
typedef int ImGuiToastPos;

enum ImGuiToastType_
{
	ImGuiToastType_None,
	ImGuiToastType_Success,
	ImGuiToastType_Warning,
	ImGuiToastType_Error,
	ImGuiToastType_Info,
	ImGuiToastType_COUNT
};

enum ImGuiToastPhase_
{
	ImGuiToastPhase_FadeIn,
	ImGuiToastPhase_Wait,
	ImGuiToastPhase_FadeOut,
	ImGuiToastPhase_Expired,
	ImGuiToastPhase_COUNT
};

enum ImGuiToastPos_
{
	ImGuiToastPos_TopLeft,
	ImGuiToastPos_TopCenter,
	ImGuiToastPos_TopRight,
	ImGuiToastPos_BottomLeft,
	ImGuiToastPos_BottomCenter,
	ImGuiToastPos_BottomRight,
	ImGuiToastPos_Center,
	ImGuiToastPos_COUNT
};

class ImGuiToast
{
private:
	ImGuiToastType	type = ImGuiToastType_None;
	char			title[NOTIFY_MAX_MSG_LENGTH];
	char			content[NOTIFY_MAX_MSG_LENGTH];
	int				dismiss_time = NOTIFY_DEFAULT_DISMISS;
	uint64_t		creation_time = 0;

private:
	// Setters

	NOTIFY_INLINE auto set_title(const char* format, va_list args) { vsnprintf(this->title, sizeof(this->title), format, args); }

	NOTIFY_INLINE auto set_content(const char* format, va_list args) { vsnprintf(this->content, sizeof(this->content), format, args); }

public:

	NOTIFY_INLINE auto set_title(const char* format, ...) -> void { NOTIFY_FORMAT(this->set_title, format); }

	NOTIFY_INLINE auto set_content(const char* format, ...) -> void { NOTIFY_FORMAT(this->set_content, format); }

	NOTIFY_INLINE auto set_type(const ImGuiToastType& type) -> void { IM_ASSERT(type < ImGuiToastType_COUNT); this->type = type; };

public:
	// Getters

	NOTIFY_INLINE auto get_title() -> char* { return this->title; };

	NOTIFY_INLINE auto get_default_title() -> const char*
	{
		if (!strlen(this->title))
		{
			switch (this->type)
			{
			case ImGuiToastType_None:
				return NULL;
			case ImGuiToastType_Success:
				return "Aurion";
			case ImGuiToastType_Warning:
				return "Aurion";
			case ImGuiToastType_Error:
				return "Aurion";
			case ImGuiToastType_Info:
				return "Aurion";
			default:
				return NULL;
			}
		}

		return this->title;
	};

	NOTIFY_INLINE auto get_type() -> const ImGuiToastType& { return this->type; };
	NOTIFY_INLINE auto get_dismiss_time() const -> int { return this->dismiss_time; };

	NOTIFY_INLINE auto get_color() -> const ImVec4
	{
		switch (this->type)
		{
		case ImGuiToastType_None:
			return { 1.f, 1.f, 1.f, 1.f };
		case ImGuiToastType_Success:
			return { 0.2f, 0.9f, 0.35f, 1.f };
		case ImGuiToastType_Warning:
			return { 1.f, 0.85f, 0.2f, 1.f };
		case ImGuiToastType_Error:
			return { 1.f, 0.3f, 0.3f, 1.f };
		case ImGuiToastType_Info:
			return { 0.25f, 0.65f, 1.f, 1.f };
		default:
			return { 1.f, 1.f, 1.f, 1.f };
		}
	}

	NOTIFY_INLINE auto get_icon() -> const char*
	{
		// Icons disabled - Font Awesome not loaded
		return NULL;
	}

	NOTIFY_INLINE auto get_content() -> char* { return this->content; };

	NOTIFY_INLINE auto get_elapsed_time() { return get_tick_count() - this->creation_time; }

	NOTIFY_INLINE auto get_phase() -> const ImGuiToastPhase
	{
		const auto elapsed = get_elapsed_time();

		if (elapsed > NOTIFY_FADE_IN_OUT_TIME + this->dismiss_time + NOTIFY_FADE_IN_OUT_TIME)
		{
			return ImGuiToastPhase_Expired;
		}
		else if (elapsed > NOTIFY_FADE_IN_OUT_TIME + this->dismiss_time)
		{
			return ImGuiToastPhase_FadeOut;
		}
		else if (elapsed > NOTIFY_FADE_IN_OUT_TIME)
		{
			return ImGuiToastPhase_Wait;
		}
		else
		{
			return ImGuiToastPhase_FadeIn;
		}
	}

	NOTIFY_INLINE auto get_fade_percent() -> const float
	{
		const auto phase = get_phase();
		const auto elapsed = get_elapsed_time();

		if (phase == ImGuiToastPhase_FadeIn)
		{
			return ((float)elapsed / (float)NOTIFY_FADE_IN_OUT_TIME) * NOTIFY_OPACITY;
		}
		else if (phase == ImGuiToastPhase_FadeOut)
		{
			return (1.f - (((float)elapsed - (float)NOTIFY_FADE_IN_OUT_TIME - (float)this->dismiss_time) / (float)NOTIFY_FADE_IN_OUT_TIME)) * NOTIFY_OPACITY;
		}

		return 1.f * NOTIFY_OPACITY;
	}

	NOTIFY_INLINE static auto get_tick_count() -> const unsigned long long
	{
		using namespace std::chrono;
		return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
	}

public:
	// Constructors

	ImGuiToast(ImGuiToastType type, int dismiss_time = NOTIFY_DEFAULT_DISMISS)
	{
		IM_ASSERT(type < ImGuiToastType_COUNT);

		this->type = type;
		this->dismiss_time = dismiss_time;
		this->creation_time = get_tick_count();

		memset(this->title, 0, sizeof(this->title));
		memset(this->content, 0, sizeof(this->content));
	}

	ImGuiToast(ImGuiToastType type, const char* format, ...) : ImGuiToast(type) { NOTIFY_FORMAT(this->set_content, format); }

	ImGuiToast(ImGuiToastType type, int dismiss_time, const char* format, ...) : ImGuiToast(type, dismiss_time) { NOTIFY_FORMAT(this->set_content, format); }
};

namespace ImGui
{
	NOTIFY_INLINE std::vector<ImGuiToast> notifications;
	NOTIFY_INLINE std::vector<ImDrawList*> notification_draw_lists;

	NOTIFY_INLINE bool IsNotificationDrawList(ImDrawList* list)
	{
		for (ImDrawList* candidate : notification_draw_lists)
		{
			if (candidate == list)
				return true;
		}
		return false;
	}

	/// <summary>
	/// Insert a new toast in the list
	/// </summary>
	NOTIFY_INLINE void InsertNotification(const ImGuiToast& toast)
	{
		notifications.push_back(toast);
	}

	/// <summary>
	/// Remove a toast from the list by its index
	/// </summary>
	/// <param name="index">index of the toast to remove</param>
	NOTIFY_INLINE void RemoveNotification(int index)
	{
		notifications.erase(notifications.begin() + index);
	}

	NOTIFY_INLINE ImU32 ToastAlpha(ImU32 color, float alpha)
	{
		if (alpha < 0.f)
			alpha = 0.f;
		if (alpha > 1.f)
			alpha = 1.f;
		const ImU32 a = static_cast<ImU32>(((color >> IM_COL32_A_SHIFT) & 0xFF) * alpha + 0.5f);
		return (color & ~IM_COL32_A_MASK) | (a << IM_COL32_A_SHIFT);
	}

	namespace notify_host
	{
		extern float g_scale;
		extern float g_win_x, g_win_y, g_win_w, g_win_h;
		typedef void (*DrawIconFn)(ImDrawList*, int, ImVec2, float, ImU32);
		extern DrawIconFn g_draw_icon;
		extern int g_icon_info, g_icon_success, g_icon_warn, g_icon_error;
	}

	/// <summary>
	/// Render toasts, call at the end of your rendering!
	/// Flat Aurion-style toast cards anchored top-left of the content panel
	/// (viewport top-left when no panel anchor is known): solid popup grey,
	/// hairline border, thin left accent bar, slide-in from the left.
	/// </summary>
	NOTIFY_INLINE void RenderNotifications()
	{
		const ImVec2 vp_size = GetMainViewport()->Size;
		notification_draw_lists.clear();
		if (notifications.empty())
			return;

		for (size_t i = 0; i < notifications.size();)
		{
			if (notifications[i].get_phase() == ImGuiToastPhase_Expired)
				RemoveNotification(static_cast<int>(i));
			else
				++i;
		}
		if (notifications.empty())
			return;

		ImDrawList* dl = GetForegroundDrawList();
		notification_draw_lists.push_back(dl);

		ImFont* font = GetFont();
		ImFont* reg = GetIO().Fonts->Fonts.Size > 3 ? GetIO().Fonts->Fonts[3] : font;
		if (!font || !reg)
			return;

		const float s = notify_host::g_scale > 0.1f ? notify_host::g_scale : 1.0f;
		const auto& d = module::core::graphics::ui::blaze::g;
		const ImU32 card_bg = IM_COL32(0x26, 0x26, 0x26, 255);
		const ImU32 border = IM_COL32(255, 255, 255, 31);
		const ImU32 title_col = d.text;
		const ImU32 content_col = d.muted;
		const ImU32 bar_info = IM_COL32(0xF2, 0xF2, 0xF2, 255);
		const ImU32 bar_success = IM_COL32(0x7F, 0xBF, 0x8E, 255);
		const ImU32 bar_warn = IM_COL32(0xD9, 0xA8, 0x4E, 255);
		const ImU32 bar_error = IM_COL32(0xD9, 0x6A, 0x72, 255);

		const float card_w = 316.0f * s;
		const float pad_l = 20.0f * s, pad_r = 14.0f * s, pad_t = 10.0f * s, pad_b = 10.0f * s;
		const float title_sz = 14.0f * s, content_sz = 12.5f * s;
		const float inner_w = card_w - pad_l - pad_r;
		const float gap = 8.0f * s;
		const float round = 0.0f; // square corners, no rounding
		const bool has_win = notify_host::g_win_w > 10.0f;
		const float base_x = has_win ? notify_host::g_win_x + 12.0f * s : 16.0f * s;
		const float base_y = has_win ? notify_host::g_win_y + 12.0f * s : 16.0f * s;

		float cursor_y = base_y;
		for (int idx = static_cast<int>(notifications.size()) - 1; idx >= 0; --idx)
		{
			ImGuiToast* toast = &notifications[idx];
			const char* title = toast->get_title();
			if (!title || !title[0])
				title = toast->get_default_title();
			const char* content = toast->get_content();
			const bool has_title = title && title[0];
			const bool has_content = content && content[0];
			const ImVec2 cts = has_content
				? reg->CalcTextSizeA(content_sz, FLT_MAX, inner_w, content, nullptr)
				: ImVec2(0.0f, 0.0f);
			const float title_h = has_title ? title_sz * 1.35f : 0.0f;
			const float t_gap = (has_title && has_content) ? 2.0f * s : 0.0f;
			const float body_h = title_h + t_gap + (has_content ? cts.y : 0.0f);
			const float card_h = pad_t + body_h + pad_b;
			const float card_y = cursor_y;
			if (card_y + card_h > vp_size.y - 8.0f * s)
				break;
			const float opacity = toast->get_fade_percent();
			// Slide in from the left over the first 200 ms (ease-out cubic),
			// mirroring the Aurion loader toast; fade rides get_fade_percent.
			float slide = 1.0f;
			const float toast_age = static_cast<float>(toast->get_elapsed_time());
			if (toast_age < 200.0f)
			{
				const float t = toast_age / 200.0f;
				const float inv = 1.0f - t;
				slide = 1.0f - inv * inv * inv;
			}
			const float slide_x = (1.0f - slide) * 22.0f * s;
			const ImVec2 pmin(base_x - slide_x, card_y);
			const ImVec2 pmax(base_x + card_w - slide_x, card_y + card_h);
			dl->AddRectFilled(pmin, pmax, ToastAlpha(card_bg, opacity), round);
			dl->AddRect(pmin, pmax, ToastAlpha(border, opacity), round, 0, 1.0f * s);

			ImU32 bar = bar_info;
			const int type = toast->get_type();
			if (type == ImGuiToastType_Error)
				bar = bar_error;
			else if (type == ImGuiToastType_Warning)
				bar = bar_warn;
			else if (type == ImGuiToastType_Success)
				bar = bar_success;
			// Thin left accent bar: flat colour signal, no tile/glow/progress strip.
			dl->AddRectFilled(ImVec2(pmin.x + 10.0f * s, pmin.y + 9.0f * s),
			                  ImVec2(pmin.x + 13.0f * s, pmax.y - 9.0f * s),
			                  ToastAlpha(bar, opacity), 1.5f * s);

			const float tx = pmin.x + pad_l;
			float ty = pmin.y + pad_t;
			if (has_title)
			{
				dl->AddText(font, title_sz, ImVec2(tx, ty), ToastAlpha(title_col, opacity), title);
				ty += title_h + t_gap;
			}
			if (has_content)
				dl->AddText(reg, content_sz, ImVec2(tx, ty), ToastAlpha(content_col, opacity), content, nullptr,
					inner_w);

			cursor_y = card_y + card_h + gap;
		}
	}
}

#endif