// Runtime interface localization for the native Loader UI.
// Language index matches Settings -> Language -> Interface language:
// 0 English (US), 1 Deutsch, 2 Español, 3 Français, 4 Português (BR), 5 日本語.
#pragma once

#include <string>
#include <string_view>

namespace L10n {

constexpr int kLanguageCount = 6;
constexpr int kEnglish = 0;
constexpr int kGerman = 1;
constexpr int kSpanish = 2;
constexpr int kFrench = 3;
constexpr int kPortuguese = 4;
constexpr int kJapanese = 5;

void SetLanguage(int index);
int Language();
// Picks the closest supported UI language from the current Windows display
// language; returns the selected index (also applied).
int DetectSystemLanguage();
// Exact-match lookup of a UI string; returns the input unchanged when no
// translation is registered for the active language.
std::wstring Translate(std::wstring_view text);

} // namespace L10n
