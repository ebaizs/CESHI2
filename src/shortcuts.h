#pragma once
#include "common.h"

// 打开统一快捷键管理窗口；配置保存在 %APPDATA%\LinuoClipboard\settings.ini
void OpenShortcutSettings(HWND owner, const RECT* anchorRect = nullptr);

// 在主窗口/标记窗口中判断当前按键是否匹配指定动作。
// action: Select/Crop/Pen/Rect/Ellipse/Circle/Text/Doodle/Arrow/Undo/Redo/Delete/Clear/Save/Cancel/OCR/Translate/RecordSave
bool MatchShortcut(const wchar_t* action, UINT vk, bool ctrl, bool shift, bool alt);
