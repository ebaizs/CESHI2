#pragma once
#include "common.h"

// OCR line geometry is mapped back to the source image's pixel coordinates.
struct WindowsOcrLine {
    std::wstring text;
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
};

struct WindowsOcrResult {
    std::wstring text;
    std::wstring error;
    std::wstring engineName;
    std::vector<WindowsOcrLine> lines;
    uint32_t imageWidth = 0;
    uint32_t imageHeight = 0;
};

// Windows.Media.Ocr C++/WinRT 进程内调用。文本图片只在本机处理，不调用百度 OCR。
// 为兼容普通桌面 EXE，调用前不做 Package Identity 拦截；是否可用由系统运行时结果决定。
WindowsOcrResult RecognizeWindowsOcrPng(const std::vector<BYTE>& pngData);
