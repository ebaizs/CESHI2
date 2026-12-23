#include "shortcuts.h"
#include <commctrl.h>
#include <algorithm>
#include <cwctype>
#include <iterator>

using namespace Gdiplus;

namespace {
struct ShortcutItem { const wchar_t* key; const wchar_t* label; const wchar_t* def; };
static const ShortcutItem kItems[] = {
    {L"Select",L"选取工具",L"Space"},
    {L"Crop",L"裁切工具",L"X"},
    {L"Pen",L"直线工具",L"L"},
    {L"Rect",L"矩形工具",L"R"},
    {L"Ellipse",L"椭圆工具",L"E"},
    {L"Circle",L"圆形工具",L"C"},
    {L"Text",L"文字工具",L"Ctrl+T"},
    {L"Doodle",L"涂鸦工具",L"B"},
    {L"Arrow",L"箭头工具",L"A"},
    {L"Undo",L"撤销",L"Ctrl+Z"},
    {L"Redo",L"重做",L"Ctrl+Y"},
    {L"Delete",L"删除选中标记",L"Delete"},
    {L"Clear",L"清空全部标记",L"Ctrl+Shift+Delete"},
    {L"Save",L"保存当前标记",L"Enter"},
    {L"Cancel",L"取消/关闭标记",L"Esc"},
    {L"OCR",L"文字识别（OCR）",L"Ctrl+Shift+O"},
    {L"Translate",L"文字翻译",L"Ctrl+Shift+T"},
    {L"RecordSave",L"记录：保存到文件",L"Ctrl+S"}
};
static HWND g_shortcutWindow = nullptr;

struct Palette {
    COLORREF bgTop, bgBottom, card, hover, line, text, sub, accent, accentSoft, soft;
};
struct State {
    HWND hwnd = nullptr, owner = nullptr;
    int dpi = 96, focus = -1, hover = -1;
    Palette pal{};
    HFONT titleFont = nullptr, bodyFont = nullptr, smallFont = nullptr;
    std::wstring values[sizeof(kItems)/sizeof(kItems[0])];
    RECT rows[sizeof(kItems)/sizeof(kItems[0])]{};
    RECT save{}, defaults{}, close{}, closeTop{};
    bool trackingMouse = false;
};

static State* Get(HWND h) { return (State*)GetWindowLongPtrW(h, GWLP_USERDATA); }
static int Scale(const State* s, int v) { return MulDiv(v, s ? s->dpi : 96, 96); }
static std::wstring IniPath() {
    wchar_t app[MAX_PATH]{};
    DWORD n = GetEnvironmentVariableW(L"APPDATA", app, MAX_PATH);
    std::wstring p = (n && n < MAX_PATH) ? app : L".";
    p += L"\\LinuoClipboard";
    CreateDirectoryW(p.c_str(), nullptr);
    return p + L"\\settings.ini";
}
static std::wstring Read(const wchar_t* section, const wchar_t* key, const wchar_t* def) {
    wchar_t b[128]{};
    GetPrivateProfileStringW(section, key, def, b, 128, IniPath().c_str());
    return b;
}
static std::wstring ReadShortcut(const wchar_t* key, const wchar_t* def) {
    // 直接读取用户保存值，不再把单键 T 自动改写为 Ctrl+T。
    return Read(L"AnnotationHotkeys", key, def);
}
static void WriteShortcut(const wchar_t* key, const std::wstring& value) {
    WritePrivateProfileStringW(L"AnnotationHotkeys", key, value.c_str(), IniPath().c_str());
}
static Palette LoadPalette() {
    const bool dark = Read(L"Settings", L"Theme", L"light") == L"dark";
    if (dark) return {
        RGB(27,31,41), RGB(17,20,27), RGB(30,34,44), RGB(39,46,60),
        RGB(45,52,67), RGB(236,240,248), RGB(141,151,170), RGB(79,140,255),
        RGB(35,49,75), RGB(34,39,50)
    };
    return {
        RGB(250,251,253), RGB(239,242,248), RGB(255,255,255), RGB(242,246,255),
        RGB(228,232,240), RGB(24,31,45), RGB(138,148,166), RGB(58,113,246),
        RGB(232,240,255), RGB(246,248,252)
    };
}
static int GetWindowDpi(HWND h) {
    using Fn = UINT(WINAPI*)(HWND);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (fn && h) {
        UINT d = fn(h);
        if (d >= 96 && d <= 480) return (int)d;
    }
    HDC dc = GetDC(nullptr);
    int d = dc ? GetDeviceCaps(dc, LOGPIXELSX) : 96;
    if (dc) ReleaseDC(nullptr, dc);
    return d >= 96 && d <= 480 ? d : 96;
}
static std::wstring KeyName(UINT vk) {
    if (vk >= 'A' && vk <= 'Z') return std::wstring(1, (wchar_t)vk);
    if (vk >= '0' && vk <= '9') return std::wstring(1, (wchar_t)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    switch (vk) {
    case VK_RETURN: return L"Enter"; case VK_ESCAPE: return L"Esc"; case VK_DELETE: return L"Delete";
    case VK_BACK: return L"Backspace"; case VK_SPACE: return L"Space"; case VK_TAB: return L"Tab";
    case VK_INSERT: return L"Insert"; case VK_HOME: return L"Home"; case VK_END: return L"End";
    case VK_PRIOR: return L"PageUp"; case VK_NEXT: return L"PageDown";
    case VK_LEFT: return L"Left"; case VK_RIGHT: return L"Right"; case VK_UP: return L"Up"; case VK_DOWN: return L"Down";
    case VK_OEM_1: return L";"; case VK_OEM_PLUS: return L"="; case VK_OEM_COMMA: return L",";
    case VK_OEM_MINUS: return L"-"; case VK_OEM_PERIOD: return L"."; case VK_OEM_2: return L"/";
    case VK_OEM_3: return L"`"; case VK_OEM_4: return L"["; case VK_OEM_5: return L"\\";
    case VK_OEM_6: return L"]"; case VK_OEM_7: return L"'";
    }
    return L"";
}
static bool IsModifier(UINT vk) {
    return vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL ||
           vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT ||
           vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU ||
           vk == VK_LWIN || vk == VK_RWIN;
}
static std::wstring CurrentSequence(UINT vk) {
    std::wstring s;
    if (GetKeyState(VK_CONTROL) & 0x8000) s += L"Ctrl+";
    if (GetKeyState(VK_SHIFT) & 0x8000) s += L"Shift+";
    if (GetKeyState(VK_MENU) & 0x8000) s += L"Alt+";
    s += KeyName(vk);
    return s;
}
static void Load(State* s) {
    for (size_t i = 0; i < std::size(kItems); ++i) s->values[i] = ReadShortcut(kItems[i].key, kItems[i].def);
}
static void Save(State* s) {
    for (size_t i = 0; i < std::size(kItems); ++i) WriteShortcut(kItems[i].key, s->values[i]);
}
static void MakeRound(HDC dc, const RECT& r, COLORREF fill, COLORREF line, int radius) {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    RectF rf((REAL)r.left + 0.5f, (REAL)r.top + 0.5f,
             (REAL)(r.right - r.left - 1), (REAL)(r.bottom - r.top - 1));
    SolidBrush brush(Color(255, GetRValue(fill), GetGValue(fill), GetBValue(fill)));
    // GDI+ 圆角路径，矩形较小时限制圆角半径，避免边缘过圆。
    REAL rr = (REAL)std::max(2, radius);
    REAL d = std::min(rr * 2.0f, std::min(rf.Width, rf.Height));
    GraphicsPath path;
    path.AddArc(rf.X, rf.Y, d, d, 180, 90);
    path.AddArc(rf.X + rf.Width - d, rf.Y, d, d, 270, 90);
    path.AddArc(rf.X + rf.Width - d, rf.Y + rf.Height - d, d, d, 0, 90);
    path.AddArc(rf.X, rf.Y + rf.Height - d, d, d, 90, 90);
    path.CloseFigure();
    g.FillPath(&brush, &path);
    if (line != CLR_INVALID) {
        Pen pen(Color(255, GetRValue(line), GetGValue(line), GetBValue(line)), 1.0f);
        g.DrawPath(&pen, &path);
    }
}
static void Label(HDC dc, const wchar_t* text, RECT r, COLORREF color, HFONT font,
                  UINT flags = DT_LEFT | DT_VCENTER | DT_SINGLELINE) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, color);
    HFONT old = font ? (HFONT)SelectObject(dc, font) : nullptr;
    DrawTextW(dc, text, -1, &r, flags | DT_END_ELLIPSIS);
    if (old) SelectObject(dc, old);
}
static void Layout(State* s) {
    RECT rc{}; GetClientRect(s->hwnd, &rc);
    const int margin = Scale(s, 18);
    const int rowTop = Scale(s, 82);
    const int footerTop = rc.bottom - Scale(s, 74);
    const int available = std::max(Scale(s, 18), footerTop - rowTop);
    const int pitch = std::min(Scale(s, 34), std::max(Scale(s, 19), available / (int)std::size(kItems)));
    const int rowH = std::max(Scale(s, 17), pitch - Scale(s, 3));
    for (size_t i = 0; i < std::size(kItems); ++i) {
        int y = rowTop + (int)i * pitch;
        s->rows[i] = { margin, y, rc.right - margin, y + rowH };
    }
    s->defaults = { margin, rc.bottom - Scale(s, 48), margin + Scale(s, 112), rc.bottom - Scale(s, 12) };
    s->close = { rc.right - margin - Scale(s, 82), rc.bottom - Scale(s, 48), rc.right - margin, rc.bottom - Scale(s, 12) };
    s->save = { s->close.left - Scale(s, 96), rc.bottom - Scale(s, 48), s->close.left - Scale(s, 10), rc.bottom - Scale(s, 12) };
    s->closeTop = { rc.right - Scale(s, 48), Scale(s, 13), rc.right - Scale(s, 14), Scale(s, 47) };
}
static void Paint(State* s, HDC dc) {
    RECT rc{}; GetClientRect(s->hwnd, &rc);
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    LinearGradientBrush bg(Rect(0, 0, rc.right, rc.bottom),
        Color(255, GetRValue(s->pal.bgTop), GetGValue(s->pal.bgTop), GetBValue(s->pal.bgTop)),
        Color(255, GetRValue(s->pal.bgBottom), GetGValue(s->pal.bgBottom), GetBValue(s->pal.bgBottom)),
        LinearGradientModeVertical);
    g.FillRectangle(&bg, 0, 0, rc.right, rc.bottom);

    RECT accent{ Scale(s, 18), Scale(s, 9), Scale(s, 66), Scale(s, 12) };
    MakeRound(dc, accent, s->pal.accent, CLR_INVALID, Scale(s, 2));
    Label(dc, L"快捷键设置", RECT{ Scale(s, 18), Scale(s, 17), rc.right - Scale(s, 60), Scale(s, 44) }, s->pal.text, s->titleFont);
    Label(dc, L"点击右侧按键框后直接按组合键；Backspace 清空，支持 Ctrl / Shift / Alt 组合。",
          RECT{ Scale(s, 18), Scale(s, 45), rc.right - Scale(s, 54), Scale(s, 68) }, s->pal.sub, s->smallFont);

    // 关闭图标按钮
    MakeRound(dc, s->closeTop, s->pal.card, s->pal.line, Scale(s, 9));
    Pen closePen(Color(255, GetRValue(s->pal.sub), GetGValue(s->pal.sub), GetBValue(s->pal.sub)), (REAL)std::max(1, Scale(s, 2)));
    closePen.SetStartCap(LineCapRound); closePen.SetEndCap(LineCapRound);
    int cx = (s->closeTop.left + s->closeTop.right) / 2;
    int cy = (s->closeTop.top + s->closeTop.bottom) / 2;
    g.DrawLine(&closePen, cx - Scale(s, 5), cy - Scale(s, 5), cx + Scale(s, 5), cy + Scale(s, 5));
    g.DrawLine(&closePen, cx + Scale(s, 5), cy - Scale(s, 5), cx - Scale(s, 5), cy + Scale(s, 5));

    for (size_t i = 0; i < std::size(kItems); ++i) {
        RECT r = s->rows[i];
        bool active = s->focus == (int)i;
        bool hovered = s->hover == (int)i;
        COLORREF rowFill = active ? s->pal.accentSoft : (hovered ? s->pal.hover : s->pal.card);
        COLORREF rowLine = active ? s->pal.accent : s->pal.line;
        MakeRound(dc, r, rowFill, rowLine, Scale(s, 8));
        RECT label = r;
        label.left += Scale(s, 12);
        label.right -= Scale(s, 190);
        Label(dc, kItems[i].label, label, s->pal.text, s->bodyFont);

        RECT value{ r.right - Scale(s, 176), r.top + Scale(s, 3), r.right - Scale(s, 8), r.bottom - Scale(s, 3) };
        MakeRound(dc, value, s->pal.soft, active ? s->pal.accent : s->pal.line, Scale(s, 6));
        std::wstring text = (active && s->values[i].empty()) ? L"请按下快捷键" :
                            (s->values[i].empty() ? L"未设置" : s->values[i]);
        Label(dc, text.c_str(), value, active ? s->pal.accent : (s->values[i].empty() ? s->pal.sub : s->pal.text),
              s->bodyFont, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    RECT hint{ Scale(s, 18), rc.bottom - Scale(s, 70), rc.right - Scale(s, 18), rc.bottom - Scale(s, 51) };
    Label(dc, L"提示：保存前会检查快捷键重复；更改后立即写入本机设置。", hint, s->pal.sub, s->smallFont);
    auto button = [&](RECT r, const wchar_t* text, bool primary) {
        MakeRound(dc, r, primary ? s->pal.accent : s->pal.card,
                  primary ? s->pal.accent : s->pal.line, Scale(s, 8));
        Label(dc, text, r, primary ? RGB(255,255,255) : s->pal.text, s->bodyFont,
              DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };
    button(s->defaults, L"恢复默认", false);
    button(s->save, L"保存", true);
    button(s->close, L"关闭", false);
}
static void DestroyFonts(State* s) {
    if (!s) return;
    if (s->titleFont) DeleteObject(s->titleFont);
    if (s->bodyFont) DeleteObject(s->bodyFont);
    if (s->smallFont) DeleteObject(s->smallFont);
    s->titleFont = s->bodyFont = s->smallFont = nullptr;
}
static LRESULT CALLBACK Proc(HWND h, UINT m, WPARAM w, LPARAM l) {
    State* s = Get(h);
    switch (m) {
    case WM_NCCREATE: {
        auto* cs = (CREATESTRUCTW*)l;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_CREATE:
        s = Get(h); s->hwnd = h; s->pal = LoadPalette(); Load(s);
        s->titleFont = CreateFontW(-Scale(s, 18), 0, 0, 0, FW_BOLD, 0, 0, 0, DEFAULT_CHARSET,
            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        s->bodyFont = CreateFontW(-Scale(s, 11), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        s->smallFont = CreateFontW(-Scale(s, 9), 0, 0, 0, FW_NORMAL, 0, 0, 0, DEFAULT_CHARSET,
            OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        Layout(s); return 0;
    case WM_SIZE: Layout(s); InvalidateRect(h, nullptr, TRUE); return 0;
    case WM_PAINT: {
        // 快捷键设置窗口同样走内存缓冲，消除鼠标悬停时的整窗闪烁。
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(h, &ps);
        RECT rc{};
        GetClientRect(h, &rc);
        int bw = rc.right > 0 ? rc.right : 1, bh = rc.bottom > 0 ? rc.bottom : 1;
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, bw, bh);
        HGDIOBJ old = SelectObject(mem, bmp);
        Paint(s, mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_MOUSEMOVE: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (!s->trackingMouse) { TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, h, 0 }; TrackMouseEvent(&tme); s->trackingMouse = true; }
        int hit = -1;
        for (size_t i = 0; i < std::size(kItems); ++i) if (PtInRect(&s->rows[i], p)) { hit = (int)i; break; }
        if (hit != s->hover) { s->hover = hit; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_MOUSELEAVE: s->trackingMouse = false; s->hover = -1; InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_LBUTTONDOWN: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (PtInRect(&s->closeTop, p) || PtInRect(&s->close, p)) { DestroyWindow(h); return 0; }
        for (size_t i = 0; i < std::size(kItems); ++i) {
            if (PtInRect(&s->rows[i], p)) { s->focus = (int)i; SetFocus(h); InvalidateRect(h, nullptr, FALSE); return 0; }
        }
        if (PtInRect(&s->defaults, p)) {
            for (size_t i = 0; i < std::size(kItems); ++i) s->values[i] = kItems[i].def;
            s->focus = -1; InvalidateRect(h, nullptr, FALSE); return 0;
        }
        if (PtInRect(&s->save, p)) {
            for (size_t i = 0; i < std::size(kItems); ++i) {
                if (s->values[i].empty()) continue;
                for (size_t j = i + 1; j < std::size(kItems); ++j) {
                    if (!s->values[j].empty() && _wcsicmp(s->values[i].c_str(), s->values[j].c_str()) == 0) {
                        std::wstring msg = L"快捷键冲突：" + std::wstring(kItems[i].label) + L" 与 " + kItems[j].label + L" 使用了相同按键。";
                        MessageBoxW(h, msg.c_str(), L"快捷键冲突", MB_OK | MB_ICONWARNING);
                        s->focus = (int)j; InvalidateRect(h, nullptr, FALSE); return 0;
                    }
                }
            }
            Save(s); DestroyWindow(h); return 0;
        }
        // 顶部空白区域可拖动窗口，便于在按钮附近微调位置。
        if (p.y < Scale(s, 76)) { ReleaseCapture(); SendMessageW(h, WM_NCLBUTTONDOWN, HTCAPTION, 0); return 0; }
        return 0;
    }
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
        if (s->focus >= 0) {
            UINT vk = (UINT)w;
            if (vk == VK_BACK) s->values[s->focus].clear();
            else if (!IsModifier(vk)) {
                std::wstring key = CurrentSequence(vk);
                if (!key.empty()) s->values[s->focus] = key;
            }
            InvalidateRect(h, nullptr, FALSE); return 0;
        }
        if (w == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY:
        g_shortcutWindow = nullptr;
        DestroyFonts(s);
        delete s;
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}
}

void OpenShortcutSettings(HWND owner, const RECT* anchorRect) {
    if (g_shortcutWindow) {
        ShowWindow(g_shortcutWindow, SW_SHOW);
        SetForegroundWindow(g_shortcutWindow);
        return;
    }
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = Proc; wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW); wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"LinuoShortcutSettings";
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return;

    auto* s = new State();
    s->owner = owner; s->dpi = GetWindowDpi(owner);
    RECT wa{}; SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int width = Scale(s, 520);
    int height = std::min(Scale(s, 760), (int)(wa.bottom - wa.top) - Scale(s, 20));
    height = std::max(Scale(s, 520), height);
    int x = (wa.left + wa.right - width) / 2;
    int y = (wa.top + wa.bottom - height) / 2;
    if (owner && anchorRect) {
        RECT ar = *anchorRect;
        MapWindowPoints(owner, HWND_DESKTOP, (POINT*)&ar, 2);
        // 弹窗右侧贴近入口按钮左边，并以按钮垂直中心对齐；空间不足时自动贴合工作区边缘。
        x = ar.left - width - Scale(s, 8);
        y = (ar.top + ar.bottom - height) / 2;
        x = std::clamp(x, (int)wa.left + Scale(s, 8), (int)wa.right - width - Scale(s, 8));
        y = std::clamp(y, (int)wa.top + Scale(s, 8), (int)wa.bottom - height - Scale(s, 8));
    }
    g_shortcutWindow = CreateWindowExW(WS_EX_TOOLWINDOW, L"LinuoShortcutSettings", L"快捷键设置",
        WS_POPUP | WS_BORDER, x, y, width, height, owner, nullptr, GetModuleHandleW(nullptr), s);
    if (g_shortcutWindow) {
        HRGN region = CreateRoundRectRgn(0, 0, width + 1, height + 1, Scale(s, 16), Scale(s, 16));
        if (region) SetWindowRgn(g_shortcutWindow, region, TRUE);
        ShowWindow(g_shortcutWindow, SW_SHOW);
        UpdateWindow(g_shortcutWindow);
        SetForegroundWindow(g_shortcutWindow);
    } else {
        DestroyFonts(s);
        delete s;
    }
}

bool MatchShortcut(const wchar_t* action, UINT vk, bool ctrl, bool shift, bool alt) {
    if (!action) return false;
    const wchar_t* def = L"";
    for (const auto& item : kItems) if (_wcsicmp(item.key, action) == 0) { def = item.def; break; }
    std::wstring configured = ReadShortcut(action, def);
    std::wstring current;
    if (ctrl) current += L"Ctrl+";
    if (shift) current += L"Shift+";
    if (alt) current += L"Alt+";
    current += KeyName(vk);
    return !current.empty() && _wcsicmp(configured.c_str(), current.c_str()) == 0;
}
