#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <vector>

// 拖拽载荷：图片按 PNG 临时文件拖出（CF_HDROP），文本按纯文本拖出（CF_UNICODETEXT）
struct DragPayloadItem {
    bool isImage = false;
    std::wstring text;
    std::vector<BYTE> png;
};

// 发起一次拖拽，阻塞到目标放下或取消；返回是否被目标接收
bool DragOutStart(const std::vector<DragPayloadItem>& items, HWND owner);

// 图片拖放成功后，将混合选择中的文本单独粘贴到当前放置目标，并恢复原系统剪贴板。
bool DragOutPasteText(const std::wstring& text, HWND owner);
