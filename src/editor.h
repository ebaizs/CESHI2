#pragma once
#include "common.h"
#include "capture.h"
constexpr UINT WM_EDITOR_SAVE = WM_APP + 31;
constexpr UINT WM_LONG_CAPTURE_STARTED = WM_APP + 32;
void SetCaptureEditorTheme(bool darkMode);
void OpenCaptureEditor(HWND owner, const std::vector<BYTE>& png, const RECT* sourceRect, int64_t recordId = 0, const std::wstring& recordLabel = L"截屏记录");
