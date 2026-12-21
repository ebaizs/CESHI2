#pragma once
#include "common.h"

constexpr UINT WM_TRANSLATOR_CONFIG_SAVED = WM_APP + 0x350;

struct TranslatorConfig {
    std::wstring imageAppId;
    std::wstring imageKey;
};

bool LoadTranslatorConfig(TranslatorConfig& config);
bool SaveTranslatorConfig(const TranslatorConfig& config, std::wstring* error = nullptr);
void OpenTranslatorSettings(HWND owner);
// 百度图片翻译 V1.0：返回整图译文及实景回填图片。独立文本翻译接口不再提供。
bool TranslateBaiduImage(const TranslatorConfig& config,
                         const std::vector<BYTE>& imageBytes,
                         const std::wstring& targetLanguage,
                         std::wstring& sourceText,
                         std::wstring& translatedText,
                         std::vector<BYTE>& translatedImage,
                         std::wstring& errorText);
