#pragma once
#include "common.h"

constexpr UINT WM_CAPTURE_READY = WM_APP + 21;
constexpr UINT WM_LONG_CAPTURE_DONE = WM_APP + 22;
struct CaptureResult {
    std::vector<BYTE> png;
    RECT rect{};
    bool hasRect = false;
    std::wstring error;
    int64_t recordId = 0;
    std::wstring recordLabel;
};

void StartRegionPicker(HWND owner);
bool StartLongCapture(HWND owner, RECT rect);
void StopLongCapture();
void WaitLongCapture();
bool IsLongCaptureRunning();
bool RegisterLongCaptureKeyboard(HWND owner);
void UnregisterLongCaptureKeyboard();
bool HandleLongCaptureRawInput(HRAWINPUT input);
std::vector<BYTE> CaptureRectPng(const RECT& rect);
