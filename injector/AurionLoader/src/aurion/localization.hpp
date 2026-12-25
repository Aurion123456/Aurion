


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


int DetectSystemLanguage();


std::wstring Translate(std::wstring_view text);

}
