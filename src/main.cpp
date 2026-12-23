#include "common.h"
#include "capture.h"
#include "editor.h"
#include "shortcuts.h"
#include "classify.h"
#include "dragout.h"
#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <commdlg.h>
#include <shlwapi.h>
#include <exdisp.h>
#include <oleauto.h>
#include <filesystem>
#include <algorithm>
#include <sstream>
#include <fstream>
#include <exception>
#include <iterator>
#include <memory>
#include <cmath>
#include <map>
#include <cstdio>

using namespace Gdiplus;

// ===========================================================================
// 全局状态
// ===========================================================================
static HINSTANCE g_inst = nullptr;
static HWND g_main = nullptr, g_search = nullptr, g_text = nullptr, g_imagePreview = nullptr, g_settings = nullptr;
static Store g_store;
static std::vector<Record> g_records;
static std::set<int64_t> g_checked;
// 列表行的「拖出到输入框」手势状态
static bool g_rowDragArmed = false;
static bool g_rowDragStarted = false;
static POINT g_rowDragStart{};
static int g_rowDragIdx = -1;
static std::vector<int> g_rowH;
static std::map<int64_t, std::shared_ptr<Bitmap>> g_thumbs;
static int g_tab = 0;            // 0 全部 1 截图 2 图片 3 文本 4 网址 5 命令 6 代码 7 文件
static int g_page = 0;           // 0 列表 1 文本详情
static int64_t g_current = 0;
static int g_scroll = 0, g_contentH = 0;
static bool g_loadingText = false;
static bool g_searchVisible = false;
static bool g_topmost = true, g_dockRight = true;
static int g_previewSeconds = 3;
static int g_mainHeightPercent = 50; // 主面板高度：可用工作区高度的百分比
static DWORD g_lastClipboardSeq = 0;
static uint64_t g_lastImageHash = 0;
static std::unique_ptr<Bitmap> g_previewBmp;
static NOTIFYICONDATAW g_tray{};
static HICON g_trayIcon = nullptr;
static bool g_trayIconOwned = false;
static bool g_trayAdded = false;
static RECT g_lastCaptureRect{};
static bool g_hasLastCaptureRect = false;
static bool g_clipProcessing = false;

static float g_scale = 1.0f;
static int g_theme = 0;   // 0 浅色 1 深色

static constexpr wchar_t MAIN_CLASS[] = L"WindowsAssistantMainV12";
static constexpr wchar_t PREVIEW_CLASS[] = L"LinuoImagePeekUi2";
static constexpr wchar_t SETTINGS_CLASS[] = L"LinuoSettingsUi2";
static constexpr UINT ID_SEARCH_EDIT = 1001;
static constexpr UINT ID_TEXT = 1002;

// ===========================================================================
// 配色
// ===========================================================================
struct Pal {
    COLORREF bgTop, bgBot, card, hover, line, text, sub, accent, accentSoft,
        danger, dangerSoft, white, soft, stroke, track;
};
static const Pal PAL_LIGHT = {
    RGB(250,251,253), RGB(239,242,248), RGB(255,255,255), RGB(242,246,255),
    RGB(228,232,240), RGB(24,31,45), RGB(138,148,166), RGB(58,113,246),
    RGB(232,240,255), RGB(224,84,92), RGB(253,238,239), RGB(255,255,255),
    RGB(246,248,252), RGB(226,231,240), RGB(230,234,242)
};
static const Pal PAL_DARK = {
    RGB(27,31,41), RGB(17,20,27), RGB(30,34,44), RGB(39,46,60),
    RGB(45,52,67), RGB(236,240,248), RGB(141,151,170), RGB(79,140,255),
    RGB(35,49,75), RGB(235,110,118), RGB(58,34,38), RGB(255,255,255),
    RGB(34,39,50), RGB(48,56,72), RGB(40,47,61)
};
static Pal g_pal = PAL_LIGHT;
static HBRUSH g_brCard = nullptr, g_brBg = nullptr;

static HFONT g_f10 = nullptr, g_f11 = nullptr, g_f11b = nullptr, g_f12 = nullptr,
    g_f12b = nullptr, g_f13b = nullptr, g_f15b = nullptr;

static int S(int v) { return (int)std::lround((float)v * g_scale); }

static COLORREF Mix(COLORREF a, COLORREF b, float t) {
    return RGB((int)(GetRValue(a) * (1 - t) + GetRValue(b) * t),
               (int)(GetGValue(a) * (1 - t) + GetGValue(b) * t),
               (int)(GetBValue(a) * (1 - t) + GetBValue(b) * t));
}

static void ApplyPalette() {
    g_pal = g_theme ? PAL_DARK : PAL_LIGHT;
    if (g_brCard) DeleteObject(g_brCard);
    if (g_brBg) DeleteObject(g_brBg);
    g_brCard = CreateSolidBrush(g_pal.card);
    g_brBg = CreateSolidBrush(g_pal.bgBot);
}

static void CreateUiFonts() {
    HFONT* fonts[] = { &g_f10, &g_f11, &g_f11b, &g_f12, &g_f12b, &g_f13b, &g_f15b };
    for (auto f : fonts) if (*f) { DeleteObject(*f); *f = nullptr; }
    const wchar_t* face = L"Microsoft YaHei UI";
    g_f10  = CreateFontW(-S(10), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    g_f11  = CreateFontW(-S(11), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    g_f11b = CreateFontW(-S(11), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    g_f12  = CreateFontW(-S(12), 0, 0, 0, FW_NORMAL,   0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    g_f12b = CreateFontW(-S(12), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    g_f13b = CreateFontW(-S(13), 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
    g_f15b = CreateFontW(-S(15), 0, 0, 0, FW_BOLD,     0, 0, 0, DEFAULT_CHARSET, OUT_TT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, face);
}

// ===========================================================================
// 矢量图标
// ===========================================================================
enum Glyph {
    GL_NONE = 0, GL_ALL, GL_CAMERA, GL_PHOTO, GL_TEXT, GL_GLOBE, GL_TERM, GL_CODE, GL_FILE,
    GL_SEARCH, GL_PIN, GL_GEAR, GL_CLOSE, GL_CHECK, GL_DOWNLOAD, GL_TRASH, GL_COPY,
    GL_PEN, GL_STAR, GL_BACK, GL_CLIP
};

static void RRPath(GraphicsPath& path, RectF r, float radius) {
    if (r.Width <= 0 || r.Height <= 0) return;
    if (radius <= 0.2f) { path.AddRectangle(r); return; }
    float d = radius * 2.0f;
    d = std::min(d, std::min(r.Width, r.Height));
    path.AddArc(r.X, r.Y, d, d, 180, 90);
    path.AddArc(r.X + r.Width - d, r.Y, d, d, 270, 90);
    path.AddArc(r.X + r.Width - d, r.Y + r.Height - d, d, d, 0, 90);
    path.AddArc(r.X, r.Y + r.Height - d, d, d, 90, 90);
    path.CloseFigure();
}

static void StrokeRR(Graphics& g, Pen& p, RectF r, float radius) {
    GraphicsPath path;
    RRPath(path, r, radius);
    g.DrawPath(&p, &path);
}

static void DrawGlyph(Graphics& g, int id, RECT r, COLORREF col, float lw) {
    if (id == GL_NONE) return;
    RectF rf((REAL)r.left, (REAL)r.top, (REAL)(r.right - r.left), (REAL)(r.bottom - r.top));
    REAL cx = rf.X + rf.Width / 2.0f, cy = rf.Y + rf.Height / 2.0f;
    REAL w = rf.Width, h = rf.Height;
    Color cc(255, GetRValue(col), GetGValue(col), GetBValue(col));
    Pen p(cc, lw);
    p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
    p.SetLineJoin(LineJoinRound);
    SolidBrush br(cc);

    switch (id) {
    case GL_ALL: {
        float m = w * 0.08f, gap = w * 0.12f;
        float cell = (w - 2 * m - gap) / 2.0f;
        for (int i = 0; i < 2; i++) for (int j = 0; j < 2; j++) {
            RectF q(rf.X + m + j * (cell + gap), rf.Y + m + i * (cell + gap), cell, cell);
            StrokeRR(g, p, q, cell * 0.24f);
        }
        break;
    }
    case GL_CAMERA: {
        float bw = w * 0.86f, bh = h * 0.52f;
        float bx = cx - bw / 2, by = cy - h * 0.12f;
        StrokeRR(g, p, RectF(bx, by, bw, bh), h * 0.12f);
        StrokeRR(g, p, RectF(cx - w * 0.13f, by - h * 0.13f, w * 0.26f, h * 0.15f), h * 0.07f);
        g.DrawEllipse(&p, cx - h * 0.16f, by + bh * 0.52f - h * 0.16f, h * 0.32f, h * 0.32f);
        break;
    }
    case GL_PHOTO: {
        RectF f(cx - w * 0.42f, cy - h * 0.34f, w * 0.84f, h * 0.68f);
        StrokeRR(g, p, f, h * 0.11f);
        g.DrawEllipse(&p, f.X + f.Width * 0.17f, f.Y + f.Height * 0.15f, f.Width * 0.15f, f.Width * 0.15f);
        PointF pts[] = {
            PointF(f.X + f.Width * 0.07f, f.Y + f.Height * 0.86f),
            PointF(f.X + f.Width * 0.38f, f.Y + f.Height * 0.38f),
            PointF(f.X + f.Width * 0.58f, f.Y + f.Height * 0.66f),
            PointF(f.X + f.Width * 0.72f, f.Y + f.Height * 0.48f),
            PointF(f.X + f.Width * 0.93f, f.Y + f.Height * 0.86f)
        };
        g.DrawLines(&p, pts, 5);
        break;
    }
    case GL_TEXT: {
        REAL x0 = cx - w * 0.36f;
        g.DrawLine(&p, x0, cy - h * 0.26f, x0 + w * 0.72f, cy - h * 0.26f);
        g.DrawLine(&p, x0, cy, x0 + w * 0.60f, cy);
        g.DrawLine(&p, x0, cy + h * 0.26f, x0 + w * 0.40f, cy + h * 0.26f);
        break;
    }
    case GL_GLOBE: {
        REAL r = std::min(w, h) * 0.42f;
        g.DrawEllipse(&p, cx - r, cy - r, r * 2, r * 2);
        g.DrawEllipse(&p, cx - r * 0.42f, cy - r, r * 0.84f, r * 2);
        g.DrawLine(&p, cx - r, cy, cx + r, cy);
        g.DrawLine(&p, cx - r * 0.84f, cy - r * 0.46f, cx + r * 0.84f, cy - r * 0.46f);
        g.DrawLine(&p, cx - r * 0.84f, cy + r * 0.46f, cx + r * 0.84f, cy + r * 0.46f);
        break;
    }
    case GL_TERM: {
        RectF f(cx - w * 0.43f, cy - h * 0.33f, w * 0.86f, h * 0.66f);
        StrokeRR(g, p, f, h * 0.13f);
        g.DrawLine(&p, cx - w * 0.27f, cy - h * 0.11f, cx - w * 0.15f, cy);
        g.DrawLine(&p, cx - w * 0.15f, cy, cx - w * 0.27f, cy + h * 0.11f);
        g.DrawLine(&p, cx, cy + h * 0.11f, cx + w * 0.19f, cy + h * 0.11f);
        break;
    }
    case GL_CODE: {
        g.DrawLine(&p, cx - w * 0.12f, cy - h * 0.24f, cx - w * 0.34f, cy);
        g.DrawLine(&p, cx - w * 0.34f, cy, cx - w * 0.12f, cy + h * 0.24f);
        g.DrawLine(&p, cx + w * 0.12f, cy - h * 0.24f, cx + w * 0.34f, cy);
        g.DrawLine(&p, cx + w * 0.34f, cy, cx + w * 0.12f, cy + h * 0.24f);
        g.DrawLine(&p, cx + w * 0.06f, cy - h * 0.30f, cx - w * 0.06f, cy + h * 0.30f);
        break;
    }
    case GL_FILE: {
        RectF f(cx - w * 0.30f, cy - h * 0.38f, w * 0.60f, h * 0.76f);
        StrokeRR(g, p, f, h * 0.06f);
        g.DrawLine(&p, f.X + f.Width * 0.14f, f.Y + f.Height * 0.30f, f.X + f.Width * 0.86f, f.Y + f.Height * 0.30f);
        g.DrawLine(&p, f.X + f.Width * 0.14f, f.Y + f.Height * 0.52f, f.X + f.Width * 0.72f, f.Y + f.Height * 0.52f);
        break;
    }
    case GL_SEARCH: {
        REAL r = std::min(w, h) * 0.26f;
        g.DrawEllipse(&p, cx - w * 0.06f - r, cy - h * 0.06f - r, r * 2, r * 2);
        g.DrawLine(&p, cx - w * 0.06f + r * 0.70f, cy - h * 0.06f + r * 0.70f,
                   cx + w * 0.30f, cy + h * 0.30f);
        break;
    }
    case GL_PIN: {
        g.DrawLine(&p, cx - w * 0.30f, cy - h * 0.33f, cx + w * 0.30f, cy - h * 0.33f);
        g.DrawLine(&p, cx, cy - h * 0.33f, cx, cy + h * 0.33f);
        g.DrawLine(&p, cx - w * 0.17f, cy - h * 0.01f, cx, cy - h * 0.19f);
        g.DrawLine(&p, cx, cy - h * 0.19f, cx + w * 0.17f, cy - h * 0.01f);
        break;
    }
    case GL_GEAR: {
        REAL r = std::min(w, h) * 0.40f;
        for (int i = 0; i < 8; i++) {
            REAL a = (REAL)(i * 3.14159265f / 4.0f);
            g.DrawLine(&p, cx + cosf(a) * r * 0.72f, cy + sinf(a) * r * 0.72f,
                       cx + cosf(a) * r, cy + sinf(a) * r);
        }
        g.DrawEllipse(&p, cx - r * 0.60f, cy - r * 0.60f, r * 1.20f, r * 1.20f);
        break;
    }
    case GL_CLOSE: {
        g.DrawLine(&p, cx - w * 0.27f, cy - h * 0.27f, cx + w * 0.27f, cy + h * 0.27f);
        g.DrawLine(&p, cx + w * 0.27f, cy - h * 0.27f, cx - w * 0.27f, cy + h * 0.27f);
        break;
    }
    case GL_CHECK: {
        g.DrawLine(&p, cx - w * 0.28f, cy + h * 0.01f, cx - w * 0.07f, cy + h * 0.22f);
        g.DrawLine(&p, cx - w * 0.07f, cy + h * 0.22f, cx + w * 0.30f, cy - h * 0.21f);
        break;
    }
    case GL_DOWNLOAD: {
        g.DrawLine(&p, cx, cy - h * 0.33f, cx, cy + h * 0.12f);
        g.DrawLine(&p, cx - w * 0.17f, cy - h * 0.05f, cx, cy + h * 0.12f);
        g.DrawLine(&p, cx + w * 0.17f, cy - h * 0.05f, cx, cy + h * 0.12f);
        g.DrawLine(&p, cx - w * 0.30f, cy + h * 0.12f, cx - w * 0.30f, cy + h * 0.33f);
        g.DrawLine(&p, cx - w * 0.30f, cy + h * 0.33f, cx + w * 0.30f, cy + h * 0.33f);
        g.DrawLine(&p, cx + w * 0.30f, cy + h * 0.33f, cx + w * 0.30f, cy + h * 0.12f);
        break;
    }
    case GL_TRASH: {
        g.DrawLine(&p, cx - w * 0.31f, cy - h * 0.25f, cx + w * 0.31f, cy - h * 0.25f);
        StrokeRR(g, p, RectF(cx - w * 0.10f, cy - h * 0.37f, w * 0.20f, h * 0.12f), h * 0.05f);
        GraphicsPath body;
        body.AddLine(cx - w * 0.23f, cy - h * 0.21f, cx + w * 0.23f, cy - h * 0.21f);
        body.AddLine(cx + w * 0.23f, cy - h * 0.21f, cx + w * 0.17f, cy + h * 0.33f);
        body.AddLine(cx + w * 0.17f, cy + h * 0.33f, cx - w * 0.17f, cy + h * 0.33f);
        body.AddLine(cx - w * 0.17f, cy + h * 0.33f, cx - w * 0.23f, cy - h * 0.21f);
        body.CloseFigure();
        g.DrawPath(&p, &body);
        break;
    }
    case GL_COPY: {
        StrokeRR(g, p, RectF(cx - w * 0.35f, cy - h * 0.35f, w * 0.44f, h * 0.44f), w * 0.09f);
        StrokeRR(g, p, RectF(cx - w * 0.09f, cy - h * 0.09f, w * 0.44f, h * 0.44f), w * 0.09f);
        break;
    }
    case GL_PEN: {
        g.DrawLine(&p, cx - w * 0.29f, cy + h * 0.29f, cx + w * 0.20f, cy - h * 0.26f);
        g.DrawLine(&p, cx - w * 0.31f, cy + h * 0.31f, cx - w * 0.19f, cy + h * 0.27f);
        g.DrawLine(&p, cx + w * 0.05f, cy - h * 0.10f, cx + w * 0.23f, cy + h * 0.08f);
        break;
    }
    case GL_STAR: {
        PointF pts[10];
        REAL R = std::min(w, h) * 0.42f, r2 = R * 0.42f;
        for (int i = 0; i < 10; i++) {
            REAL ang = (REAL)(-1.5707963 + i * 0.6283185);
            REAL rr = (i % 2 == 0) ? R : r2;
            pts[i] = PointF(cx + cosf(ang) * rr, cy + sinf(ang) * rr);
        }
        g.FillPolygon(&br, pts, 10);
        break;
    }
    case GL_BACK: {
        g.DrawLine(&p, cx + w * 0.12f, cy - h * 0.25f, cx - w * 0.16f, cy);
        g.DrawLine(&p, cx - w * 0.16f, cy, cx + w * 0.12f, cy + h * 0.25f);
        break;
    }
    case GL_CLIP: {
        StrokeRR(g, p, RectF(cx - w * 0.25f, cy - h * 0.29f, w * 0.50f, h * 0.64f), h * 0.10f);
        StrokeRR(g, p, RectF(cx - w * 0.10f, cy - h * 0.37f, w * 0.20f, h * 0.13f), h * 0.06f);
        g.DrawLine(&p, cx - w * 0.13f, cy + h * 0.01f, cx + w * 0.13f, cy + h * 0.01f);
        g.DrawLine(&p, cx - w * 0.13f, cy + h * 0.16f, cx + w * 0.05f, cy + h * 0.16f);
        break;
    }
    default: break;
    }
}

// ===========================================================================
// 绘制工具
// ===========================================================================
static void FillRR(HDC dc, RECT rc, COLORREF fill, COLORREF stroke, int radius) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    RectF r((REAL)rc.left, (REAL)rc.top, (REAL)(rc.right - rc.left), (REAL)(rc.bottom - rc.top));
    GraphicsPath path;
    RRPath(path, r, (float)radius);
    SolidBrush b(Color(255, GetRValue(fill), GetGValue(fill), GetBValue(fill)));
    g.FillPath(&b, &path);
    if (stroke != CLR_INVALID) {
        Pen pen(Color(255, GetRValue(stroke), GetGValue(stroke), GetBValue(stroke)), 1.0f);
        g.DrawPath(&pen, &path);
    }
}

static void FillRRGradient(HDC dc, RECT rc, COLORREF c1, COLORREF c2, int radius) {
    if (rc.right <= rc.left || rc.bottom <= rc.top) return;
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    RectF r((REAL)rc.left, (REAL)rc.top, (REAL)(rc.right - rc.left), (REAL)(rc.bottom - rc.top));
    GraphicsPath path;
    RRPath(path, r, (float)radius);
    LinearGradientBrush b(r, Color(255, GetRValue(c1), GetGValue(c1), GetBValue(c1)),
                          Color(255, GetRValue(c2), GetGValue(c2), GetBValue(c2)),
                          LinearGradientModeVertical);
    g.FillPath(&b, &path);
}

static void Txt(HDC dc, const std::wstring& s, HFONT f, COLORREF c, RECT rc, UINT flags) {
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, c);
    HFONT old = (HFONT)SelectObject(dc, f);
    DrawTextW(dc, s.c_str(), (int)s.size(), &rc, flags);
    SelectObject(dc, old);
}

static SIZE TextSize(HWND h, const std::wstring& s, HFONT f) {
    HDC dc = GetDC(h);
    HFONT old = (HFONT)SelectObject(dc, f);
    SIZE sz{};
    GetTextExtentPoint32W(dc, s.c_str(), (int)s.size(), &sz);
    SelectObject(dc, old);
    ReleaseDC(h, dc);
    return sz;
}

static void PaintButton(HDC dc, const RECT& r, int glyph, const std::wstring& label,
                        COLORREF bg, COLORREF stroke, COLORREF fg, bool bold, bool hover) {
    COLORREF fill = hover ? Mix(bg, fg, 0.06f) : bg;
    FillRR(dc, r, fill, stroke, S(9));
    int iconSize = S(13);
    int gap = S(4);
    SIZE sz = label.empty() ? SIZE{ 0, 0 } : TextSize(g_main, label, bold ? g_f11b : g_f11);
    int total = (glyph != GL_NONE ? iconSize : 0) + (label.empty() ? 0 : ((glyph != GL_NONE ? gap : 0) + (int)sz.cx));
    int x = (r.left + r.right - total) / 2;
    int cy = (r.top + r.bottom) / 2;
    if (glyph != GL_NONE) {
        RECT ir{ x, cy - iconSize / 2, 0, 0 };
        ir.right = ir.left + iconSize; ir.bottom = ir.top + iconSize;
        Graphics g(dc);
        g.SetSmoothingMode(SmoothingModeAntiAlias);
        DrawGlyph(g, glyph, ir, fg, 1.5f);
        x += iconSize + gap;
    }
    if (!label.empty()) {
        RECT tr{ x, r.top, r.right - S(3), r.bottom };
        Txt(dc, label, bold ? g_f11b : g_f11, fg, tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }
}

// ===========================================================================
// 基础工具
// ===========================================================================
static std::wstring IniPath() {
    wchar_t app[MAX_PATH]{};
    GetEnvironmentVariableW(L"APPDATA", app, MAX_PATH);
    std::wstring p = app;
    p += L"\\LinuoClipboard";
    CreateDirectoryW(p.c_str(), nullptr);
    return p + L"\\settings.ini";
}
static std::wstring ReadSetting(const wchar_t* key, const wchar_t* def) {
    wchar_t b[256]{};
    GetPrivateProfileStringW(L"Settings", key, def, b, 256, IniPath().c_str());
    return b;
}
static void WriteSetting(const wchar_t* key, const std::wstring& val) {
    WritePrivateProfileStringW(L"Settings", key, val.c_str(), IniPath().c_str());
}
static std::wstring GetText(HWND h) {
    int n = GetWindowTextLengthW(h);
    std::wstring s(n + 1, L'\0');
    if (n) GetWindowTextW(h, s.data(), n + 1);
    s.resize(n);
    return s;
}
static uint64_t HashBytes(const void* data, size_t size, uint8_t type) {
    const auto* p = static_cast<const uint8_t*>(data);
    uint64_t h = 1469598103934665603ULL;
    h ^= type; h *= 1099511628211ULL;
    for (size_t i = 0; i < size; i++) { h ^= p[i]; h *= 1099511628211ULL; }
    return h;
}
static uint64_t HashText(const std::wstring& text) {
    auto u = WideToUtf8(text);
    return HashBytes(u.data(), u.size(), 'T');
}
static uint64_t HashImage(const std::vector<BYTE>& png) {
    return HashBytes(png.data(), png.size(), 'I');
}
static std::unique_ptr<Bitmap> BitmapFromHbmp(HBITMAP hb) {
    if (!hb) return nullptr;
    Bitmap tmp(hb, nullptr);
    if (tmp.GetLastStatus() != Ok) return nullptr;
    auto* c = tmp.Clone(0, 0, tmp.GetWidth(), tmp.GetHeight(), PixelFormat32bppARGB);
    return std::unique_ptr<Bitmap>(c);
}
static float ScaleFromDpi(HWND h);   // 前向声明
static int GetDpiOf(HWND h) {
    typedef UINT(WINAPI* Fn)(HWND);
    static Fn fn = (Fn)GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow");
    if (fn && h) { UINT d = fn(h); if (d >= 96) return (int)d; }
    HDC dc = GetDC(nullptr);
    int d = GetDeviceCaps(dc, LOGPIXELSY);
    ReleaseDC(nullptr, dc);
    return d >= 96 ? d : 96;
}
static float ScaleFromDpi(HWND h) {
    int dpi = GetDpiOf(h);
    if (dpi < 96) dpi = 96;          // 拒绝异常低的 DPI 值，避免整套界面被缩小
    if (dpi > 480) dpi = 480;
    return (float)dpi / 96.0f;
}
static void ApplyRegion(HWND h) {
    RECT rc{};
    GetClientRect(h, &rc);
    if (rc.right <= 0 || rc.bottom <= 0) return;
    int r = S(16);
    HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, r, r);
    SetWindowRgn(h, rgn, TRUE);
}

static std::wstring HumanTime(const std::wstring& created) {
    int y = 0, m = 0, d = 0, hh = 0, mm = 0;
    if (swscanf(created.c_str(), L"%d-%d-%d %d:%d", &y, &m, &d, &hh, &mm) != 5)
        return created;
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t b[48];
    if (y == st.wYear && m == (int)st.wMonth && d == (int)st.wDay) {
        swprintf(b, 48, L"今天 %02d:%02d", hh, mm);
        return b;
    }
    FILETIME ft{};
    SystemTimeToFileTime(&st, &ft);
    ULARGE_INTEGER ui;
    ui.LowPart = ft.dwLowDateTime; ui.HighPart = ft.dwHighDateTime;
    ui.QuadPart -= 864000000000ULL;
    ft.dwLowDateTime = ui.LowPart; ft.dwHighDateTime = ui.HighPart;
    SYSTEMTIME yst{};
    FileTimeToSystemTime(&ft, &yst);
    if (y == (int)yst.wYear && m == (int)yst.wMonth && d == (int)yst.wDay) {
        swprintf(b, 48, L"昨天 %02d:%02d", hh, mm);
        return b;
    }
    swprintf(b, 48, L"%02d-%02d %02d:%02d", m, d, hh, mm);
    return b;
}

static COLORREF KindColor(const std::wstring& k) {
    bool dark = (g_theme == 1);
    if (k == L"screenshot") return dark ? RGB(96,152,255) : RGB(58,113,246);
    if (k == L"image")      return dark ? RGB(158,132,255) : RGB(124,92,240);
    if (k == L"url")        return dark ? RGB(240,164,88)  : RGB(219,136,48);
    if (k == L"command")    return dark ? RGB(78,199,160)  : RGB(42,163,124);
    if (k == L"code")       return dark ? RGB(188,132,240) : RGB(150,88,206);
    return dark ? RGB(146,160,182) : RGB(103,117,138);
}
static int KindGlyph(const std::wstring& k) {
    if (k == L"screenshot") return GL_CAMERA;
    if (k == L"image")      return GL_PHOTO;
    if (k == L"url")        return GL_GLOBE;
    if (k == L"command")    return GL_TERM;
    if (k == L"code")       return GL_CODE;
    if (k == L"file")       return GL_FILE;
    return GL_TEXT;
}

// ===========================================================================
// 剪贴板写入
// ===========================================================================
static bool SetClipboardText(const std::wstring& text) {
    // 先准备好 Unicode 数据，避免占用剪贴板期间再分配内存。
    SIZE_T n = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, n);
    if (!h) return false;
    void* p = GlobalLock(h);
    if (!p) { GlobalFree(h); return false; }
    memcpy(p, text.c_str(), n);
    GlobalUnlock(h);

    // 某些剪贴板管理器会短暂占用剪贴板，快速重试后再写入。
    bool opened = false;
    for (int i = 0; i < 5; ++i) {
        if (OpenClipboard(nullptr)) { opened = true; break; }
        Sleep(10);
    }
    if (!opened) { GlobalFree(h); return false; }

    EmptyClipboard();
    bool ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
    if (!ok) GlobalFree(h);
    CloseClipboard();
    g_lastClipboardSeq = GetClipboardSequenceNumber();
    return ok;
}


static void ShowFolderTreeMessage(const std::wstring& message, bool error = false) {
    MessageBoxW(nullptr, message.c_str(), L"WINDOWS助手 - 文件夹结构导出",
                MB_OK | (error ? MB_ICONERROR : MB_ICONINFORMATION) | MB_TOPMOST);
}

struct FolderTreeEntry {
    std::filesystem::path path;
    std::wstring name;
    bool isDirectory = false;
    bool isReparsePoint = false;
};

static bool IsSameWindowsPath(const std::filesystem::path& a, const std::filesystem::path& b) {
    std::wstring wa = a.lexically_normal().wstring();
    std::wstring wb = b.lexically_normal().wstring();
    return CompareStringOrdinal(wa.c_str(), -1, wb.c_str(), -1, TRUE) == CSTR_EQUAL;
}

static void AppendFolderTreeLevel(const std::filesystem::path& current,
                                  const std::filesystem::path& outputPath,
                                  const std::wstring& prefix,
                                  std::vector<std::wstring>& lines) {
    std::vector<FolderTreeEntry> entries;
    std::error_code ec;
    std::filesystem::directory_iterator it(current, ec), end;
    if (ec) {
        lines.push_back(prefix + L"└── [无法读取此目录]");
        return;
    }

    bool readFailed = false;
    while (it != end) {
        const auto itemPath = it->path();
        if (!IsSameWindowsPath(itemPath, outputPath)) {
            FolderTreeEntry entry;
            entry.path = itemPath;
            entry.name = itemPath.filename().wstring();
            DWORD attributes = GetFileAttributesW(itemPath.c_str());
            if (attributes != INVALID_FILE_ATTRIBUTES) {
                entry.isDirectory = (attributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
                entry.isReparsePoint = (attributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
            }
            entries.push_back(std::move(entry));
        }
        ec.clear();
        it.increment(ec);
        if (ec) { readFailed = true; break; }
    }

    std::sort(entries.begin(), entries.end(), [](const FolderTreeEntry& a, const FolderTreeEntry& b) {
        if (a.isDirectory != b.isDirectory) return a.isDirectory > b.isDirectory;
        int cmp = CompareStringOrdinal(a.name.c_str(), -1, b.name.c_str(), -1, TRUE);
        if (cmp == CSTR_LESS_THAN) return true;
        if (cmp == CSTR_GREATER_THAN) return false;
        return a.name < b.name;
    });

    for (size_t i = 0; i < entries.size(); ++i) {
        const auto& entry = entries[i];
        bool isLast = (i + 1 == entries.size()) && !readFailed;
        const std::wstring branch = isLast ? L"└── " : L"├── ";
        std::wstring displayName = entry.name;
        if (entry.isDirectory) displayName += L"/";
        lines.push_back(prefix + branch + displayName);

        // 不跟进联接/符号链接，避免目录循环；仍然在树中显示其名称。
        if (entry.isDirectory && !entry.isReparsePoint) {
            const std::wstring nextPrefix = prefix + (isLast ? L"    " : L"│   ");
            AppendFolderTreeLevel(entry.path, outputPath, nextPrefix, lines);
        }
    }
    if (readFailed) lines.push_back(prefix + L"└── [无法读取此目录]");
}

static bool ExportFolderTree(const std::wstring& inputPath) {
    try {
        std::filesystem::path root(inputPath);
        std::error_code ec;
        root = std::filesystem::absolute(root, ec).lexically_normal();
        if (ec || !std::filesystem::is_directory(root, ec) || ec) {
            ShowFolderTreeMessage(L"导出失败：所选对象不是可读取的文件夹。", true);
            return false;
        }

        std::filesystem::path displayRoot = root;
        if (displayRoot.filename().empty()) displayRoot = displayRoot.parent_path();
        std::wstring rootName = displayRoot.filename().wstring();
        if (rootName.empty()) rootName = displayRoot.wstring();
        std::vector<std::wstring> lines;
        lines.push_back(rootName + L"/");
        const std::filesystem::path outputPath = root / L"文件夹结构.txt";
        AppendFolderTreeLevel(root, outputPath, L"", lines);

        std::wstring content;
        for (size_t i = 0; i < lines.size(); ++i) {
            if (i) content += L"\r\n";
            content += lines[i];
        }

        const std::string utf8 = WideToUtf8(content);
        std::ofstream output(outputPath, std::ios::binary | std::ios::trunc);
        if (!output) {
            ShowFolderTreeMessage(L"导出失败：无法在所选文件夹中创建“文件夹结构.txt”。", true);
            return false;
        }
        const unsigned char bom[] = { 0xEF, 0xBB, 0xBF };
        output.write(reinterpret_cast<const char*>(bom), sizeof(bom));
        output.write(utf8.data(), static_cast<std::streamsize>(utf8.size()));
        output.close();
        if (!output) {
            ShowFolderTreeMessage(L"导出失败：写入“文件夹结构.txt”时发生错误。", true);
            return false;
        }

        const bool copied = SetClipboardText(content);
        std::wstring message = copied ? L"文件夹结构已保存，并已复制到剪贴板。" : L"文件夹结构已保存，但复制剪贴板失败。";
        message += L"\r\n\r\n保存位置：\r\n" + outputPath.wstring();
        ShowFolderTreeMessage(message, !copied);
        return copied;
    } catch (const std::exception&) {
        ShowFolderTreeMessage(L"导出失败：处理文件夹结构时发生异常。", true);
        return false;
    }
}
static bool SetClipboardImage(const std::vector<BYTE>& png) {
    auto b = BitmapFromPng(png);
    if (!b) return false;
    HBITMAP hb = nullptr;
    b->GetHBITMAP(Color(255, 255, 255, 255), &hb);
    if (!hb) return false;
    BITMAP bm{};
    GetObjectW(hb, sizeof(bm), &bm);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = bm.bmHeight;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    bi.bmiHeader.biSizeImage = bm.bmWidth * bm.bmHeight * 4;
    std::vector<BYTE> pixels(bi.bmiHeader.biSizeImage);
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, hb, 0, bm.bmHeight, pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    HGLOBAL dib = nullptr;
    if (lines > 0) {
        dib = GlobalAlloc(GMEM_MOVEABLE, sizeof(BITMAPINFOHEADER) + pixels.size());
        if (dib) {
            BYTE* dst = (BYTE*)GlobalLock(dib);
            memcpy(dst, &bi.bmiHeader, sizeof(BITMAPINFOHEADER));
            memcpy(dst + sizeof(BITMAPINFOHEADER), pixels.data(), pixels.size());
            GlobalUnlock(dib);
        }
    }
    if (!OpenClipboard(g_main)) {
        DeleteObject(hb); if (dib) GlobalFree(dib); return false;
    }
    EmptyClipboard();
    bool dibOk = dib && SetClipboardData(CF_DIB, dib) != nullptr;
    if (!dibOk && dib) GlobalFree(dib);
    bool bmpOk = SetClipboardData(CF_BITMAP, hb) != nullptr;
    if (!bmpOk) DeleteObject(hb);
    CloseClipboard();
    g_lastClipboardSeq = GetClipboardSequenceNumber();
    return bmpOk || dibOk;
}
static HBITMAP ReadDibClipboard() {
    HANDLE h = GetClipboardData(CF_DIBV5);
    if (!h) h = GetClipboardData(CF_DIB);
    if (!h) return nullptr;
    BYTE* p = (BYTE*)GlobalLock(h);
    if (!p) return nullptr;
    BITMAPINFOHEADER* bih = (BITMAPINFOHEADER*)p;
    BYTE* bits = p + bih->biSize;
    if (bih->biCompression == BI_BITFIELDS && bih->biSize == sizeof(BITMAPINFOHEADER)) bits += 12;
    HDC dc = GetDC(nullptr);
    HBITMAP hb = CreateDIBitmap(dc, bih, CBM_INIT, bits, (BITMAPINFO*)bih, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    GlobalUnlock(h);
    return hb;
}

// ===========================================================================
// 布局
// ===========================================================================
struct Geo {
    int W = 0, H = 0;
    RECT mark{}, title{}, sub{};
    RECT head[4]{};
    RECT search{};
    RECT tabs[8]{};
    RECT meta{};
    RECT list{};
    RECT bar{};
    RECT bAll{}, bExport{}, bDelete{}, bPrimary{}, bEdit{};
    RECT bFavMany{}, bUnfavMany{};
    RECT back{}, card{}, editor{};
    RECT bCopy{}, bSave{}, bFav{}, bDel{};
};
static Geo g_geo;

static bool PtIn(const RECT& r, POINT p) {
    return p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom;
}

static void ComputeGeo() {
    if (!g_main) return;
    RECT rc{};
    GetClientRect(g_main, &rc);
    int W = rc.right, H = rc.bottom;
    g_geo.W = W; g_geo.H = H;
    int pad = S(14);
    auto R = [](int l, int t, int r, int b) { RECT q{ l, t, r, b }; return q; };

    g_geo.mark  = R(pad, S(13), pad + S(28), S(13) + S(28));
    g_geo.title = R(pad + S(36), S(10), pad + S(36) + S(210), S(10) + S(18));
    g_geo.sub   = R(pad + S(37), S(29), pad + S(37) + S(220), S(29) + S(14));

    int bx = W - pad - S(26);
    for (int i = 3; i >= 0; i--) {
        g_geo.head[i] = R(bx, S(15), bx + S(26), S(15) + S(26));
        bx -= S(32);
    }

    int y = S(56);
    g_geo.search = R(pad, y + S(6), W - pad, y + S(6) + S(30));
    int tabsTop = g_searchVisible ? y + S(6) + S(30) + S(6) : y + S(4);
    int tw = (W - 2 * pad) / 8;
    for (int i = 0; i < 8; i++)
        g_geo.tabs[i] = R(pad + i * tw, tabsTop, pad + i * tw + tw, tabsTop + S(40));

    // 信息行加高，用来容纳右侧的“全选 / 保存 / 删除”按钮。
    g_geo.meta = R(pad, tabsTop + S(42), W - pad, tabsTop + S(42) + S(28));

    const bool multiSelecting = (g_page == 0 && !g_checked.empty());
    int barH = S(46);
    g_geo.bar = R(0, H - barH, W, H);
    int by = H - barH + S(8), bh2 = by + S(30);

    // 全选、保存、删除移到“全部 N 条”信息行的右侧，从右往左排列。
    const int bGap = S(6), bAllW = S(58), bExpW = S(58), bDelW = S(72);
    const int bH = S(26);
    int bMy = g_geo.meta.top + (S(28) - bH) / 2;
    int bX = W - pad - bDelW;
    g_geo.bDelete = R(bX, bMy, bX + bDelW, bMy + bH);
    bX -= bGap + bExpW;
    g_geo.bExport = R(bX, bMy, bX + bExpW, bMy + bH);
    bX -= bGap + bAllW;
    g_geo.bAll = R(bX, bMy, bX + bAllW, bMy + bH);

    if (multiSelecting) {
        // 底栏只剩一行：收藏、取消收藏、编辑、复制。
        g_geo.bFavMany = R(pad, by, pad + S(90), bh2);
        g_geo.bUnfavMany = R(pad + S(96), by, pad + S(188), bh2);
        g_geo.bEdit = R(pad + S(194), by, pad + S(256), bh2);
        g_geo.bPrimary = R(W - pad - S(92), by, W - pad, bh2);
    } else {
        g_geo.bPrimary = R(W - pad - S(84), by, W - pad, bh2);
        g_geo.bEdit = R(g_geo.bPrimary.left - S(62), by, g_geo.bPrimary.left - S(8), bh2);
        g_geo.bFavMany = RECT{};
        g_geo.bUnfavMany = RECT{};
    }

    int listTop = g_geo.meta.bottom + S(6);
    g_geo.list = R(S(10), listTop, W - S(10), std::max(listTop, H - barH - S(6)));

    g_geo.back = R(pad, S(60), pad + S(64), S(60) + S(26));
    g_geo.card = R(pad, S(94), W - pad, std::max(S(94), H - S(46) - S(10)));
    g_geo.editor = R(g_geo.card.left + S(10), g_geo.card.top + S(10),
                     g_geo.card.right - S(10), g_geo.card.bottom - S(10));
    int detailY = H - S(46) + S(8), detailBottom = detailY + S(30);
    g_geo.bDel  = R(pad, detailY, pad + S(62), detailBottom);
    g_geo.bCopy = R(W - pad - S(78), detailY, W - pad, detailBottom);
    g_geo.bSave = R(g_geo.bCopy.left - S(62), detailY, g_geo.bCopy.left - S(8), detailBottom);
    g_geo.bFav  = R(g_geo.bSave.left - S(62), detailY, g_geo.bSave.left - S(8), detailBottom);
}

static void SyncChildren() {
    if (g_search) {
        MoveWindow(g_search, g_geo.search.left + S(30), g_geo.search.top + S(6),
                   g_geo.search.right - g_geo.search.left - S(36), S(18), TRUE);
        ShowWindow(g_search, (g_searchVisible && g_page == 0) ? SW_SHOW : SW_HIDE);
    }
    if (g_text) {
        MoveWindow(g_text, g_geo.editor.left, g_geo.editor.top, g_geo.editor.right - g_geo.editor.left,
                   g_geo.editor.bottom - g_geo.editor.top, TRUE);
        ShowWindow(g_text, g_page == 1 ? SW_SHOW : SW_HIDE);
    }
}

static void LayoutUi() {
    ComputeGeo();
    SyncChildren();
}

// ===========================================================================
// 数据与列表
// ===========================================================================
static const wchar_t* TabKind(int i) {
    switch (i) {
    case 0: return L"all";
    case 1: return L"screenshot";
    case 2: return L"image";
    case 3: return L"text";
    case 4: return L"url";
    case 5: return L"command";
    case 6: return L"code";
    default: return L"file";
    }
}
static const wchar_t* TabName(int i) {
    switch (i) {
    case 0: return L"全部";
    case 1: return L"截图";
    case 2: return L"图片";
    case 3: return L"文本";
    case 4: return L"网址";
    case 5: return L"命令";
    case 6: return L"代码";
    default: return L"文件";
    }
}
static int TabGlyph(int i) {
    switch (i) {
    case 0: return GL_ALL;
    case 1: return GL_CAMERA;
    case 2: return GL_PHOTO;
    case 3: return GL_TEXT;
    case 4: return GL_GLOBE;
    case 5: return GL_TERM;
    case 6: return GL_CODE;
    default: return GL_FILE;
    }
}

static void RefreshList() {
    g_current = 0;
    if(g_imagePreview)ShowWindow(g_imagePreview,SW_HIDE);
    g_checked.clear();
    g_scroll = 0;
    g_thumbs.clear();
    std::wstring q = g_searchVisible ? GetText(g_search) : L"";
    g_records = g_store.List(TabKind(g_tab), q);
    // “全部”按类型分组：图片（截图/图片）→普通文件→文本、网址、命令、代码；组内保持数据库原顺序。
    if(g_tab==0){
        auto rank=[](const Record& r){
            if(IsImageRecordKind(r.kind))return 0;
            if(r.kind==L"file")return 1;
            return 2;
        };
        std::stable_sort(g_records.begin(),g_records.end(),[&](const Record& a,const Record& b){return rank(a)<rank(b);});
    }
    g_rowH.clear();
    int imgH = S(62), txtH = S(56);
    g_contentH = 0;
    for (auto& r : g_records) {
        int hh = IsImageRecordKind(r.kind) ? imgH : txtH;
        g_rowH.push_back(hh);
        g_contentH += hh;
    }
    if (g_main) InvalidateRect(g_main, nullptr, FALSE);
}

static void SetTab(int t) {
    if (t < 0 || t > 7) return;
    g_tab = t;
    g_page = 0;
    if (g_text) ShowWindow(g_text, SW_HIDE);
    RefreshList();
    LayoutUi();
    InvalidateRect(g_main, nullptr, FALSE);
}

static Record* CurrentRecord() {
    for (auto& r : g_records) if (r.id == g_current) return &r;
    return nullptr;
}

static int RowIndexAt(POINT p) {
    if (!PtIn(g_geo.list, p)) return -1;
    int y = (int)p.y - g_geo.list.top + g_scroll;
    int acc = 0;
    for (size_t i = 0; i < g_rowH.size(); i++) {
        if (y >= acc && y < acc + g_rowH[i]) return (int)i;
        acc += g_rowH[i];
    }
    return -1;
}
static RECT RowRect(int i) {
    int y = g_geo.list.top - g_scroll;
    for (int k = 0; k < i; k++) y += g_rowH[k];
    RECT r{ g_geo.list.left + S(1), y, g_geo.list.right - S(1), y + g_rowH[i] };
    return r;
}
static RECT RowCardRect(int i) {
    RECT r = RowRect(i);
    InflateRect(&r, -S(3), -S(2));
    return r;
}
static RECT RowCheckRect(const RECT& card) {
    int s = S(18);
    RECT r{ card.right - S(12) - s, (card.top + card.bottom) / 2 - s / 2, 0, 0 };
    r.right = r.left + s; r.bottom = r.top + s;
    return r;
}

static std::shared_ptr<Bitmap> ThumbFor(const Record& r) {
    auto it = g_thumbs.find(r.id);
    if (it != g_thumbs.end()) return it->second;
    std::shared_ptr<Bitmap> b;
    auto img = BitmapFromPng(r.image);
    if (img) {
        int side = S(38);
        UINT iw = img->GetWidth(), ih = img->GetHeight();
        float sc = std::min((float)side / std::max(1u, iw), (float)side / std::max(1u, ih));
        int w = std::max(1, (int)(iw * sc)), h = std::max(1, (int)(ih * sc));
        Bitmap* thumbBitmap = new Bitmap(w, h, PixelFormat32bppPARGB);
        if (thumbBitmap && thumbBitmap->GetLastStatus() == Ok) {
            Graphics g(thumbBitmap);
            g.SetSmoothingMode(SmoothingModeAntiAlias);
            g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            g.DrawImage(img.get(), 0, 0, w, h);
            b.reset(thumbBitmap);
        } else delete thumbBitmap;
    }
    if (g_thumbs.size() > 60) g_thumbs.clear();
    g_thumbs[r.id] = b;
    return b;
}

// ===========================================================================
// 悬停
// ===========================================================================
enum {
    HP_NONE = 0, HP_HEAD, HP_TAB, HP_ROW, HP_CHECK, HP_BALL, HP_BEXPORT, HP_BDELETE,
    HP_BPRIMARY, HP_BEDIT, HP_BFAVMANY, HP_BUNFAVMANY, HP_SCROLL, HP_BACK, HP_BCOPY, HP_BSAVE, HP_BFAV, HP_BDEL
};
struct Hover {
    int part = HP_NONE; int index = -1;
    bool operator!=(const Hover& o) const { return part != o.part || index != o.index; }
};
static Hover g_hover;
static std::wstring g_tipText;
static RECT g_tipAnchor{};
static bool g_trackingLeave = false;
static bool g_dragScroll = false;
static int g_dragScrollOffset = 0;

// ===========================================================================
// 绘制
// ===========================================================================
static void PaintEmpty(HDC dc, const RECT& box, int glyph, const wchar_t* title, const wchar_t* sub) {
    int gy = box.top + (box.bottom - box.top) / 2 - S(44);
    RECT ir{ (box.left + box.right) / 2 - S(20), gy, 0, 0 };
    ir.right = ir.left + S(40); ir.bottom = ir.top + S(40);
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    DrawGlyph(g, glyph, ir, Mix(g_pal.bgBot, g_pal.sub, 0.62f), 1.6f);
    RECT tr{ box.left, ir.bottom + S(14), box.right, 0 };
    tr.bottom = tr.top + S(20);
    Txt(dc, title, g_f13b, g_pal.sub, tr, DT_CENTER | DT_SINGLELINE);
    RECT sr{ box.left, tr.bottom + S(4), box.right, 0 };
    sr.bottom = sr.top + S(18);
    Txt(dc, sub, g_f11, Mix(g_pal.bgBot, g_pal.sub, 0.55f), sr, DT_CENTER | DT_SINGLELINE);
}

static void PaintRow(Graphics& g, HDC dc, int idx) {
    Record& r = g_records[idx];
    RECT card = RowCardRect(idx);
    if (card.bottom <= g_geo.list.top || card.top >= g_geo.list.bottom) return;

    bool checked = g_checked.count(r.id) != 0;
    bool active = (g_current == r.id);
    bool hover = (g_hover.part == HP_ROW || g_hover.part == HP_CHECK) && g_hover.index == idx;
    COLORREF fill = g_pal.card, edge = g_pal.line;
    if (active) { fill = g_pal.accentSoft; edge = Mix(g_pal.accentSoft, g_pal.accent, 0.35f); }
    else if (hover) { fill = g_pal.hover; edge = Mix(g_pal.hover, g_pal.accent, 0.18f); }

    FillRR(dc, card, fill, edge, S(10));

    COLORREF kc = KindColor(r.kind);
    int left = card.left + S(11);
    bool isImg = IsImageRecordKind(r.kind) && !r.image.empty();
    if (isImg) {
        RECT box{ left, (card.top + card.bottom - S(38)) / 2, 0, 0 };
        box.right = box.left + S(38); box.bottom = box.top + S(38);
        FillRR(dc, box, g_pal.soft, g_pal.line, S(8));
        auto bmp = ThumbFor(r);
        if (bmp) {
            Graphics gg(dc);
            gg.SetInterpolationMode(InterpolationModeHighQualityBicubic);
            GraphicsPath clip;
            RRPath(clip, RectF((REAL)box.left, (REAL)box.top, (REAL)(box.right - box.left), (REAL)(box.bottom - box.top)), (REAL)S(8));
            gg.SetClip(&clip, CombineModeIntersect);
            int w = bmp->GetWidth(), hh = bmp->GetHeight();
            gg.DrawImage(bmp.get(), RectF((REAL)(box.left + (box.right - box.left - w) / 2),
                                          (REAL)(box.top + (box.bottom - box.top - hh) / 2), (REAL)w, (REAL)hh));
            gg.ResetClip();
        }
        left = box.right + S(11);
    } else {
        RECT box{ left, (card.top + card.bottom - S(30)) / 2, 0, 0 };
        box.right = box.left + S(30); box.bottom = box.top + S(30);
        FillRR(dc, box, Mix(g_pal.card, kc, 0.10f), Mix(g_pal.card, kc, 0.22f), S(8));
        RECT ir{ box.left + S(8), box.top + S(8), 0, 0 };
        ir.right = ir.left + S(14); ir.bottom = ir.top + S(14);
        DrawGlyph(g, KindGlyph(r.kind), ir, kc, 1.5f);
        left = box.right + S(10);
    }

    int rightLimit = card.right - S(14) - ((hover || checked) ? S(30) : 0);
    std::wstring line = IsTextLikeKind(r.kind) ? r.content : (r.content.empty() ? KindLabel(r.kind) : r.content);
    if (IsTextLikeKind(r.kind)) {
        std::replace(line.begin(), line.end(), L'\n', L' ');
        std::replace(line.begin(), line.end(), L'\r', L' ');
    }
    if (line.empty()) line = L"（空内容）";
    if (r.favorite) line = L"★  " + line;

    RECT tr{ left, card.top + S(8), rightLimit, 0 };
    tr.bottom = tr.top + S(18);
    Txt(dc, line, g_f12, g_pal.text, tr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    std::wstring metaStr = HumanTime(r.created);
    metaStr += L"   ·   ";
    metaStr += KindLabel(r.kind);
    if (IsTextLikeKind(r.kind)) {
        wchar_t buf[40];
        swprintf(buf, 40, L"   ·   %d 字", (int)r.content.size());
        metaStr += buf;
    }
    RECT mr{ left, card.top + S(28), rightLimit, 0 };
    mr.bottom = mr.top + S(15);
    Txt(dc, metaStr, g_f10, g_pal.sub, mr, DT_LEFT | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

    if (hover || checked) {
        RECT box = RowCheckRect(card);
        if (checked) {
            FillRR(dc, box, g_pal.accent, g_pal.accent, S(9));
            RECT ir{ box.left + S(3), box.top + S(3), 0, 0 };
            ir.right = ir.left + S(12); ir.bottom = ir.top + S(12);
            DrawGlyph(g, GL_CHECK, ir, RGB(255, 255, 255), 1.6f);
        } else {
            FillRR(dc, box, g_pal.card, Mix(g_pal.line, g_pal.sub, 0.35f), S(9));
        }
    }
}

static int ScrollThumbHeight(int viewH) {
    if (g_contentH <= 0) return viewH;
    return std::max(S(24), (int)((float)viewH * viewH / (float)g_contentH));
}

static void PaintList(HDC dc) {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    if (g_records.empty()) {
        PaintEmpty(dc, g_geo.list, TabGlyph(g_tab), L"还没有任何记录",
                   g_tab == 0 ? L"复制内容或按 F9 截图后会自动收进这里" : L"切换到「全部」查看其它分类");
        return;
    }

    GraphicsState st = g.Save();
    RectF clip((REAL)g_geo.list.left, (REAL)g_geo.list.top,
               (REAL)(g_geo.list.right - g_geo.list.left), (REAL)(g_geo.list.bottom - g_geo.list.top));
    g.SetClip(clip, CombineModeIntersect);
    for (size_t i = 0; i < g_records.size(); i++) {
        RECT rr = RowRect((int)i);
        if (rr.bottom < g_geo.list.top - S(12)) continue;
        if (rr.top > g_geo.list.bottom + S(12)) break;
        PaintRow(g, dc, (int)i);
    }
    g.Restore(st);

    int viewH = g_geo.list.bottom - g_geo.list.top;
    if (g_contentH > viewH + 2) {
        RECT track{ g_geo.list.right - S(6), g_geo.list.top + S(2), 0, 0 };
        track.right = track.left + S(4);
        track.bottom = g_geo.list.bottom - S(2);
        FillRR(dc, track, Mix(g_pal.bgBot, g_pal.line, 0.45f), CLR_INVALID, S(2));
        int thumbH = ScrollThumbHeight(viewH);
        int span = std::max(1, (int)((track.bottom - track.top) - thumbH));
        int maxScroll = std::max(1, g_contentH - viewH);
        int thumbY = track.top + (int)((float)span * g_scroll / (float)maxScroll);
        RECT thumb{ track.left, thumbY, track.right, thumbY + thumbH };
        FillRR(dc, thumb, g_hover.part == HP_SCROLL ? g_pal.accent : Mix(g_pal.sub, g_pal.line, 0.5f), CLR_INVALID, S(2));
    }
}

static void PaintPanel(HDC dc) {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);

    LinearGradientBrush bgg(Rect(0, 0, g_geo.W, g_geo.H),
                            Color(255, GetRValue(g_pal.bgTop), GetGValue(g_pal.bgTop), GetBValue(g_pal.bgTop)),
                            Color(255, GetRValue(g_pal.bgBot), GetGValue(g_pal.bgBot), GetBValue(g_pal.bgBot)),
                            LinearGradientModeVertical);
    g.FillRectangle(&bgg, 0, 0, g_geo.W, g_geo.H);

    FillRRGradient(dc, g_geo.mark, RGB(92, 146, 255), RGB(45, 94, 224), S(9));
    RECT mir{ g_geo.mark.left + S(7), g_geo.mark.top + S(6), 0, 0 };
    mir.right = mir.left + S(14); mir.bottom = mir.top + S(16);
    DrawGlyph(g, GL_CLIP, mir, RGB(255, 255, 255), 1.5f);

    Txt(dc, L"WINDOWS助手", g_f13b, g_pal.text, g_geo.title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, L"剪贴板 · 截图 · 快速管理", g_f10, g_pal.sub, g_geo.sub, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    int headGlyph[4] = { GL_CAMERA, GL_PIN, GL_GEAR, GL_CLOSE };
    for (int i = 0; i < 4; i++) {
        RECT r = g_geo.head[i];
        bool hover = g_hover.part == HP_HEAD && g_hover.index == i;
        bool on = (i == 1 && g_topmost);
        if (hover) FillRR(dc, r, g_pal.hover, CLR_INVALID, S(8));
        COLORREF c = on ? g_pal.accent : (hover ? g_pal.text : g_pal.sub);
        RECT ir{ r.left + S(6), r.top + S(6), 0, 0 };
        ir.right = ir.left + S(14); ir.bottom = ir.top + S(14);
        DrawGlyph(g, headGlyph[i], ir, c, 1.5f);
    }

    {
        SolidBrush lb(Color(255, GetRValue(g_pal.line), GetGValue(g_pal.line), GetBValue(g_pal.line)));
        g.FillRectangle(&lb, (REAL)S(14), (REAL)S(55), (REAL)(g_geo.W - S(28)), 1.0f);
    }

    if (g_page == 1) {
        Record* cur = CurrentRecord();
        bool hoverBack = g_hover.part == HP_BACK;
        if (hoverBack) FillRR(dc, g_geo.back, g_pal.hover, CLR_INVALID, S(8));
        RECT bir{ g_geo.back.left + S(6), g_geo.back.top + S(5), 0, 0 };
        bir.right = bir.left + S(14); bir.bottom = bir.top + S(16);
        DrawGlyph(g, GL_BACK, bir, hoverBack ? g_pal.text : g_pal.sub, 1.5f);
        RECT btr = g_geo.back;
        btr.left += S(24);
        Txt(dc, L"返回", g_f11, hoverBack ? g_pal.text : g_pal.sub, btr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        RECT tr{ g_geo.back.right + S(6), g_geo.back.top, g_geo.W - S(120), g_geo.back.bottom };
        Txt(dc, L"文本详情", g_f13b, g_pal.text, tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

        if (cur) {
            COLORREF kc = KindColor(cur->kind);
            std::wstring label = KindLabel(cur->kind);
            SIZE sz = TextSize(g_main, label, g_f10);
            RECT chip{ g_geo.W - S(14) - (int)sz.cx - S(16), g_geo.back.top + S(4), 0, 0 };
            chip.right = g_geo.W - S(14); chip.bottom = g_geo.back.bottom - S(4);
            FillRR(dc, chip, Mix(g_pal.bgBot, kc, 0.12f), Mix(g_pal.bgBot, kc, 0.25f), S(8));
            RECT ctr{ chip.left + S(8), chip.top, chip.right - S(8), chip.bottom };
            Txt(dc, label, g_f10, kc, ctr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }

        FillRR(dc, g_geo.card, g_pal.card, g_pal.line, S(12));
        PaintButton(dc, g_geo.bDel, GL_TRASH, L"删除", g_pal.soft, g_pal.line, g_pal.danger, false,
                    g_hover.part == HP_BDEL);
        PaintButton(dc, g_geo.bCopy, GL_COPY, L"复制", g_pal.accent, g_pal.accent, RGB(255, 255, 255), true,
                    g_hover.part == HP_BCOPY);
        PaintButton(dc, g_geo.bSave, GL_DOWNLOAD, L"保存", g_pal.soft, g_pal.line, g_pal.text, false,
                    g_hover.part == HP_BSAVE);
        PaintButton(dc, g_geo.bFav, GL_STAR, (cur && cur->favorite) ? L"已收藏" : L"收藏",
                    (cur && cur->favorite) ? RGB(255, 246, 226) : g_pal.soft, g_pal.line,
                    (cur && cur->favorite) ? RGB(170, 116, 22) : g_pal.text, false,
                    g_hover.part == HP_BFAV);
    } else {
        if (g_searchVisible) {
            FillRR(dc, g_geo.search, g_pal.card, g_pal.line, S(9));
            RECT ir{ g_geo.search.left + S(10), g_geo.search.top + S(8), 0, 0 };
            ir.right = ir.left + S(13); ir.bottom = ir.top + S(13);
            DrawGlyph(g, GL_SEARCH, ir, g_pal.sub, 1.5f);
        }

        for (int i = 0; i < 8; i++) {
            RECT r = g_geo.tabs[i];
            bool active = (i == g_tab);
            bool hover = g_hover.part == HP_TAB && g_hover.index == i;
            COLORREF kc = (i == 0) ? g_pal.text : KindColor(TabKind(i));
            if (active || hover) {
                RECT pill{ r.left + S(5), r.top + S(3), r.right - S(5), r.bottom - S(3) };
                FillRR(dc, pill, active ? g_pal.accentSoft : g_pal.hover,
                       active ? Mix(g_pal.accentSoft, g_pal.accent, 0.22f) : CLR_INVALID, S(9));
            }
            int gs = S(19);
            RECT ir{ (r.left + r.right - gs) / 2, (r.top + r.bottom - gs) / 2, 0, 0 };
            ir.right = ir.left + gs; ir.bottom = ir.top + gs;
            COLORREF c = active ? (i == 0 ? g_pal.accent : kc) : Mix(g_pal.bgBot, kc, hover ? 0.85f : 0.60f);
            DrawGlyph(g, TabGlyph(i), ir, c, active ? 1.7f : 1.4f);
            if (active) {
                RECT dot{ (r.left + r.right) / 2 - S(8), r.bottom - S(6), 0, 0 };
                dot.right = dot.left + S(16); dot.bottom = dot.top + S(2);
                SolidBrush db(Color(255, GetRValue(c), GetGValue(c), GetBValue(c)));
                g.FillRectangle(&db, (REAL)dot.left, (REAL)dot.top, (REAL)(dot.right - dot.left), (REAL)(dot.bottom - dot.top));
            }
        }

        {
            // 文字只占用按钮左侧的空白，避免与右侧按钮重叠。
            RECT tr = g_geo.meta;
            tr.right = g_geo.bAll.left - S(8);
            if (!g_checked.empty()) {
                std::wstring sel = L"已选 " + std::to_wstring(g_checked.size()) + L" 条 · 可拖动";
                Txt(dc, sel, g_f10, g_pal.accent, tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            } else {
                std::wstring cnt = std::wstring(TabName(g_tab)) + L"    " + std::to_wstring(g_records.size()) + L" 条";
                Txt(dc, cnt, g_f10, g_pal.sub, tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
            }
        }

        PaintList(dc);

        {
            SolidBrush lb(Color(255, GetRValue(g_pal.line), GetGValue(g_pal.line), GetBValue(g_pal.line)));
            g.FillRectangle(&lb, (REAL)S(14), (REAL)g_geo.bar.top, (REAL)(g_geo.W - S(28)), 1.0f);
        }
        bool allChecked = !g_records.empty() && g_checked.size() == g_records.size();
        PaintButton(dc, g_geo.bAll, GL_CHECK, allChecked ? L"取消" : L"全选",
                    g_pal.soft, g_pal.line, g_pal.text, false, g_hover.part == HP_BALL);
        PaintButton(dc, g_geo.bExport, GL_DOWNLOAD, L"保存", g_pal.soft, g_pal.line, g_pal.text, false,
                    g_hover.part == HP_BEXPORT);
        PaintButton(dc, g_geo.bDelete, GL_TRASH,
                    g_checked.empty() ? L"删除" : (L"删除 " + std::to_wstring(g_checked.size())),
                    g_pal.soft, g_pal.line, g_pal.danger, false, g_hover.part == HP_BDELETE);

        bool canEdit = false;
        {
            int64_t target = 0;
            if (g_checked.size() == 1) target = *g_checked.begin();
            else if (g_checked.empty() && g_current) target = g_current;
            Record tmp;
            if (target && g_store.Get(target, tmp) && IsImageRecordKind(tmp.kind)) canEdit = true;
        }
        bool imageTab = (wcscmp(TabKind(g_tab), L"image") == 0 || wcscmp(TabKind(g_tab), L"screenshot") == 0);
        if (!g_checked.empty()) {
            PaintButton(dc, g_geo.bFavMany, GL_STAR, L"收藏",
                        RGB(255, 248, 230), RGB(243, 226, 188), RGB(170, 116, 22), false,
                        g_hover.part == HP_BFAVMANY);
            PaintButton(dc, g_geo.bUnfavMany, GL_CLOSE, L"取消收藏",
                        g_pal.soft, g_pal.line, g_pal.sub, false, g_hover.part == HP_BUNFAVMANY);
            if (canEdit) {
                PaintButton(dc, g_geo.bEdit, GL_PEN, L"编辑", g_pal.soft, g_pal.line, g_pal.text, false,
                            g_hover.part == HP_BEDIT);
            }
            PaintButton(dc, g_geo.bPrimary, GL_COPY, imageTab ? L"复制图片" : L"复制",
                        g_pal.accent, g_pal.accent, RGB(255, 255, 255), true, g_hover.part == HP_BPRIMARY);
        } else {
            if (canEdit) {
                PaintButton(dc, g_geo.bEdit, GL_PEN, L"编辑", g_pal.soft, g_pal.line, g_pal.text, false,
                            g_hover.part == HP_BEDIT);
            }
            PaintButton(dc, g_geo.bPrimary, GL_COPY, imageTab ? L"复制图片" : L"复制",
                        g_pal.accent, g_pal.accent, RGB(255, 255, 255), true, g_hover.part == HP_BPRIMARY);
        }
    }

    if (!g_tipText.empty() && g_page == 0) {
        SIZE sz = TextSize(g_main, g_tipText, g_f10);
        int w = sz.cx + S(16), hh = S(22);
        int x = (g_tipAnchor.left + g_tipAnchor.right) / 2 - w / 2;
        x = std::clamp(x, S(8), std::max(S(8), g_geo.W - w - S(8)));
        int y = g_tipAnchor.bottom + S(5);
        if (y + hh > g_geo.H - S(6)) y = g_tipAnchor.top - hh - S(5);
        RECT tr{ x, y, x + w, y + hh };
        FillRR(dc, tr, g_theme ? RGB(238, 242, 250) : RGB(38, 44, 56), CLR_INVALID, S(7));
        Txt(dc, g_tipText, g_f10, g_theme ? RGB(32, 38, 50) : RGB(255, 255, 255), tr,
            DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }
}

// ===========================================================================
// 悬停判定
// ===========================================================================
static void ComputeHover(POINT p) {
    Hover h;
    g_tipText.clear();
    if (g_page == 1) {
        if (PtIn(g_geo.back, p)) { h.part = HP_BACK; }
        else if (PtIn(g_geo.bCopy, p)) h.part = HP_BCOPY;
        else if (PtIn(g_geo.bSave, p)) h.part = HP_BSAVE;
        else if (PtIn(g_geo.bFav, p)) h.part = HP_BFAV;
        else if (PtIn(g_geo.bDel, p)) h.part = HP_BDEL;
    } else {
        for (int i = 0; i < 4; i++) {
            if (PtIn(g_geo.head[i], p)) {
                h.part = HP_HEAD; h.index = i;
                g_tipAnchor = g_geo.head[i];
                g_tipText = (i == 0 ? L"框选截图" : i == 1 ? (g_topmost ? L"取消置顶" : L"窗口置顶")
                             : i == 2 ? L"设置" : L"隐藏到托盘");
            }
        }
        for (int i = 0; i < 8 && h.part == HP_NONE; i++) {
            if (PtIn(g_geo.tabs[i], p)) {
                h.part = HP_TAB; h.index = i;
                g_tipAnchor = g_geo.tabs[i];
                g_tipText = TabName(i);
            }
        }
        if (h.part == HP_NONE) {
            if (PtIn(g_geo.bAll, p)) h.part = HP_BALL;
            else if (PtIn(g_geo.bExport, p)) h.part = HP_BEXPORT;
            else if (PtIn(g_geo.bDelete, p)) h.part = HP_BDELETE;
            else if (PtIn(g_geo.bFavMany, p)) h.part = HP_BFAVMANY;
            else if (PtIn(g_geo.bUnfavMany, p)) h.part = HP_BUNFAVMANY;
            else if (PtIn(g_geo.bPrimary, p)) h.part = HP_BPRIMARY;
            else if (PtIn(g_geo.bEdit, p)) h.part = HP_BEDIT;
        }
        if (h.part == HP_NONE) {
            int idx = RowIndexAt(p);
            if (idx >= 0) {
                if (PtIn(RowCheckRect(RowCardRect(idx)), p)) { h.part = HP_CHECK; h.index = idx; }
                else { h.part = HP_ROW; h.index = idx; }
            } else if (g_contentH > g_geo.list.bottom - g_geo.list.top &&
                       p.x >= g_geo.list.right - S(8) && PtIn(g_geo.list, p)) {
                h.part = HP_SCROLL;
            }
        }
    }
    if (h != g_hover) {
        g_hover = h;
        InvalidateRect(g_main, nullptr, FALSE);
    }
}

// ===========================================================================
// 文本详情 / 图片浮窗
// ===========================================================================
static void ShowImagePopup();
static void MoveImagePreview(int delta);
static void HandleImagePreviewContextMenu(HWND wnd, POINT screenPoint);
static void EnsureRecordVisibleInList(int64_t id);
static void OpenPreview(Record& r) {
    if(g_imagePreview)ShowWindow(g_imagePreview,SW_HIDE);
    g_page = 1;
    g_current = r.id;
    g_loadingText = true;
    SetWindowTextW(g_text, r.content.c_str());
    g_loadingText = false;
    LayoutUi();
    ShowWindow(g_text, SW_SHOW);
    InvalidateRect(g_main, nullptr, FALSE);
}
static void ClosePreview() {
    g_page = 0;
    g_current = 0;
    LayoutUi();
    InvalidateRect(g_main, nullptr, FALSE);
}

static void PaintPeek(HWND wnd, HDC dc) {
    RECT rc{};
    GetClientRect(wnd, &rc);
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    SolidBrush b(Color(255, 28, 32, 42));
    g.FillRectangle(&b, 0, 0, rc.right, rc.bottom);
    if (g_previewBmp) {
        int iw = g_previewBmp->GetWidth(), ih = g_previewBmp->GetHeight();
        int availW = rc.right - S(12), availH = rc.bottom - S(12);
        float sc = std::min((float)availW / iw, (float)availH / ih);
        sc = std::min(sc, 1.0f);
        int w = std::max(1, (int)(iw * sc)), hh = std::max(1, (int)(ih * sc));
        g.DrawImage(g_previewBmp.get(), (rc.right - w) / 2, (rc.bottom - hh) / 2, w, hh);
    }
}

static void ShowImagePopup() {
    Record r;
    if (!g_current || !g_store.Get(g_current, r) || r.image.empty()) return;
    g_previewBmp = BitmapFromPng(r.image);
    if (!g_previewBmp) return;

    if (!g_imagePreview) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.style = CS_DROPSHADOW;
        wc.lpfnWndProc = [](HWND wnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
            switch (msg) {
            case WM_PAINT: {
                // 预览窗同样走内存缓冲，避免整窗重绘时先闪底色再贴图片。
                PAINTSTRUCT ps;
                HDC dc = BeginPaint(wnd, &ps);
                RECT rc{};
                GetClientRect(wnd, &rc);
                int bw = rc.right > 0 ? rc.right : 1, bh = rc.bottom > 0 ? rc.bottom : 1;
                HDC mem = CreateCompatibleDC(dc);
                HBITMAP bmp = CreateCompatibleBitmap(dc, bw, bh);
                HGDIOBJ old = SelectObject(mem, bmp);
                PaintPeek(wnd, mem);
                BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
                SelectObject(mem, old);
                DeleteObject(bmp);
                DeleteDC(mem);
                EndPaint(wnd, &ps);
                return 0;
            }
            case WM_ERASEBKGND: return 1;
            case WM_MOUSEMOVE: KillTimer(wnd, 1); if (g_previewSeconds > 0) SetTimer(wnd, 1, g_previewSeconds * 1000, nullptr); return 0;
            case WM_MOUSEWHEEL: MoveImagePreview(GET_WHEEL_DELTA_WPARAM(wp)>0?-1:1); return 0;
            case WM_KEYDOWN:
                if(wp==VK_LEFT||wp==VK_UP){MoveImagePreview(-1);return 0;}
                if(wp==VK_RIGHT||wp==VK_DOWN){MoveImagePreview(1);return 0;}
                break;
            case WM_RBUTTONUP: {
                KillTimer(wnd, 1);
                POINT pt{ GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
                ClientToScreen(wnd, &pt);
                HandleImagePreviewContextMenu(wnd, pt);
                if (IsWindowVisible(wnd) && g_previewSeconds > 0) SetTimer(wnd, 1, g_previewSeconds * 1000, nullptr);
                return 0;
            }
            case WM_TIMER: ShowWindow(wnd, SW_HIDE); KillTimer(wnd, 1); return 0;
            case WM_LBUTTONDOWN: ShowWindow(wnd, SW_HIDE); KillTimer(wnd, 1); return 0;
            case WM_SIZE: {
                RECT rc{}; GetClientRect(wnd, &rc);
                HRGN rgn = CreateRoundRectRgn(0, 0, rc.right + 1, rc.bottom + 1, S(12), S(12));
                SetWindowRgn(wnd, rgn, TRUE);
                return 0;
            }
            default: break;
            }
            return DefWindowProcW(wnd, msg, wp, lp);
        };
        wc.hInstance = g_inst;
        wc.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH);
        wc.lpszClassName = PREVIEW_CLASS;
        RegisterClassExW(&wc);
        g_imagePreview = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_TOPMOST, PREVIEW_CLASS, L"预览",
                                         WS_POPUP, 0, 0, 500, 400, g_main, nullptr, g_inst, nullptr);
    }

    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int maxW = (wa.right - wa.left) * 60 / 100, maxH = (wa.bottom - wa.top) * 60 / 100;
    int iw = g_previewBmp->GetWidth(), ih = g_previewBmp->GetHeight();
    float sc = std::min({ (float)maxW / iw, (float)maxH / ih, 1.0f });
    int w = std::max(S(140), (int)(iw * sc)) + S(12);
    int hh = std::max(S(100), (int)(ih * sc)) + S(12);
    RECT mr{};
    GetWindowRect(g_main, &mr);
    int x = (int)mr.left - w - S(10);
    if (x < wa.left) x = (int)mr.left + S(6);
    int y = std::clamp((int)mr.top, (int)wa.top, (int)(wa.bottom - hh));
    KillTimer(g_imagePreview, 1);
    SetWindowPos(g_imagePreview, HWND_TOPMOST, x, y, w, hh, SWP_SHOWWINDOW);
    InvalidateRect(g_imagePreview, nullptr, TRUE);
    if (g_previewSeconds > 0) SetTimer(g_imagePreview, 1, g_previewSeconds * 1000, nullptr);
}

// 当前预览记录切换时，自动滚动列表使选中行进入可视区域，滚动条滑块同步更新。
static void EnsureRecordVisibleInList(int64_t id) {
    if (id <= 0 || g_rowH.empty()) return;
    int index = -1;
    for (int i = 0; i < (int)g_records.size(); ++i) {
        if (g_records[i].id == id) { index = i; break; }
    }
    if (index < 0 || index >= (int)g_rowH.size()) return;
    int rowTop = 0;
    for (int i = 0; i < index; ++i) rowTop += g_rowH[i];
    int rowBottom = rowTop + g_rowH[index];
    int viewH = std::max(1, static_cast<int>(g_geo.list.bottom) - static_cast<int>(g_geo.list.top));
    if (rowTop < g_scroll) g_scroll = rowTop;
    else if (rowBottom > g_scroll + viewH) g_scroll = rowBottom - viewH;
    const int maxScroll = std::max(0, g_contentH - viewH);
    g_scroll = std::clamp(g_scroll, 0, maxScroll);
}

// 在当前列表中只遍历图片记录；滚轮向下/右键方向切换下一张，向上/左键切换上一张。
static void MoveImagePreview(int delta){
    if(delta==0||g_records.empty())return;
    int current=-1;
    for(int i=0;i<(int)g_records.size();++i){if(g_records[i].id==g_current){current=i;break;}}
    const int count=(int)g_records.size();
    const int direction=delta>0?1:-1;
    for(int step=1;step<=count;++step){
        int idx=current<0?(direction>0?step-1:count-step):(current+direction*step+count*2)%count;
        const Record& r=g_records[idx];
        if(IsImageRecordKind(r.kind)&&!r.image.empty()){
            g_current=r.id;g_page=0;
            EnsureRecordVisibleInList(g_current);
            ShowImagePopup();
            if(g_main)InvalidateRect(g_main,nullptr,FALSE);
            return;
        }
    }
}

// ===========================================================================
// 设置窗口
// ===========================================================================
struct CfgState {
    HWND hwnd = nullptr;
    int side = 1, sec = 3, heightPercent = 50, topmost = 1, startup = 0, copyMenu = 0, viewMenu = 0, adminCmdMenu = 0, folderTreeMenu = 0, theme = 0;
    RECT segTheme[2]{}, segSide[2]{}, stepPrev[2]{}, heightOptions[3]{};
    RECT rowTop{}, rowStart{}, rowCopy{}, rowView{}, rowAdminCmd{}, rowFolderTree{};
    RECT tTop{}, tStart{}, tCopy{}, tView{}, tAdminCmd{}, tFolderTree{};
    RECT hk[2]{}, bUn{}, bAll{}, bSave{}, bCancel{}, bShortcut{};
    std::wstring hkVals[2];
    int focusHk = -1;
    int hover = 0;
};
static CfgState* CfgOf(HWND h) { return (CfgState*)GetWindowLongPtrW(h, GWLP_USERDATA); }

static void PaintToggle(HDC dc, RECT r, bool on) {
    int hh = r.bottom - r.top;
    FillRR(dc, r, on ? g_pal.accent : Mix(g_pal.soft, g_pal.line, 0.45f),
           on ? g_pal.accent : g_pal.line, hh / 2);
    int knob = hh - S(6);
    int cx = on ? r.right - S(3) - knob : r.left + S(3);
    RECT k{ cx, r.top + S(3), 0, 0 };
    k.right = k.left + knob; k.bottom = k.top + knob;
    FillRR(dc, k, RGB(255, 255, 255), CLR_INVALID, knob / 2);
}

static void PaintSeg(HDC dc, RECT r, const wchar_t* a, const wchar_t* b, bool first) {
    FillRR(dc, r, g_pal.soft, g_pal.line, (r.bottom - r.top) / 2);
    RECT half = r;
    half.right = (r.left + r.right) / 2;
    RECT h2 = r;
    h2.left = half.right;
    FillRR(dc, first ? half : h2, g_pal.accent, g_pal.accent, (r.bottom - r.top) / 2);
    Txt(dc, a, g_f11, first ? RGB(255, 255, 255) : g_pal.sub, half, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    Txt(dc, b, g_f11, !first ? RGB(255, 255, 255) : g_pal.sub, h2, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
}

static void PaintCfg(HWND h, HDC dc) {
    CfgState* s = CfgOf(h);
    if (!s) return;
    RECT rc{};
    GetClientRect(h, &rc);
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetTextRenderingHint(TextRenderingHintClearTypeGridFit);
    LinearGradientBrush bgg(Rect(0, 0, rc.right, rc.bottom),
                            Color(255, GetRValue(g_pal.bgTop), GetGValue(g_pal.bgTop), GetBValue(g_pal.bgTop)),
                            Color(255, GetRValue(g_pal.bgBot), GetGValue(g_pal.bgBot), GetBValue(g_pal.bgBot)),
                            LinearGradientModeVertical);
    g.FillRectangle(&bgg, 0, 0, rc.right, rc.bottom);

    RECT titleR{ S(18), S(12), rc.right, S(36) };
    Txt(dc, L"设置", g_f15b, g_pal.text, titleR, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT subR{ S(18), S(34), rc.right, S(50) };
    Txt(dc, L"外观、位置与快捷方式", g_f10, g_pal.sub, subR, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    RECT l1{ S(18), S(58), S(150), S(88) };
    Txt(dc, L"主题", g_f11, g_pal.text, l1, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintSeg(dc, RECT{ S(190), S(58), rc.right - S(18), S(88) }, L"浅色", L"深色", s->theme == 0);

    RECT l2{ S(18), S(96), S(150), S(126) };
    Txt(dc, L"停靠位置", g_f11, g_pal.text, l2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintSeg(dc, RECT{ S(190), S(96), rc.right - S(18), S(126) }, L"右下角", L"左下角", s->side == 1);

    RECT l3{ S(18), S(134), S(150), S(164) };
    Txt(dc, L"图片预览时长", g_f11, g_pal.text, l3, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    for (int i = 0; i < 2; i++) {
        RECT b = s->stepPrev[i];
        bool hv = s->hover == 5 + i;
        FillRR(dc, b, hv ? g_pal.hover : g_pal.soft, g_pal.line, S(8));
        int cx = (b.left + b.right) / 2, cy = (b.top + b.bottom) / 2;
        Pen p(Color(255, GetRValue(g_pal.text), GetGValue(g_pal.text), GetBValue(g_pal.text)), 1.6f);
        p.SetLineCap(LineCapRound, LineCapRound, DashCapRound);
        if (i == 0) g.DrawLine(&p, cx - S(5), cy, cx + S(5), cy);
        else {
            g.DrawLine(&p, cx - S(5), cy, cx + S(5), cy);
            g.DrawLine(&p, cx, cy - S(5), cx, cy + S(5));
        }
    }
    RECT v{ S(246), S(134), S(316), S(164) };
    wchar_t val[32];
    swprintf(val, 32, L"%d 秒", s->sec);
    Txt(dc, val, g_f11b, g_pal.text, v, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    RECT heightLabel{ S(18), S(172), S(150), S(202) };
    Txt(dc, L"主界面高度", g_f11, g_pal.text, heightLabel, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    const int heightValues[]={50,60,70};
    for(int i=0;i<3;i++){
        RECT r=s->heightOptions[i];
        const bool active=s->heightPercent==heightValues[i];
        FillRR(dc,r,active?g_pal.accent:g_pal.soft,active?g_pal.accent:g_pal.line,S(7));
        wchar_t label[16];swprintf(label,16,L"%d%%",heightValues[i]);
        Txt(dc,label,g_f11,active?RGB(255,255,255):g_pal.text,r,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    }

    Txt(dc, L"窗口始终置顶", g_f11, g_pal.text, s->rowTop, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintToggle(dc, s->tTop, s->topmost != 0);
    Txt(dc, L"开机自动启动", g_f11, g_pal.text, s->rowStart, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintToggle(dc, s->tStart, s->startup != 0);
    Txt(dc, L"右键菜单：复制文件路径", g_f11, g_pal.text, s->rowCopy, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintToggle(dc, s->tCopy, s->copyMenu != 0);
    Txt(dc, L"右键菜单：显示系统文件+扩展名", g_f11, g_pal.text, s->rowView, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintToggle(dc, s->tView, s->viewMenu != 0);
    Txt(dc, L"右键菜单：管理员运行 CMD", g_f11, g_pal.text, s->rowAdminCmd, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintToggle(dc, s->tAdminCmd, s->adminCmdMenu != 0);
    Txt(dc, L"右键菜单：导出文件夹结构", g_f11, g_pal.text, s->rowFolderTree, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    PaintToggle(dc, s->tFolderTree, s->folderTreeMenu != 0);

    RECT hkLabel{ S(18), S(424), S(180), S(452) };
    Txt(dc, L"区域截图快捷键", g_f11, g_pal.text, hkLabel, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    RECT hkLabel2{ S(18), S(458), S(180), S(486) };
    Txt(dc, L"打开面板快捷键", g_f11, g_pal.text, hkLabel2, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    PaintButton(dc, s->bShortcut, GL_NONE, L"标记工具及记录保存快捷键设置", g_pal.soft, g_pal.line, g_pal.accent, false, s->hover == 16);
    RECT credit{ S(18), S(526), rc.right - S(18), S(545) };
    Txt(dc, L"山东.泰安立诺装饰15662061321", g_f10, g_pal.sub, credit, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    for (int i = 0; i < 2; i++) {
        RECT f = s->hk[i];
        bool focus = (s->focusHk == i);
        FillRR(dc, f, g_pal.card, focus ? g_pal.accent : g_pal.line, S(8));
        std::wstring val = focus && s->hkVals[i].empty() ? L"请按下组合键" : s->hkVals[i];
        RECT tr = f;
        Txt(dc, val, g_f11, focus ? g_pal.accent : g_pal.text, tr, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        RECT hint = f;
        hint.left = f.left - S(160); hint.right = f.left - S(10);
    }

    PaintButton(dc, s->bUn, GL_TRASH, L"全部卸载", g_pal.soft, g_pal.line, g_pal.danger, false, s->hover == 9);
    PaintButton(dc, s->bAll, GL_NONE, L"全部安装", g_pal.soft, g_pal.line, g_pal.accent, false, s->hover == 15);
    PaintButton(dc, s->bSave, GL_NONE, L"保存", g_pal.accent, g_pal.accent, RGB(255, 255, 255), true, s->hover == 10);
    PaintButton(dc, s->bCancel, GL_NONE, L"取消", g_pal.soft, g_pal.line, g_pal.sub, false, s->hover == 11);
}

static void CfgLayout(HWND h) {
    CfgState* s = CfgOf(h);
    if (!s) return;
    RECT rc{};
    GetClientRect(h, &rc);
    int W = rc.right, right = W - S(18);
    s->segTheme[0] = { S(190), S(58), (S(190) + right) / 2, S(88) };
    s->segTheme[1] = { s->segTheme[0].right, S(58), right, S(88) };
    s->segSide[0] = { S(190), S(96), (S(190) + right) / 2, S(126) };
    s->segSide[1] = { s->segSide[0].right, S(96), right, S(126) };
    s->stepPrev[0] = { S(230), S(134), S(258), S(164) };
    s->stepPrev[1] = { S(316), S(134), S(344), S(164) };
    const int heightLeft=S(190),heightRight=right,heightGap=S(4),heightW=(heightRight-heightLeft-2*heightGap)/3;
    for(int i=0;i<3;i++)s->heightOptions[i]={heightLeft+i*(heightW+heightGap),S(172),heightLeft+i*(heightW+heightGap)+heightW,S(202)};
    s->rowTop = { S(18), S(210), right, S(242) };
    s->rowStart = { S(18), S(246), right, S(278) };
    s->rowCopy = { S(18), S(282), right, S(314) };
    s->rowView = { S(18), S(318), right, S(350) };
    s->rowAdminCmd = { S(18), S(354), right, S(386) };
    s->rowFolderTree = { S(18), S(390), right, S(422) };
    s->tTop = { right - S(40), s->rowTop.top + S(4), right, s->rowTop.top + S(24) };
    s->tStart = { right - S(40), s->rowStart.top + S(4), right, s->rowStart.top + S(24) };
    s->tCopy = { right - S(40), s->rowCopy.top + S(4), right, s->rowCopy.top + S(24) };
    s->tView = { right - S(40), s->rowView.top + S(4), right, s->rowView.top + S(24) };
    s->tAdminCmd = { right - S(40), s->rowAdminCmd.top + S(4), right, s->rowAdminCmd.top + S(24) };
    s->tFolderTree = { right - S(40), s->rowFolderTree.top + S(4), right, s->rowFolderTree.top + S(24) };
    s->hk[0] = { S(196), S(424), right, S(452) };
    s->hk[1] = { S(196), S(458), right, S(486) };
    s->bShortcut = { S(18), S(490), right, S(516) };
    int by = rc.bottom - S(44);
    s->bUn = { S(18), by, S(18) + S(84), rc.bottom - S(12) };
    s->bAll = { S(110), by, S(110) + S(84), rc.bottom - S(12) };
    s->bSave = { right - S(140), by, right - S(72), rc.bottom - S(12) };
    s->bCancel = { right - S(64), by, right, rc.bottom - S(12) };
    // 快捷键框为自绘，无需移动子控件
}

static int CfgHit(CfgState* s, POINT p) {
    if (PtIn(s->segTheme[0], p)) return 1;
    if (PtIn(s->segTheme[1], p)) return 2;
    if (PtIn(s->segSide[0], p)) return 3;
    if (PtIn(s->segSide[1], p)) return 4;
    if (PtIn(s->stepPrev[0], p)) return 5;
    if (PtIn(s->stepPrev[1], p)) return 6;
    for(int i=0;i<3;i++)if(PtIn(s->heightOptions[i],p))return 18+i;
    if (PtIn(s->tTop, p)) return 7;
    if (PtIn(s->tStart, p)) return 8;
    if (PtIn(s->tCopy, p)) return 12;
    if (PtIn(s->tView, p)) return 13;
    if (PtIn(s->tAdminCmd, p)) return 14;
    if (PtIn(s->tFolderTree, p)) return 17;
    if (PtIn(s->bUn, p)) return 9;
    if (PtIn(s->bAll, p)) return 15;
    if (PtIn(s->bSave, p)) return 10;
    if (PtIn(s->bCancel, p)) return 11;
    if (PtIn(s->bShortcut, p)) return 16;
    return 0;
}

// 设置窗口前置声明
static void SaveCfgSettings(CfgState* s);
static void ApplyThemeNow(int theme);
static void ReleaseCfgState(CfgState* s);
static bool UninstallRightClickMenus();
static bool ApplyCopyPathMenu(bool enabled);
static bool ApplyViewMenu(bool enabled);
static bool ApplyAdminCmdMenu(bool enabled);
static bool ApplyFolderTreeMenu(bool enabled);
static void RegisterHotkeys();
static std::wstring KeyTokenName(UINT vk);
static void DockMain(bool focus);
static void SetStartup(bool enable);

static LRESULT CALLBACK CfgProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    CfgState* s = CfgOf(h);
    switch (m) {
    case WM_NCCREATE: {
        auto* cs = (CREATESTRUCTW*)l;
        SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)cs->lpCreateParams);
        return TRUE;
    }
    case WM_CREATE: {
        s = CfgOf(h);
        s->hwnd = h;
        s->side = g_dockRight ? 1 : 0;
        s->sec = g_previewSeconds;
        s->heightPercent = g_mainHeightPercent;
        s->topmost = g_topmost ? 1 : 0;
        s->theme = g_theme;
        HKEY key{};
        bool run = false;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_QUERY_VALUE, &key) == ERROR_SUCCESS) {
            wchar_t b[1024];
            DWORD n = sizeof(b);
            run = RegQueryValueExW(key, L"Windows助手", nullptr, nullptr, (BYTE*)b, &n) == ERROR_SUCCESS || RegQueryValueExW(key, L"LinuoClipboard", nullptr, nullptr, (BYTE*)b, &n) == ERROR_SUCCESS;
            RegCloseKey(key);
        }
        s->startup = run ? 1 : 0;
        HKEY k{};
        s->copyMenu = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\*\\shell\\LinuoWindowsAssistantCopyPath", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS ? 1 : 0;
        if (k) RegCloseKey(k);
        k = nullptr;
        s->viewMenu = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\Background\\shell\\LinuoWindowsAssistantToggleView", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS ? 1 : 0;
        if (k) RegCloseKey(k);
        k = nullptr;
        s->adminCmdMenu = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\Background\\shell\\LinuoWindowsAssistantAdminCMD", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS ? 1 : 0;
        if (k) RegCloseKey(k);
        k = nullptr;
        s->folderTreeMenu = RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Classes\\Directory\\shell\\LinuoWindowsAssistantFolderTree", 0, KEY_QUERY_VALUE, &k) == ERROR_SUCCESS ? 1 : 0;
        if (k) RegCloseKey(k);

        s->hkVals[0] = ReadSetting(L"CaptureHotkey", L"F9");
        s->hkVals[1] = ReadSetting(L"HistoryHotkey", L"Ctrl+Shift+V");
        CfgLayout(h);
        return 0;
    }
    case WM_SIZE: CfgLayout(h); ApplyRegion(h); return 0;
    case WM_PAINT: {
        // 设置窗口整窗重绘改走内存缓冲区：鼠标悬停会整窗失效，
        // 直接画到窗口 DC 时背景渐变先上屏、控件后上屏，才会看到闪烁。
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc{};
        GetClientRect(h, &rc);
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1, (int)rc.right), std::max(1, (int)rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        PaintCfg(h, mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND: return 1;
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetBkColor(dc, g_pal.card);
        SetTextColor(dc, g_pal.text);
        return (LRESULT)g_brCard;
    }
    case WM_MOUSEMOVE: {
        if (!s) return 0;
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int part = CfgHit(s, p);
        if (part != s->hover) { s->hover = part; InvalidateRect(h, nullptr, FALSE); }
        return 0;
    }
    case WM_LBUTTONDOWN: {
        if (!s) return 0;
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        int part = CfgHit(s, p);
        switch (part) {
        case 1: s->theme = 0; ApplyThemeNow(0); break;
        case 2: s->theme = 1; ApplyThemeNow(1); break;
        case 3: s->side = 1; break;
        case 4: s->side = 0; break;
        case 5: s->sec = std::max(0, s->sec - 1); break;
        case 6: s->sec = std::min(30, s->sec + 1); break;
        case 18: s->heightPercent = 50; break;
        case 19: s->heightPercent = 60; break;
        case 20: s->heightPercent = 70; break;
        case 7: s->topmost = !s->topmost; break;
        case 8: s->startup = !s->startup; break;
        case 12: s->copyMenu = !s->copyMenu; break;
        case 13: s->viewMenu = !s->viewMenu; break;
        case 14: s->adminCmdMenu = !s->adminCmdMenu; break;
        case 17: s->folderTreeMenu = !s->folderTreeMenu; break;
        case 9: {
            if (MessageBoxW(h, L"确定卸载右键菜单吗？", L"卸载右键菜单", MB_YESNO | MB_ICONWARNING) == IDYES) {
                bool ok = UninstallRightClickMenus();
                s->copyMenu = 0; s->viewMenu = 0; s->adminCmdMenu = 0; s->folderTreeMenu = 0;
                MessageBoxW(h, ok ? L"右键菜单已卸载。" : L"部分菜单未能卸载，请检查权限。", L"提示",
                            ok ? MB_ICONINFORMATION : MB_ICONWARNING);
            }
            break;
        }
        case 16: OpenShortcutSettings(h, &s->bShortcut); break;
        case 15: {
            bool a = ApplyCopyPathMenu(true);
            bool b = ApplyViewMenu(true);
            bool c = ApplyAdminCmdMenu(true);
            bool d = ApplyFolderTreeMenu(true);
            if (a && b && c && d) {
                s->copyMenu = s->viewMenu = s->adminCmdMenu = s->folderTreeMenu = 1;
                MessageBoxW(h, L"四项右键菜单已全部安装。", L"提示", MB_ICONINFORMATION);
            } else {
                MessageBoxW(h, L"部分右键菜单安装失败，请检查注册表权限。", L"提示", MB_ICONWARNING);
            }
            break;
        }
        case 10: SaveCfgSettings(s); DestroyWindow(h); return 0;
        case 11: DestroyWindow(h); return 0;
        }
        if (PtIn(s->hk[0], p)) { s->focusHk = 0; SetFocus(h); }
        else if (PtIn(s->hk[1], p)) { s->focusHk = 1; SetFocus(h); }
        else if (part == 0) s->focusHk = -1;
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_NCHITTEST: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &p);
        if (p.y < S(52) && p.x < 240) return HTCAPTION;
        return HTCLIENT;
    }
    case WM_NCLBUTTONDBLCLK: return 0;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN: {
        if (!s) break;
        if (s->focusHk >= 0) {
            UINT vk = (UINT)w;
            if (vk == VK_ESCAPE) { s->focusHk = -1; InvalidateRect(h, nullptr, FALSE); return 0; }
            if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_SHIFT ||
                vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_MENU || vk == VK_LMENU ||
                vk == VK_RMENU || vk == VK_LWIN || vk == VK_RWIN)
                return 0;
            std::wstring key = KeyTokenName(vk);
            if (!key.empty()) {
                std::wstring seq;
                if ((GetKeyState(VK_CONTROL) & 0x8000) != 0) seq += L"Ctrl+";
                if ((GetKeyState(VK_SHIFT) & 0x8000) != 0) seq += L"Shift+";
                if ((GetKeyState(VK_MENU) & 0x8000) != 0) seq += L"Alt+";
                if ((GetKeyState(VK_LWIN) & 0x8000) != 0 || (GetKeyState(VK_RWIN) & 0x8000) != 0) seq += L"Win+";
                seq += key;
                s->hkVals[s->focusHk] = seq;
                s->focusHk = -1;
                InvalidateRect(h, nullptr, FALSE);
            }
            return 0;
        }
        if (w == VK_ESCAPE) { DestroyWindow(h); return 0; }
        break;
    }
    case WM_CLOSE: DestroyWindow(h); return 0;
    case WM_DESTROY: if (s) ReleaseCfgState(s); g_settings = nullptr; return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void ReleaseCfgState(CfgState* s) {
    delete s;
}

static void ApplyThemeNow(int theme) {
    g_theme = theme ? 1 : 0;
    ApplyPalette();
    SetCaptureEditorTheme(g_theme == 1);
    WriteSetting(L"Theme", g_theme ? L"dark" : L"light");
    if (g_main) InvalidateRect(g_main, nullptr, TRUE);
    if (g_settings) InvalidateRect(g_settings, nullptr, TRUE);
}

static void SaveCfgSettings(CfgState* s) {
    g_dockRight = (s->side != 0);
    g_previewSeconds = std::clamp(s->sec, 0, 30);
    g_mainHeightPercent = (s->heightPercent==60||s->heightPercent==70)?s->heightPercent:50;
    g_topmost = s->topmost != 0;
    SetStartup(s->startup != 0);
    bool copyOk = ApplyCopyPathMenu(s->copyMenu != 0);
    bool viewOk = ApplyViewMenu(s->viewMenu != 0);
    bool adminCmdOk = ApplyAdminCmdMenu(s->adminCmdMenu != 0);
    bool folderTreeOk = ApplyFolderTreeMenu(s->folderTreeMenu != 0);
    WriteSetting(L"DockSide", g_dockRight ? L"right" : L"left");
    WriteSetting(L"PreviewAutoHideSeconds", std::to_wstring(g_previewSeconds));
    WriteSetting(L"MainHeightPercent", std::to_wstring(g_mainHeightPercent));
    WriteSetting(L"AlwaysOnTop", g_topmost ? L"1" : L"0");
    WriteSetting(L"CaptureHotkey", s->hkVals[0].empty() ? L"F9" : s->hkVals[0]);
    WriteSetting(L"HistoryHotkey", s->hkVals[1].empty() ? L"Ctrl+Shift+V" : s->hkVals[1]);
    if (s->theme != g_theme) ApplyThemeNow(s->theme);
    RegisterHotkeys();
    DockMain(false);
    SetWindowPos(g_main, g_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
    if (!copyOk || !viewOk || !adminCmdOk || !folderTreeOk)
        MessageBoxW(s->hwnd, L"部分右键菜单设置失败，请检查注册表权限。", L"设置", MB_ICONWARNING);
}

static void OpenSettingsWindow() {
    if (g_settings) { ShowWindow(g_settings, SW_SHOW); SetForegroundWindow(g_settings); return; }
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = CfgProc;
    wc.hInstance = g_inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = SETTINGS_CLASS;
    RegisterClassExW(&wc);
    auto* st = new CfgState();
    int w = S(384), hh = S(620);
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    RECT mr{};
    GetWindowRect(g_main, &mr);
    int x = std::max((int)wa.left + S(8), (int)mr.left - w - S(10));
    int y = std::clamp((int)mr.top, (int)wa.top + S(8), (int)(wa.bottom - hh - S(8)));
    g_settings = CreateWindowExW(WS_EX_TOOLWINDOW | (g_topmost ? WS_EX_TOPMOST : 0), SETTINGS_CLASS,
                                 L"设置", WS_POPUP, x, y, w, hh, g_main, nullptr, g_inst, st);
    ApplyRegion(g_settings);
    ShowWindow(g_settings, SW_SHOW);
    SetForegroundWindow(g_settings);
}

// ===========================================================================
// 业务动作
// ===========================================================================
static void ToggleCheckAt(int idx) {
    if (idx < 0 || idx >= (int)g_records.size()) return;
    int64_t id = g_records[idx].id;
    if (g_checked.count(id)) g_checked.erase(id);
    else g_checked.insert(id);
    LayoutUi();
    InvalidateRect(g_main, nullptr, FALSE);
}

static void SelectRow(int idx) {
    if (idx < 0 || idx >= (int)g_records.size()) return;
    Record& r = g_records[idx];
    g_current = r.id;
    if (IsImageRecordKind(r.kind)) {
        ShowImagePopup();
        InvalidateRect(g_main, nullptr, FALSE);
    } else {
        OpenPreview(r);
    }
}

// 把勾选（或将拖出的那条）记录打包发起 OLE 拖拽：图片走 CF_HDROP 临时文件，文本走 CF_UNICODETEXT
static void BeginRowDrag() {
    if (g_rowDragIdx < 0 || g_rowDragIdx >= (int)g_records.size()) return;
    int64_t hitId = g_records[g_rowDragIdx].id;
    std::vector<int64_t> ids;
    if (!g_checked.empty() && g_checked.count(hitId)) {
        for (const auto& r : g_records) if (g_checked.count(r.id)) ids.push_back(r.id);
    } else {
        ids.push_back(hitId);
    }

    std::vector<DragPayloadItem> items;
    std::wstring mixedText;
    bool hasImage = false;
    bool hasText = false;

    for (int64_t id : ids) {
        Record r;
        if (!g_store.Get(id, r)) continue;
        DragPayloadItem it;
        if (IsImageRecordKind(r.kind)) {
            if (r.image.empty()) continue;
            it.isImage = true;
            it.png = r.image;
            hasImage = true;
        } else {
            if (r.content.empty()) continue;
            it.isImage = false;
            it.text = r.content;
            if (!mixedText.empty()) mixedText += L"\r\n";
            mixedText += r.content;
            hasText = true;
        }
        items.push_back(std::move(it));
    }

    if (items.empty()) return;

    // 第一阶段：混合选择时只拖图片文件，避免目标软件在 CF_HDROP 与纯文本之间二选一。
    // 文本会在图片放下成功后，通过第二阶段单独粘贴。
    bool dropped = false;
    if (hasImage && hasText) {
        std::vector<DragPayloadItem> imageItems;
        for (auto& item : items) {
            if (item.isImage) imageItems.push_back(std::move(item));
        }
        dropped = DragOutStart(imageItems, g_main);
    } else {
        dropped = DragOutStart(items, g_main);
    }

    // 混合选择：图片成功放下后，再把文本作为一次独立粘贴插入目标输入框。
    if (dropped && hasImage && hasText && !mixedText.empty()) {
        g_clipProcessing = true; // 屏蔽临时剪贴板切换，避免把本次粘贴再次记录为新项目。
        DragOutPasteText(mixedText, g_main);
        g_lastClipboardSeq = GetClipboardSequenceNumber();
        g_clipProcessing = false;
    }
}

static std::vector<BYTE> ImageRecordAsPng(const std::vector<BYTE>& image) {
    if (image.size() >= 8 && image[0] == 0x89 && image[1] == 'P' &&
        image[2] == 'N' && image[3] == 'G' && image[4] == 0x0D &&
        image[5] == 0x0A && image[6] == 0x1A && image[7] == 0x0A) return image;
    // 兼容升级前数据库中的 JPG：导出时解码并无损转成 PNG。
    auto bitmap = BitmapFromPng(image);
    std::vector<BYTE> png;
    if (bitmap && BitmapToPng(bitmap.get(), png) && !png.empty()) return png;
    return {};
}

static void ExportRecords(const std::vector<Record>& records, const std::wstring& title) {
    if (records.empty()) {
        MessageBoxW(g_main, L"没有可保存的记录。", L"批量保存", MB_ICONINFORMATION);
        return;
    }
    BROWSEINFOW bi{}; bi.hwndOwner=g_main; bi.lpszTitle=title.c_str();
    bi.ulFlags=BIF_RETURNONLYFSDIRS|BIF_NEWDIALOGSTYLE;
    PIDLIST_ABSOLUTE pid=SHBrowseForFolderW(&bi); if(!pid) return;
    wchar_t folder[MAX_PATH]{}; SHGetPathFromIDListW(pid,folder); CoTaskMemFree(pid);
    int saved=0,failed=0;
    for(const auto& r:records) {
        std::wstring tm=r.created;
        for(auto& ch:tm) if(ch==L' '||ch==L':') ch=L'-';
        std::wstring ext = IsImageRecordKind(r.kind) ? L".png" :
            (r.kind==L"file" ? std::filesystem::path(r.content).extension().wstring() : L".txt");
        if(ext.empty()) ext=L".bin";
        std::wstring path=std::wstring(folder)+L"\\"+tm+L"_"+std::to_wstring(r.id)+ext;
        std::vector<BYTE> bytes;
        if(IsImageRecordKind(r.kind)) {
            // 新旧记录统一导出 PNG；旧版 JPG 会在此无损解码转换。
            bytes = ImageRecordAsPng(r.image);
        } else if(r.kind==L"file") bytes=r.image;
        else {
            std::wstring text=L"记录时间："+r.created+L"\r\n分类："+KindLabel(r.kind)+
                L"\r\n收藏状态："+(r.favorite?L"已收藏":L"未收藏")+
                L"\r\n记录编号："+std::to_wstring(r.id)+
                L"\r\n----------------------------------------\r\n\r\n"+r.content;
            std::string u=WideToUtf8(text); const BYTE bom[]={0xEF,0xBB,0xBF};
            bytes.assign(bom,bom+3); bytes.insert(bytes.end(),u.begin(),u.end());
        }
        if(bytes.empty()){failed++;continue;}
        std::ofstream f(std::filesystem::path(path),std::ios::binary);
        if(!f){failed++;continue;}
        f.write((const char*)bytes.data(),(std::streamsize)bytes.size());
        if(f) saved++; else failed++;
    }
    std::wstring msg=L"成功保存 "+std::to_wstring(saved)+L" 条记录。";
    if(failed) msg+=L"\n另有 "+std::to_wstring(failed)+L" 条保存失败。";
    MessageBoxW(g_main,msg.c_str(),L"批量保存完成",failed?MB_ICONWARNING:MB_ICONINFORMATION);
}

static std::wstring SafeRecordExt(const Record& r) {
    if (IsImageRecordKind(r.kind)) return L".png";
    if (r.kind == L"file") {
        std::filesystem::path p(r.content);
        std::wstring e = p.extension().wstring();
        return e.empty() ? L".bin" : e;
    }
    if (r.kind == L"url") return L".url.txt";
    if (r.kind == L"command") return L".cmd.txt";
    if (r.kind == L"code") return L".code.txt";
    return L".txt";
}
static std::wstring ExportTimestamp() {
    SYSTEMTIME st{}; GetLocalTime(&st);
    wchar_t b[40]{};
    swprintf(b, 40, L"%04u%02u%02u_%02u%02u%02u", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return b;
}
static std::vector<BYTE> ExportBytes(const Record& r) {
    if (IsImageRecordKind(r.kind)) {
        return ImageRecordAsPng(r.image);
    }
    if (r.kind == L"file") return r.image;
    std::wstring t = r.content;
    std::string u = WideToUtf8(t);
    return std::vector<BYTE>(u.begin(), u.end());
}
static uint32_t ZipCrc32(const BYTE* p, size_t n) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i=0;i<n;i++) { c ^= p[i]; for (int k=0;k<8;k++) c = (c >> 1) ^ (0xEDB88320u & (-(int)(c & 1))); }
    return ~c;
}
static void ZipU16(std::vector<BYTE>& o, uint16_t v) { o.push_back((BYTE)v); o.push_back((BYTE)(v>>8)); }
static void ZipU32(std::vector<BYTE>& o, uint32_t v) { ZipU16(o,(uint16_t)v); ZipU16(o,(uint16_t)(v>>16)); }
struct ZipEntryMeta { std::string name; uint32_t crc=0,size=0,offset=0; };
static bool WriteZipStored(const std::wstring& path, const std::vector<Record>& records) {
    std::vector<BYTE> zip; std::vector<ZipEntryMeta> meta;
    for (const auto& r : records) {
        std::wstring base = ExportTimestamp() + L"_" + std::to_wstring(r.id) + L"_" + KindLabel(r.kind) + SafeRecordExt(r);
        std::string name = WideToUtf8(base);
        std::vector<BYTE> data = ExportBytes(r);
        if (data.empty()) continue;
        ZipEntryMeta z; z.name=name; z.crc=ZipCrc32(data.data(),data.size()); z.size=(uint32_t)data.size(); z.offset=(uint32_t)zip.size();
        ZipU32(zip,0x04034b50); ZipU16(zip,20); ZipU16(zip,0x0800); ZipU16(zip,0); ZipU16(zip,0); ZipU16(zip,0x0021);
        ZipU32(zip,z.crc); ZipU32(zip,z.size); ZipU32(zip,z.size); ZipU16(zip,(uint16_t)name.size()); ZipU16(zip,0);
        zip.insert(zip.end(),name.begin(),name.end()); zip.insert(zip.end(),data.begin(),data.end()); meta.push_back(z);
    }
    uint32_t central=(uint32_t)zip.size();
    for (const auto& z : meta) {
        ZipU32(zip,0x02014b50); ZipU16(zip,20); ZipU16(zip,20); ZipU16(zip,0x0800); ZipU16(zip,0); ZipU16(zip,0); ZipU16(zip,0x0021);
        ZipU32(zip,z.crc); ZipU32(zip,z.size); ZipU32(zip,z.size); ZipU16(zip,(uint16_t)z.name.size()); ZipU16(zip,0); ZipU16(zip,0);
        ZipU16(zip,0); ZipU16(zip,0); ZipU32(zip,0); ZipU32(zip,z.offset);
        zip.insert(zip.end(),z.name.begin(),z.name.end());
    }
    uint32_t centralSize=(uint32_t)zip.size()-central;
    ZipU32(zip,0x06054b50); ZipU16(zip,0); ZipU16(zip,0); ZipU16(zip,(uint16_t)meta.size()); ZipU16(zip,(uint16_t)meta.size());
    ZipU32(zip,centralSize); ZipU32(zip,central); ZipU16(zip,0);
    std::ofstream f(std::filesystem::path(path),std::ios::binary);
    if(!f) return false; f.write((const char*)zip.data(),(std::streamsize)zip.size()); return (bool)f;
}
static bool SaveRecordToPath(const Record& r, const std::wstring& path) {
    std::vector<BYTE> bytes = ExportBytes(r);
    if (bytes.empty()) return false;
    std::ofstream f(std::filesystem::path(path), std::ios::binary);
    if (!f) return false;
    f.write((const char*)bytes.data(), (std::streamsize)bytes.size());
    return (bool)f;
}
static void ExportSingle() {
    std::vector<Record> rows;
    if (g_checked.size() > 1) {
        for (auto id : g_checked) { Record r; if (g_store.Get(id,r)) rows.push_back(std::move(r)); }
    } else {
        Record r;
        int64_t id = g_checked.size() == 1 ? *g_checked.begin() : g_current;
        if (!id || !g_store.Get(id,r)) return;
        rows.push_back(std::move(r));
    }
    if (rows.empty()) return;
    if (rows.size() > 1) {
        wchar_t path[MAX_PATH] = L"记录打包.zip";
        OPENFILENAMEW ofn{}; ofn.lStructSize=sizeof(ofn); ofn.hwndOwner=g_main; ofn.lpstrFile=path; ofn.nMaxFile=MAX_PATH;
        ofn.lpstrFilter=L"ZIP 压缩包\0*.zip\0所有文件\0*.*\0"; ofn.Flags=OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST;
        if (GetSaveFileNameW(&ofn) && !WriteZipStored(path,rows)) MessageBoxW(g_main,L"ZIP 保存失败。",L"保存",MB_ICONWARNING);
        return;
    }
    Record& r=rows.front();
    std::wstring suggested = ExportTimestamp() + SafeRecordExt(r);
    wchar_t path[MAX_PATH]{}; wcsncpy(path,suggested.c_str(),MAX_PATH-1);
    OPENFILENAMEW ofn{}; ofn.lStructSize=sizeof(ofn); ofn.hwndOwner=g_main; ofn.lpstrFile=path; ofn.nMaxFile=MAX_PATH;
    ofn.lpstrFilter = IsImageRecordKind(r.kind) ? L"PNG 图片\0*.png\0所有文件\0*.*\0" :
        (r.kind==L"file" ? L"原始文件\0*.*\0所有文件\0*.*\0" : L"文本文件\0*.txt\0所有文件\0*.*\0");
    ofn.Flags=OFN_OVERWRITEPROMPT|OFN_PATHMUSTEXIST;
    if (GetSaveFileNameW(&ofn) && !SaveRecordToPath(r,path)) MessageBoxW(g_main,L"保存失败。",L"保存",MB_ICONWARNING);
}

static void ExportChecked() {
    if (g_checked.empty()) {
        MessageBoxW(g_main, L"请先勾选需要保存的记录。", L"批量保存", MB_ICONINFORMATION);
        return;
    }
    ExportSingle();
}

static void ExportKind() {
    if (g_tab == 0) {
        ExportRecords(g_store.List(L"all"), L"保存全部记录");
        return;
    }
    ExportRecords(g_store.List(TabKind(g_tab)), L"保存当前分类的全部记录");
}

static void CopySelectedImage() {
    int64_t id = 0;
    if (g_checked.size() == 1) id = *g_checked.begin();
    else if (g_checked.empty()) id = g_current;
    if (!id) {
        MessageBoxW(g_main, L"请先选中一张图片记录。", L"复制图片", MB_ICONINFORMATION);
        return;
    }
    Record r;
    if (!g_store.Get(id, r) || !IsImageRecordKind(r.kind) || r.image.empty()) {
        MessageBoxW(g_main, L"无法读取图片记录。", L"复制图片", MB_ICONWARNING);
        return;
    }
    if (!SetClipboardImage(r.image))
        MessageBoxW(g_main, L"图片复制失败，请重试。", L"复制图片", MB_ICONWARNING);
}

static void CopyCheckedTexts() {
    if (g_checked.empty()) {
        MessageBoxW(g_main, L"请先勾选需要复制的文本记录。", L"复制文本", MB_ICONINFORMATION);
        return;
    }
    std::vector<Record> rows;
    for (auto& r : g_records) if (g_checked.count(r.id) && IsTextLikeKind(r.kind)) rows.push_back(r);
    std::sort(rows.begin(), rows.end(), [](const Record& a, const Record& b) { return a.id < b.id; });
    std::wstring merged;
    for (auto& r : rows) {
        if (!merged.empty()) merged += L"\r\n\r\n";
        merged += r.content;
    }
    if (merged.empty()) {
        MessageBoxW(g_main, L"所选记录中没有文本内容。", L"复制文本", MB_ICONINFORMATION);
        return;
    }
    SetClipboardText(merged);
}

static void EditCheckedImage() {
    int64_t id = 0;
    if (g_checked.size() == 1) id = *g_checked.begin();
    else if (g_checked.empty()) id = g_current;
    if (!id) return;
    Record r;
    if (!g_store.Get(id, r) || !IsImageRecordKind(r.kind) || r.image.empty()) return;
    OpenCaptureEditor(g_main, r.image, nullptr, r.id, r.content.empty() ? L"图片记录" : r.content);
}

// 图片预览浮窗的右键菜单：菜单操作始终作用于当前正在预览的记录。
static void HandleImagePreviewContextMenu(HWND wnd, POINT screenPoint) {
    if (!g_current) return;
    Record current;
    if (!g_store.Get(g_current, current) || !IsImageRecordKind(current.kind) || current.image.empty()) return;

    HMENU menu = CreatePopupMenu();
    if (!menu) return;
    AppendMenuW(menu, MF_STRING, 5101, L"删除");
    AppendMenuW(menu, MF_STRING, 5102, current.favorite ? L"取消收藏" : L"收藏");
    AppendMenuW(menu, MF_STRING, 5103, L"保存");
    AppendMenuW(menu, MF_STRING, 5104, L"编辑");
    AppendMenuW(menu, MF_STRING, 5105, L"复制到剪切板");
    SetForegroundWindow(wnd);
    UINT command = TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY,
                                  screenPoint.x, screenPoint.y, 0, wnd, nullptr);
    DestroyMenu(menu);

    switch (command) {
    case 5101:
        if (MessageBoxW(wnd, L"确定删除当前预览的图片记录吗？", L"删除记录", MB_YESNO | MB_ICONQUESTION) == IDYES) {
            g_store.Delete(g_current);
            g_current = 0;
            if (g_imagePreview) ShowWindow(g_imagePreview, SW_HIDE);
            RefreshList();
        }
        break;
    case 5102:
        if (g_store.ToggleFavorite(g_current)) {
            for (auto& item : g_records) {
                if (item.id == g_current) { item.favorite = !item.favorite; break; }
            }
            InvalidateRect(g_main, nullptr, FALSE);
        }
        break;
    case 5103: {
        // 单条保存必须使用当前预览项，不受主列表多选状态影响。
        std::set<int64_t> savedSelection = g_checked;
        g_checked.clear();
        ExportSingle();
        g_checked = std::move(savedSelection);
        InvalidateRect(g_main, nullptr, FALSE);
        break;
    }
    case 5104:
        OpenCaptureEditor(g_main, current.image, nullptr, current.id,
                          current.content.empty() ? L"图片记录" : current.content);
        break;
    case 5105:
        if (!SetClipboardImage(current.image))
            MessageBoxW(wnd, L"图片复制失败，请重试。", L"复制到剪切板", MB_ICONWARNING);
        break;
    default: break;
    }
}

static void RestoreCheckedSelection(const std::set<int64_t>& wanted, int64_t currentId = 0) {
    g_checked.clear();
    for (const auto& r : g_records) if (wanted.count(r.id)) g_checked.insert(r.id);
    g_current = 0;
    if (currentId > 0) {
        for (const auto& r : g_records) if (r.id == currentId) { g_current = currentId; break; }
    }
    LayoutUi();
    InvalidateRect(g_main, nullptr, FALSE);
}

static void SetCheckedFavorite(bool favorite) {
    if (g_checked.empty()) return;
    std::set<int64_t> selected = g_checked;
    int64_t currentId = g_current;
    int changed = 0;
    for (int64_t id : selected) {
        Record r;
        if (!g_store.Get(id, r) || r.favorite == favorite) continue;
        if (g_store.ToggleFavorite(id)) ++changed;
    }
    if (changed > 0) {
        RefreshList();
        RestoreCheckedSelection(selected, currentId);
    }
    std::wstring msg = (favorite ? L"已收藏 " : L"已取消收藏 ") + std::to_wstring(changed) + L" 条记录。";
    if (changed == 0) msg = favorite ? L"所选记录已经全部收藏。" : L"所选记录没有已收藏项目。";
    MessageBoxW(g_main, msg.c_str(), favorite ? L"批量收藏" : L"取消收藏", MB_ICONINFORMATION);
}

static void DeleteChecked() {
    if (g_checked.empty() && !g_current) {
        MessageBoxW(g_main, L"请先勾选需要删除的记录。", L"删除", MB_ICONINFORMATION);
        return;
    }
    std::set<int64_t> selection = g_checked;
    if (selection.empty()) selection.insert(g_current);

    std::vector<int64_t> deleteIds;
    std::set<int64_t> keepFavoriteIds;
    for (int64_t id : selection) {
        Record r;
        if (!g_store.Get(id, r)) continue;
        if (r.favorite) keepFavoriteIds.insert(id);
        else deleteIds.push_back(id);
    }
    if (deleteIds.empty()) {
        MessageBoxW(g_main, L"所选项目均为收藏记录，已全部跳过删除。", L"删除已跳过", MB_ICONINFORMATION);
        return;
    }

    std::wstring msg = L"确定删除 " + std::to_wstring(deleteIds.size()) + L" 条未收藏记录吗？";
    if (!keepFavoriteIds.empty()) msg += L"\n" + std::to_wstring(keepFavoriteIds.size()) + L" 条收藏记录将保留。";
    if (MessageBoxW(g_main, msg.c_str(), L"确认删除", MB_YESNO | MB_ICONQUESTION) != IDYES) return;

    g_store.DeleteMany(deleteIds);
    int64_t currentId = keepFavoriteIds.count(g_current) ? g_current : 0;
    RefreshList();
    RestoreCheckedSelection(keepFavoriteIds, currentId);
    if (!keepFavoriteIds.empty()) {
        std::wstring done = L"已删除 " + std::to_wstring(deleteIds.size()) + L" 条记录；" +
            std::to_wstring(keepFavoriteIds.size()) + L" 条收藏记录已保留。";
        MessageBoxW(g_main, done.c_str(), L"删除完成", MB_ICONINFORMATION);
    }
}

static void ClearCurrentTab() {
    const wchar_t* kind = TabKind(g_tab);
    if (wcscmp(kind, L"all") == 0) {
        if (MessageBoxW(g_main, L"确定清空全部记录吗？此操作无法撤销。", L"清空记录", MB_YESNO | MB_ICONWARNING) != IDYES) return;
        g_store.DeleteKind(L"screenshot"); g_store.DeleteKind(L"image");
        g_store.DeleteKind(L"text"); g_store.DeleteKind(L"url");
        g_store.DeleteKind(L"command"); g_store.DeleteKind(L"code");
    } else {
        std::wstring msg = std::wstring(L"确定清空「") + TabName(g_tab) + L"」分类的全部记录吗？此操作无法撤销。";
        if (MessageBoxW(g_main, msg.c_str(), L"清空记录", MB_YESNO | MB_ICONWARNING) != IDYES) return;
        g_store.DeleteKind(kind);
    }
    g_current = 0;
    RefreshList();
}

// ===========================================================================
// 截屏 / 托盘 / 热键
// ===========================================================================
static bool SetRegText(HKEY root, const std::wstring& key, const wchar_t* name, const std::wstring& value) {
    HKEY h{};
    if (RegCreateKeyExW(root, key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &h, nullptr) != ERROR_SUCCESS) return false;
    LONG rc = RegSetValueExW(h, name, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t)));
    RegCloseKey(h);
    return rc == ERROR_SUCCESS;
}
static bool DeleteRegTree(HKEY root, const wchar_t* key) {
    LONG rc = RegDeleteTreeW(root, key);
    return rc == ERROR_SUCCESS || rc == ERROR_FILE_NOT_FOUND;
}
static const wchar_t* RIGHTCLICK_FILE_KEY = L"Software\\Classes\\*\\shell\\LinuoWindowsAssistantCopyPath";
static const wchar_t* RIGHTCLICK_DIR_KEY = L"Software\\Classes\\Directory\\shell\\LinuoWindowsAssistantCopyPath";
static const wchar_t* RIGHTCLICK_VIEW_KEY = L"Software\\Classes\\Directory\\Background\\shell\\LinuoWindowsAssistantToggleView";

static bool ApplyCopyPathMenu(bool enabled) {
    if (!enabled) {
        bool a = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_FILE_KEY);
        bool b = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_DIR_KEY);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return a && b;
    }
    wchar_t exe[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    std::wstring path = exe;
    std::wstring command = L"\"" + path + L"\" --copy \"%1\"";
    bool ok = SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_FILE_KEY, L"", L"复制文件路径") &&
              SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_FILE_KEY, L"Icon", path) &&
              SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_FILE_KEY) + L"\\command", L"", command) &&
              SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_DIR_KEY, L"", L"复制文件路径") &&
              SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_DIR_KEY, L"Icon", path) &&
              SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_DIR_KEY) + L"\\command", L"", command);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}
static bool ApplyViewMenu(bool enabled) {
    if (!enabled) {
        bool ok = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_VIEW_KEY);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return ok;
    }
    wchar_t exe[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    std::wstring path = exe;
    std::wstring command = L"\"" + path + L"\" --toggle-view";
    bool ok = SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_VIEW_KEY, L"", L"显示 / 隐藏系统文件+扩展名") &&
              SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_VIEW_KEY, L"Icon", path) &&
              SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_VIEW_KEY) + L"\\command", L"", command);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}
static const wchar_t* RIGHTCLICK_ADMIN_CMD_KEY = L"Software\\Classes\\Directory\\Background\\shell\\LinuoWindowsAssistantAdminCMD";

// 在文件夹空白处注册独立菜单。点击后由本程序通过 ShellExecuteEx 的 runas 动词请求 UAC，
// 不依赖 BAT、VBS 或 PowerShell；卸载时只删除本程序专属注册表项。
static bool ApplyAdminCmdMenu(bool enabled) {
    if (!enabled) {
        bool ok = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_ADMIN_CMD_KEY);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return ok;
    }
    wchar_t exe[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    std::wstring path = exe;
    std::wstring command = L"\"" + path + L"\" --admin-cmd \"%V\"";
    bool ok = SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_ADMIN_CMD_KEY, L"", L"在此处打开管理员 CMD") &&
              SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_ADMIN_CMD_KEY, L"Icon", L"cmd.exe") &&
              SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_ADMIN_CMD_KEY) + L"\\command", L"", command);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return ok;
}


static const wchar_t* RIGHTCLICK_TREE_DIR_KEY = L"Software\\Classes\\Directory\\shell\\LinuoWindowsAssistantFolderTree";
static const wchar_t* RIGHTCLICK_TREE_FOLDER_KEY = L"Software\\Classes\\Folder\\shell\\LinuoWindowsAssistantFolderTree";
static const wchar_t* RIGHTCLICK_TREE_BACKGROUND_KEY = L"Software\\Classes\\Directory\\Background\\shell\\LinuoWindowsAssistantFolderTree";

// 原 PowerShell 文件结构导出功能现由 WINDOWS助手自身执行，不再依赖外置脚本。
// 同时注册文件夹对象右键菜单和文件夹空白处右键菜单，行为与旧脚本一致。
static bool ApplyFolderTreeMenu(bool enabled) {
    // 清理旧版独立 PowerShell 脚本创建的菜单，避免与助手内置菜单重复。
    const wchar_t* legacyScriptKeys[] = {
        L"Software\\Classes\\Directory\\shell\\LinuoFolderTree",
        L"Software\\Classes\\Folder\\shell\\LinuoFolderTree",
        L"Software\\Classes\\Directory\\Background\\shell\\LinuoFolderTree"
    };
    for (const auto* key : legacyScriptKeys) DeleteRegTree(HKEY_CURRENT_USER, key);
    if (!enabled) {
        bool a = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_TREE_DIR_KEY);
        bool b = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_TREE_FOLDER_KEY);
        bool c = DeleteRegTree(HKEY_CURRENT_USER, RIGHTCLICK_TREE_BACKGROUND_KEY);
        SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
        return a && b && c;
    }
    wchar_t exe[MAX_PATH]{};
    if (!GetModuleFileNameW(nullptr, exe, MAX_PATH)) return false;
    std::wstring path = exe;
    std::wstring folderCommand = L"\"" + path + L"\" --export-tree \"%1\"";
    std::wstring backgroundCommand = L"\"" + path + L"\" --export-tree \"%V\"";
    bool a = SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_TREE_DIR_KEY, L"", L"导出文件夹结构（保存并复制）") &&
             SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_TREE_DIR_KEY, L"Icon", path) &&
             SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_TREE_DIR_KEY) + L"\\command", L"", folderCommand);
    bool b = SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_TREE_FOLDER_KEY, L"", L"导出文件夹结构（保存并复制）") &&
             SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_TREE_FOLDER_KEY, L"Icon", path) &&
             SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_TREE_FOLDER_KEY) + L"\\command", L"", folderCommand);
    bool c = SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_TREE_BACKGROUND_KEY, L"", L"导出当前文件夹结构（保存并复制）") &&
             SetRegText(HKEY_CURRENT_USER, RIGHTCLICK_TREE_BACKGROUND_KEY, L"Icon", path) &&
             SetRegText(HKEY_CURRENT_USER, std::wstring(RIGHTCLICK_TREE_BACKGROUND_KEY) + L"\\command", L"", backgroundCommand);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return a && b && c;
}

static bool LaunchAdminCmd(const std::wstring& directory) {
    std::wstring dir = directory;
    if (dir.empty()) return false;
    std::wstring params = L"/s /k pushd \"" + dir + L"\"";
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = L"cmd.exe";
    sei.lpParameters = params.c_str();
    sei.lpDirectory = dir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    BOOL ok = ShellExecuteExW(&sei);
    if (sei.hProcess) CloseHandle(sei.hProcess);
    return ok != FALSE;
}

static bool ToggleExplorerFilesAndExtensions() {
    const wchar_t* keyPath = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
    HKEY key{};
    if (RegCreateKeyExW(HKEY_CURRENT_USER, keyPath, 0, nullptr, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, nullptr, &key, nullptr) != ERROR_SUCCESS)
        return false;
    auto readDword = [&](const wchar_t* name, DWORD fallback) {
        DWORD value = fallback, size = sizeof(value), type = 0;
        if (RegQueryValueExW(key, name, nullptr, &type, reinterpret_cast<BYTE*>(&value), &size) != ERROR_SUCCESS || type != REG_DWORD)
            value = fallback;
        return value;
    };
    bool visible = readDword(L"Hidden", 2) == 1 && readDword(L"ShowSuperHidden", 0) == 1 && readDword(L"HideFileExt", 1) == 0;
    DWORD hidden = visible ? 2 : 1, superHidden = visible ? 0 : 1, hideExt = visible ? 1 : 0;
    LONG a = RegSetValueExW(key, L"Hidden", 0, REG_DWORD, (const BYTE*)&hidden, sizeof(hidden));
    LONG b = RegSetValueExW(key, L"ShowSuperHidden", 0, REG_DWORD, (const BYTE*)&superHidden, sizeof(superHidden));
    LONG c = RegSetValueExW(key, L"HideFileExt", 0, REG_DWORD, (const BYTE*)&hideExt, sizeof(hideExt));
    RegCloseKey(key);
    if (a != ERROR_SUCCESS || b != ERROR_SUCCESS || c != ERROR_SUCCESS) return false;
    // 异步通知设置变化，避免等待其他窗口响应。
    PostMessageW(HWND_BROADCAST, WM_SETTINGCHANGE, 0,
                 (LPARAM)L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced");

    // 通过 Windows Shell 接口刷新所有已打开的资源管理器窗口，不模拟 F5。
    HRESULT hrInit = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    bool canUninit = SUCCEEDED(hrInit);
    IShellWindows* shellWindows = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER,
                                  IID_IShellWindows, (void**)&shellWindows);
    if (SUCCEEDED(hr) && shellWindows) {
        long count = 0;
        if (SUCCEEDED(shellWindows->get_Count(&count))) {
            for (long i = 0; i < count; ++i) {
                VARIANT index; VariantInit(&index); index.vt = VT_I4; index.lVal = i;
                IDispatch* dispatch = nullptr;
                if (SUCCEEDED(shellWindows->Item(index, &dispatch)) && dispatch) {
                    IWebBrowser2* browser = nullptr;
                    if (SUCCEEDED(dispatch->QueryInterface(IID_IWebBrowser2, (void**)&browser)) && browser) {
                        browser->Refresh();
                        browser->Release();
                    }
                    dispatch->Release();
                }
                VariantClear(&index);
            }
        }
        shellWindows->Release();
    }
    if (canUninit) CoUninitialize();
    return true;
}
static bool UninstallRightClickMenus() {
    bool a = ApplyCopyPathMenu(false);
    bool b = ApplyViewMenu(false);
    bool c = ApplyAdminCmdMenu(false);
    bool d = ApplyFolderTreeMenu(false);
    const wchar_t* legacy[] = {
        L"Software\\Classes\\Directory\\Background\\shell\\show1",
        L"Software\\Classes\\Directory\\Background\\shell\\show2",
        L"Software\\Classes\\Directory\\Background\\shell\\show3",
        L"Software\\Classes\\Directory\\Background\\shell\\LinuoToggleSystemFiles",
        L"Software\\Classes\\*\\shell\\copypath",
        L"Software\\Classes\\Directory\\shell\\copypath",
        L"Software\\Classes\\*\\shell\\LinuoCopyFullPath",
        L"Software\\Classes\\Directory\\shell\\LinuoCopyFullPath"
    };
    for (auto k : legacy) RegDeleteTreeW(HKEY_CURRENT_USER, k);
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return a && b && c && d;
}
static void SetStartup(bool enable) {
    HKEY key{};
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    if (enable) {
        wchar_t exe[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        std::wstring val = L"\"" + std::wstring(exe) + L"\"";
        RegSetValueExW(key, L"Windows助手", 0, REG_SZ, (BYTE*)val.c_str(), (DWORD)((val.size() + 1) * sizeof(wchar_t)));
        RegDeleteValueW(key, L"LinuoClipboard");
    } else { RegDeleteValueW(key, L"Windows助手"); RegDeleteValueW(key, L"LinuoClipboard"); }
    RegCloseKey(key);
}

static std::wstring TrimLower(std::wstring v) {
    while (!v.empty() && iswspace(v.front())) v.erase(v.begin());
    while (!v.empty() && iswspace(v.back())) v.pop_back();
    std::transform(v.begin(), v.end(), v.begin(), [](wchar_t c) { return (wchar_t)towlower(c); });
    return v;
}
static UINT ParseKeyToken(const std::wstring& raw) {
    std::wstring t = TrimLower(raw);
    if (t.empty()) return 0;
    if (t.size() == 1) {
        wchar_t c = (wchar_t)toupper(t[0]);
        if ((c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9')) return (UINT)c;
    }
    if (t[0] == L'f' && t.size() <= 3) {
        int n = _wtoi(t.c_str() + 1);
        if (n >= 1 && n <= 24) return VK_F1 + n - 1;
    }
    struct Pair { const wchar_t* name; UINT vk; };
    static const Pair keys[] = {
        { L"space",VK_SPACE },{ L"spacebar",VK_SPACE },{ L"esc",VK_ESCAPE },{ L"escape",VK_ESCAPE },
        { L"tab",VK_TAB },{ L"enter",VK_RETURN },{ L"return",VK_RETURN },{ L"backspace",VK_BACK },{ L"back",VK_BACK },
        { L"delete",VK_DELETE },{ L"del",VK_DELETE },{ L"insert",VK_INSERT },{ L"ins",VK_INSERT },
        { L"home",VK_HOME },{ L"end",VK_END },{ L"pageup",VK_PRIOR },{ L"pgup",VK_PRIOR },
        { L"pagedown",VK_NEXT },{ L"pgdn",VK_NEXT },{ L"up",VK_UP },{ L"down",VK_DOWN },
        { L"left",VK_LEFT },{ L"right",VK_RIGHT },{ L"printscreen",VK_SNAPSHOT },{ L"prtsc",VK_SNAPSHOT },
        { L"pause",VK_PAUSE },{ L"capslock",VK_CAPITAL },{ L"numlock",VK_NUMLOCK },{ L"scrolllock",VK_SCROLL },
        { L"num0",VK_NUMPAD0 },{ L"num1",VK_NUMPAD1 },{ L"num2",VK_NUMPAD2 },{ L"num3",VK_NUMPAD3 },
        { L"num4",VK_NUMPAD4 },{ L"num5",VK_NUMPAD5 },{ L"num6",VK_NUMPAD6 },{ L"num7",VK_NUMPAD7 },
        { L"num8",VK_NUMPAD8 },{ L"num9",VK_NUMPAD9 },{ L"multiply",VK_MULTIPLY },{ L"add",VK_ADD },
        { L"subtract",VK_SUBTRACT },{ L"decimal",VK_DECIMAL },{ L"divide",VK_DIVIDE },
        { L"semicolon",VK_OEM_1 },{ L"plus",VK_OEM_PLUS },{ L"comma",VK_OEM_COMMA },
        { L"minus",VK_OEM_MINUS },{ L"period",VK_OEM_PERIOD },{ L"slash",VK_OEM_2 },
        { L"grave",VK_OEM_3 },{ L"leftbracket",VK_OEM_4 },{ L"backslash",VK_OEM_5 },
        { L"rightbracket",VK_OEM_6 },{ L"quote",VK_OEM_7 }
    };
    for (const auto& k : keys) if (t == k.name) return k.vk;
    return 0;
}
static std::wstring KeyTokenName(UINT vk) {
    if (vk >= L'A' && vk <= L'Z') return std::wstring(1, (wchar_t)vk);
    if (vk >= L'0' && vk <= L'9') return std::wstring(1, (wchar_t)vk);
    if (vk >= VK_F1 && vk <= VK_F24) return L"F" + std::to_wstring(vk - VK_F1 + 1);
    switch (vk) {
    case VK_SPACE:return L"Space"; case VK_ESCAPE:return L"Esc"; case VK_TAB:return L"Tab"; case VK_RETURN:return L"Enter";
    case VK_BACK:return L"Backspace"; case VK_DELETE:return L"Delete"; case VK_INSERT:return L"Insert"; case VK_HOME:return L"Home";
    case VK_END:return L"End"; case VK_PRIOR:return L"PageUp"; case VK_NEXT:return L"PageDown"; case VK_UP:return L"Up";
    case VK_DOWN:return L"Down"; case VK_LEFT:return L"Left"; case VK_RIGHT:return L"Right"; case VK_SNAPSHOT:return L"PrintScreen";
    case VK_PAUSE:return L"Pause"; case VK_CAPITAL:return L"CapsLock"; case VK_NUMLOCK:return L"NumLock"; case VK_SCROLL:return L"ScrollLock";
    case VK_NUMPAD0: case VK_NUMPAD1: case VK_NUMPAD2: case VK_NUMPAD3: case VK_NUMPAD4:
    case VK_NUMPAD5: case VK_NUMPAD6: case VK_NUMPAD7: case VK_NUMPAD8: case VK_NUMPAD9:
        return L"Num" + std::to_wstring(vk - VK_NUMPAD0);
    case VK_MULTIPLY:return L"Multiply"; case VK_ADD:return L"Add"; case VK_SUBTRACT:return L"Subtract";
    case VK_DECIMAL:return L"Decimal"; case VK_DIVIDE:return L"Divide";
    case VK_OEM_1:return L"Semicolon"; case VK_OEM_PLUS:return L"Plus"; case VK_OEM_COMMA:return L"Comma";
    case VK_OEM_MINUS:return L"Minus"; case VK_OEM_PERIOD:return L"Period"; case VK_OEM_2:return L"Slash";
    case VK_OEM_3:return L"Grave"; case VK_OEM_4:return L"LeftBracket"; case VK_OEM_5:return L"Backslash";
    case VK_OEM_6:return L"RightBracket"; case VK_OEM_7:return L"Quote";
    }
    return L"";
}
static bool ParseHotkey(const std::wstring& s, UINT& mods, UINT& vk) {
    mods = 0; vk = 0;
    std::wstring token;
    std::wistringstream ss(s);
    while (std::getline(ss, token, L'+')) {
        token = TrimLower(token);
        if (token.empty()) return false;
        if (token == L"ctrl" || token == L"control") mods |= MOD_CONTROL;
        else if (token == L"shift") mods |= MOD_SHIFT;
        else if (token == L"alt") mods |= MOD_ALT;
        else if (token == L"win" || token == L"meta" || token == L"windows") mods |= MOD_WIN;
        else { UINT key = ParseKeyToken(token); if (!key || vk) return false; vk = key; }
    }
    return vk != 0;
}
static const UINT ID_HOTKEY_CAPTURE = 1, ID_HOTKEY_HISTORY = 2, ID_HOTKEY_OLD3 = 3, ID_HOTKEY_OLD4 = 4;
static void RegisterHotkeys() {
    UnregisterHotKey(g_main, ID_HOTKEY_CAPTURE);
    UnregisterHotKey(g_main, ID_HOTKEY_HISTORY);
    UnregisterHotKey(g_main, ID_HOTKEY_OLD3);
    UnregisterHotKey(g_main, ID_HOTKEY_OLD4);
    UINT m, v;
    if (ParseHotkey(ReadSetting(L"CaptureHotkey", L"F9"), m, v)) RegisterHotKey(g_main, ID_HOTKEY_CAPTURE, m | MOD_NOREPEAT, v);
    if (ParseHotkey(ReadSetting(L"HistoryHotkey", L"Ctrl+Shift+V"), m, v)) RegisterHotKey(g_main, ID_HOTKEY_HISTORY, m | MOD_NOREPEAT, v);
}

static void TriggerCapture(HWND owner) {
    if (IsLongCaptureRunning()) {
        MessageBoxW(owner, L"当前正在进行长截图，请先结束本次采集。", L"截图", MB_ICONINFORMATION);
        return;
    }
    StartRegionPicker(owner);
}

static void AddTray() {
    ZeroMemory(&g_tray, sizeof(g_tray));
    g_tray.cbSize = sizeof(g_tray);
    g_tray.hWnd = g_main;
    g_tray.uID = 1;
    g_tray.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    g_tray.uCallbackMessage = WM_APP + 40;
    // 托盘单独使用 16×16 小图标，避免把主窗口的大图标缩放后显示得模糊。
    int iconW = GetSystemMetrics(SM_CXSMICON);
    int iconH = GetSystemMetrics(SM_CYSMICON);
    g_trayIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(102), IMAGE_ICON,
                                   iconW, iconH, LR_DEFAULTCOLOR);
    g_trayIconOwned = (g_trayIcon != nullptr);
    if (!g_trayIcon) {
        g_trayIcon = (HICON)LoadImageW(g_inst, MAKEINTRESOURCEW(101), IMAGE_ICON,
                                       iconW, iconH, LR_DEFAULTCOLOR);
        g_trayIconOwned = (g_trayIcon != nullptr);
    }
    if (!g_trayIcon) {
        g_trayIcon = LoadIconW(nullptr, IDI_APPLICATION);
        g_trayIconOwned = false;
    }
    g_tray.hIcon = g_trayIcon;
    wcsncpy(g_tray.szTip, L"WINDOWS助手", (sizeof(g_tray.szTip) / sizeof(g_tray.szTip[0])) - 1);
    g_trayAdded = Shell_NotifyIconW(NIM_ADD, &g_tray) != FALSE;
    if (g_trayAdded) {
        g_tray.uVersion = NOTIFYICON_VERSION_4;
        if (!Shell_NotifyIconW(NIM_SETVERSION, &g_tray)) g_tray.uVersion = 0;
    } else g_tray.uVersion = 0;
}
static void RemoveTray() {
    if (g_trayAdded) {
        Shell_NotifyIconW(NIM_DELETE, &g_tray);
        g_trayAdded = false;
    }
    if (g_trayIcon && g_trayIconOwned) DestroyIcon(g_trayIcon);
    g_trayIcon = nullptr;
    g_trayIconOwned = false;
}

enum { MENU_EXPORT_CHECKED = 301, MENU_EXPORT_KIND, MENU_EXPORT_ALL, MENU_CLEAR_KIND, MENU_SHOW, MENU_CAPTURE, MENU_SETTINGS, MENU_EXIT };

static void ExecuteTrayMenuCommand(UINT command) {
    switch (command) {
    case MENU_SHOW: DockMain(true); break;
    case MENU_CAPTURE: TriggerCapture(g_main); break;
    case MENU_SETTINGS: OpenSettingsWindow(); break;
    case MENU_EXIT: DestroyWindow(g_main); break;
    }
}
static void ShowTrayMenu() {
    POINT p{};
    GetCursorPos(&p);
    HMENU m = CreatePopupMenu();
    if (!m) return;
    AppendMenuW(m, MF_STRING, MENU_SHOW, L"打开 WINDOWS助手");
    AppendMenuW(m, MF_STRING, MENU_CAPTURE, L"截图");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, MENU_SETTINGS, L"设置…");
    AppendMenuW(m, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(m, MF_STRING, MENU_EXIT, L"退出程序");
    SetForegroundWindow(g_main);
    UINT command = TrackPopupMenu(m, TPM_RIGHTBUTTON | TPM_RETURNCMD | TPM_NONOTIFY, p.x, p.y, 0, g_main, nullptr);
    DestroyMenu(m);
    PostMessageW(g_main, WM_NULL, 0, 0);
    if (command) ExecuteTrayMenuCommand(command);
}
static void HandleTrayCallback(WPARAM, LPARAM l) {
    if (g_tray.uVersion == NOTIFYICON_VERSION_4) {
        switch (LOWORD(l)) {
        case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK: case NIN_SELECT: case NIN_KEYSELECT:
            DockMain(true); return;
        case WM_CONTEXTMENU: case WM_RBUTTONUP:
            ShowTrayMenu(); return;
        default: return;
        }
    }
    switch (static_cast<UINT>(l)) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: case WM_LBUTTONDBLCLK:
        DockMain(true); return;
    case WM_RBUTTONDOWN:
        ShowTrayMenu(); return;
    }
}

// ===========================================================================
// 停靠
// ===========================================================================
static void DockMain(bool focus) {
    if (!g_main) return;
    RECT wa{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
    int w = S(384);
    int workH = (int)(wa.bottom - wa.top);
    int hh = std::min(workH, std::max(S(320), workH * g_mainHeightPercent / 100));
    int x = g_dockRight ? (int)wa.right - w : (int)wa.left;
    int y = (int)wa.bottom - hh;
    SetWindowPos(g_main, g_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, x, y, w, hh, SWP_SHOWWINDOW);
    ApplyRegion(g_main);
    LayoutUi();
    if (focus) {
        SetForegroundWindow(g_main);
        SetActiveWindow(g_main);
    }
    InvalidateRect(g_main, nullptr, FALSE);
}

static void DockForLongCapture() {
    const bool originalSide = g_dockRight;
    if (g_hasLastCaptureRect) {
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        int w = S(384), workH = (int)(wa.bottom - wa.top);
        int hh = std::min(workH, std::max(S(320), workH * g_mainHeightPercent / 100));
        int y = (int)wa.bottom - hh;
        RECT left{ wa.left, y, wa.left + w, y + hh }, right{ wa.right - w, y, wa.right, y + hh }, hit{};
        long long leftArea = 0, rightArea = 0;
        if (IntersectRect(&hit, &left, &g_lastCaptureRect)) leftArea = (long long)(hit.right - hit.left) * (hit.bottom - hit.top);
        SetRectEmpty(&hit);
        if (IntersectRect(&hit, &right, &g_lastCaptureRect)) rightArea = (long long)(hit.right - hit.left) * (hit.bottom - hit.top);
        if (leftArea == 0 && rightArea > 0) g_dockRight = false;
        else if (rightArea == 0 && leftArea > 0) g_dockRight = true;
        else if (leftArea > 0 && rightArea > 0) g_dockRight = rightArea < leftArea;
    }
    DockMain(false);
    g_dockRight = originalSide;
}

// ===========================================================================
// 主面板交互
// ===========================================================================
static void ToggleSearch(bool on) {
    g_searchVisible = on;
    if (!on) SetWindowTextW(g_search, L"");
    LayoutUi();
    if (on) { ShowWindow(g_search, SW_SHOW); SetFocus(g_search); }
    else { ShowWindow(g_search, SW_HIDE); SetFocus(g_main); }
    RefreshList();
}

static LRESULT CALLBACK SearchEditSubclass(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN) {
        if (w == VK_ESCAPE) { PostMessageW(GetParent(h), WM_APP + 60, 0, 0); return 0; }
        if (w == VK_RETURN) { SetFocus(GetParent(h)); return 0; }
        if (w == VK_DOWN) { g_scroll += S(40); InvalidateRect(GetParent(h), nullptr, FALSE); return 0; }
        if (w == VK_UP) { g_scroll = std::max(0, g_scroll - S(40)); InvalidateRect(GetParent(h), nullptr, FALSE); return 0; }
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, SearchEditSubclass, 1);
    return DefSubclassProc(h, msg, w, l);
}

static LRESULT CALLBACK TextEditSubclass(HWND h, UINT msg, WPARAM w, LPARAM l, UINT_PTR, DWORD_PTR) {
    if (msg == WM_KEYDOWN && w == VK_ESCAPE) {
        PostMessageW(GetParent(h), WM_APP + 61, 0, 0);
        return 0;
    }
    if (msg == WM_NCDESTROY) RemoveWindowSubclass(h, TextEditSubclass, 1);
    return DefSubclassProc(h, msg, w, l);
}

static void HandleClick(POINT p) {
    if (g_page == 1) {
        if (PtIn(g_geo.back, p)) { ClosePreview(); return; }
        if (PtIn(g_geo.bCopy, p)) {
            Record r;
            if (g_current && g_store.Get(g_current, r)) {
                std::wstring edited = GetText(g_text);
                g_store.UpdateText(g_current, edited);
                SetClipboardText(edited);
                for (auto& x : g_records) if (x.id == g_current) x.content = edited;
                InvalidateRect(g_main, nullptr, FALSE);
            }
            return;
        }
        if (PtIn(g_geo.bSave, p)) { ExportSingle(); return; }
        if (PtIn(g_geo.bFav, p)) {
            if (g_current) {
                g_store.ToggleFavorite(g_current);
                for (auto& x : g_records) if (x.id == g_current) x.favorite = !x.favorite;
                InvalidateRect(g_main, nullptr, FALSE);
            }
            return;
        }
        if (PtIn(g_geo.bDel, p)) {
            if (g_current && MessageBoxW(g_main, L"确定删除当前记录吗？", L"删除记录", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                g_store.Delete(g_current);
                g_current = 0;
                g_page = 0;
                RefreshList();
                LayoutUi();
            }
            return;
        }
        return;
    }

    for (int i = 0; i < 4; i++) {
        if (!PtIn(g_geo.head[i], p)) continue;
        if (i == 0) TriggerCapture(g_main);
        else if (i == 1) {
            g_topmost = !g_topmost;
            SetWindowPos(g_main, g_topmost ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE);
            WriteSetting(L"AlwaysOnTop", g_topmost ? L"1" : L"0");
            InvalidateRect(g_main, nullptr, FALSE);
        }
        else if (i == 2) OpenSettingsWindow();
        else ShowWindow(g_main, SW_HIDE);
        return;
    }
    for (int i = 0; i < 8; i++) {
        if (PtIn(g_geo.tabs[i], p)) { SetTab(i); return; }
    }
    if (PtIn(g_geo.bAll, p)) {
        if (!g_records.empty() && g_checked.size() == g_records.size()) g_checked.clear();
        else for (auto& r : g_records) g_checked.insert(r.id);
        LayoutUi();
        InvalidateRect(g_main, nullptr, FALSE);
        return;
    }
    if (PtIn(g_geo.bExport, p)) {
        HMENU menu = CreatePopupMenu();
        AppendMenuW(menu, MF_STRING, MENU_EXPORT_CHECKED, L"保存勾选记录");
        AppendMenuW(menu, MF_STRING, MENU_EXPORT_KIND, L"保存当前分类全部");
        AppendMenuW(menu, MF_STRING, MENU_EXPORT_ALL, L"保存全部记录");
        POINT sp{ p.x, g_geo.bExport.top };
        ClientToScreen(g_main, &sp);
        TrackPopupMenu(menu, TPM_LEFTALIGN | TPM_BOTTOMALIGN, sp.x, sp.y, 0, g_main, nullptr);
        DestroyMenu(menu);
        return;
    }
    if (PtIn(g_geo.bDelete, p)) { DeleteChecked(); return; }
    if (PtIn(g_geo.bFavMany, p)) { SetCheckedFavorite(true); return; }
    if (PtIn(g_geo.bUnfavMany, p)) { SetCheckedFavorite(false); return; }
    if (PtIn(g_geo.bEdit, p)) { EditCheckedImage(); return; }
    if (PtIn(g_geo.bPrimary, p)) {
        if (IsImageRecordKind(std::wstring(TabKind(g_tab)))) CopySelectedImage();
        else CopyCheckedTexts();
        return;
    }

    int idx = RowIndexAt(p);
    if (idx >= 0) {
        if (PtIn(RowCheckRect(RowCardRect(idx)), p)) { ToggleCheckAt(idx); return; }
        SelectRow(idx);
    }
}

static void HandleDoubleClick(POINT p) {
    if (g_page != 0) return;
    int idx = RowIndexAt(p);
    if (idx < 0 || idx >= (int)g_records.size()) return;
    if (IsImageRecordKind(g_records[idx].kind)) {
        g_current = g_records[idx].id;
        EditCheckedImage();
    } else {
        OpenPreview(g_records[idx]);
    }
}

static void ScrollBy(int delta) {
    int viewH = g_geo.list.bottom - g_geo.list.top;
    int maxScroll = std::max(0, g_contentH - viewH);
    g_scroll = std::clamp(g_scroll + delta, 0, maxScroll);
    InvalidateRect(g_main, nullptr, FALSE);
}

// ===========================================================================
// 剪贴板监听
// ===========================================================================
static void OnClipboardChanged() {
    if (g_clipProcessing) return;
    g_clipProcessing = true;

    DWORD seqBefore = GetClipboardSequenceNumber();
    if (seqBefore == 0 || seqBefore == g_lastClipboardSeq) { g_clipProcessing = false; return; }

    if (!OpenClipboard(g_main)) {
        SetTimer(g_main, 9003, 35, nullptr);
        g_clipProcessing = false;
        return;
    }

    DWORD seqOpened = GetClipboardSequenceNumber();
    if (seqOpened == 0 || seqOpened == g_lastClipboardSeq) {
        CloseClipboard();
        g_clipProcessing = false;
        return;
    }
    g_lastClipboardSeq = seqOpened;

    std::wstring copied;
    HANDLE h = GetClipboardData(CF_UNICODETEXT);
    if (h) {
        const wchar_t* p = (const wchar_t*)GlobalLock(h);
        if (p) { copied.assign(p); GlobalUnlock(h); }
    }
    if (copied.empty() && IsClipboardFormatAvailable(CF_TEXT)) {
        HANDLE a = GetClipboardData(CF_TEXT);
        if (a) {
            const char* p = (const char*)GlobalLock(a);
            if (p) {
                int n = (int)strlen(p);
                if (n > 0) {
                    int wn = MultiByteToWideChar(CP_ACP, 0, p, n, nullptr, 0);
                    if (wn > 0) {
                        copied.resize(wn);
                        MultiByteToWideChar(CP_ACP, 0, p, n, copied.data(), wn);
                    }
                }
                GlobalUnlock(a);
            }
        }
    }

    std::vector<BYTE> imagePng;
    if (copied.empty()) {
        HBITMAP hb = ReadDibClipboard();
        if (hb) {
            auto b = BitmapFromHbmp(hb);
            DeleteObject(hb);
            if (b) BitmapToPng(b.get(), imagePng);
        }
    }
    CloseClipboard();

    DWORD seqAfter = GetClipboardSequenceNumber();
    if (seqOpened != seqAfter) {
        SetTimer(g_main, 9003, 35, nullptr);
        g_clipProcessing = false;
        return;
    }

    bool added = false;
    if (!copied.empty() && copied.find_first_not_of(L" \t\r\n") != std::wstring::npos) {
        std::wstring kind = ClassifyClipboardText(copied);
        added = g_store.Add(kind, copied, {});
    } else if (!imagePng.empty()) {
        uint64_t hash = HashImage(imagePng);
        if (hash != g_lastImageHash) {
            g_lastImageHash = hash;
            added = g_store.Add(L"image", L"粘贴图片", imagePng);
        }
    }
    if (added && IsWindowVisible(g_main) && g_page == 0) RefreshList();
    g_clipProcessing = false;
}

// ===========================================================================
// 主窗口
// ===========================================================================
static LRESULT CALLBACK MainProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    switch (m) {
    case WM_CTLCOLORSTATIC: {
        HDC dc = (HDC)w;
        SetBkMode(dc, TRANSPARENT);
        SetTextColor(dc, g_pal.text);
        return (LRESULT)g_brBg;
    }
    case WM_CTLCOLOREDIT: {
        HDC dc = (HDC)w;
        SetBkColor(dc, g_pal.card);
        SetTextColor(dc, g_pal.text);
        return (LRESULT)g_brCard;
    }
    case WM_CREATE: {
        g_main = h;
        g_scale = ScaleFromDpi(h);
        g_theme = ReadSetting(L"Theme", L"light") == L"dark" ? 1 : 0;
        ApplyPalette();
        SetCaptureEditorTheme(g_theme == 1);
        CreateUiFonts();
        g_topmost = ReadSetting(L"AlwaysOnTop", L"1") == L"1";
        g_dockRight = ReadSetting(L"DockSide", L"right") != L"left";
        g_previewSeconds = std::clamp(_wtoi(ReadSetting(L"PreviewAutoHideSeconds", L"3").c_str()), 0, 30);
        g_mainHeightPercent = _wtoi(ReadSetting(L"MainHeightPercent", L"50").c_str());
        if(g_mainHeightPercent!=50&&g_mainHeightPercent!=60&&g_mainHeightPercent!=70)g_mainHeightPercent=50;

        g_search = CreateWindowExW(0, L"EDIT", L"", WS_CHILD | ES_AUTOHSCROLL | WS_TABSTOP,
                                   0, 0, 100, 20, h, (HMENU)ID_SEARCH_EDIT, g_inst, nullptr);
        SendMessageW(g_search, WM_SETFONT, (WPARAM)g_f11, TRUE);
        SendMessageW(g_search, EM_SETCUEBANNER, TRUE, (LPARAM)L"搜索记录…");
        SendMessageW(g_search, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 6));
        SetWindowSubclass(g_search, SearchEditSubclass, 1, 0);

        g_text = CreateWindowExW(0, L"EDIT", L"",
                                 WS_CHILD | ES_MULTILINE | ES_AUTOVSCROLL | ES_WANTRETURN | WS_TABSTOP,
                                 0, 0, 100, 100, h, (HMENU)ID_TEXT, g_inst, nullptr);
        SendMessageW(g_text, WM_SETFONT, (WPARAM)g_f12, TRUE);
        SendMessageW(g_text, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(12, 12));
        SetWindowSubclass(g_text, TextEditSubclass, 1, 0);

        AddClipboardFormatListener(h);
        AddTray();
        RegisterHotkeys();
        g_lastClipboardSeq = GetClipboardSequenceNumber();
        RefreshList();
        return 0;
    }
    case WM_SIZE: LayoutUi(); ApplyRegion(h); return 0;
    case WM_DPICHANGED: {
        g_scale = ScaleFromDpi(h);
        CreateUiFonts();
        RECT* suggested = (RECT*)l;
        SetWindowPos(h, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        LayoutUi();
        ApplyRegion(h);
        InvalidateRect(h, nullptr, TRUE);
        return 0;
    }
    case WM_NCHITTEST: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        ScreenToClient(h, &p);
        if (p.y >= 0 && p.y < S(54)) {
            for (int i = 0; i < 4; i++) if (PtIn(g_geo.head[i], p)) return HTCLIENT;
            return HTCAPTION;
        }
        return HTCLIENT;
    }
    case WM_NCLBUTTONDBLCLK: return 0;
    case WM_ERASEBKGND: return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc{};
        GetClientRect(h, &rc);
        ComputeGeo();
        HDC mem = CreateCompatibleDC(dc);
        HBITMAP bmp = CreateCompatibleBitmap(dc, std::max(1, (int)rc.right), std::max(1, (int)rc.bottom));
        HGDIOBJ old = SelectObject(mem, bmp);
        PaintPanel(mem);
        BitBlt(dc, 0, 0, rc.right, rc.bottom, mem, 0, 0, SRCCOPY);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_MOUSEMOVE: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (g_rowDragArmed) {
            int dx = (int)p.x - (int)g_rowDragStart.x, dy = (int)p.y - (int)g_rowDragStart.y;
            if ((GetKeyState(VK_LBUTTON) & 0x8000) &&
                (std::abs(dx) > GetSystemMetrics(SM_CXDRAG) || std::abs(dy) > GetSystemMetrics(SM_CYDRAG))) {
                g_rowDragArmed = false;
                g_rowDragStarted = true;
                if (GetCapture() == h) ReleaseCapture();
                BeginRowDrag();
                g_rowDragIdx = -1;
                g_hover = Hover{};
                g_tipText.clear();
                InvalidateRect(h, nullptr, FALSE);
                return 0;
            }
        }
        if (!g_trackingLeave) {
            TRACKMOUSEEVENT tme{};
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = h;
            TrackMouseEvent(&tme);
            g_trackingLeave = true;
        }
        if (g_dragScroll) {
            int viewH = g_geo.list.bottom - g_geo.list.top;
            int maxScroll = std::max(0, g_contentH - viewH);
            int thumbH = ScrollThumbHeight(viewH);
            int span = std::max(1, viewH - S(4) - thumbH);
            int pos = std::clamp((int)(p.y - g_geo.list.top - S(2) - g_dragScrollOffset), 0, span);
            g_scroll = maxScroll > 0 ? (int)((float)pos / span * maxScroll) : 0;
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        ComputeHover(p);
        return 0;
    }
    case WM_MOUSELEAVE:
        g_trackingLeave = false;
        if (!g_hover.part) return 0;
        g_hover = Hover{};
        g_tipText.clear();
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    case WM_LBUTTONDOWN: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (g_page == 0 && g_hover.part == HP_SCROLL) {
            g_dragScroll = true;
            int viewH = g_geo.list.bottom - g_geo.list.top;
            int thumbH = ScrollThumbHeight(viewH);
            int maxScroll = std::max(1, g_contentH - viewH);
            int thumbTop = g_geo.list.top + S(2) + (int)((float)(viewH - S(4) - thumbH) * g_scroll / (float)maxScroll);
            g_dragScrollOffset = p.y - (thumbTop + thumbH / 2);
            SetCapture(h);
            return 0;
        }
        SetFocus(h);
        if (g_page == 0) {
            int rowHit = RowIndexAt(p);
            if (rowHit >= 0 && !PtIn(RowCheckRect(RowCardRect(rowHit)), p)) {
                g_rowDragArmed = true;
                g_rowDragStarted = false;
                g_rowDragStart = p;
                g_rowDragIdx = rowHit;
                SetCapture(h);
                return 0;
            }
        }
        HandleClick(p);
        return 0;
    }
    case WM_LBUTTONUP:
        if (g_rowDragArmed) {
            g_rowDragArmed = false;
            if (GetCapture() == h) ReleaseCapture();
            int idx = g_rowDragIdx;
            g_rowDragIdx = -1;
            if (!g_rowDragStarted && idx >= 0) SelectRow(idx);
            g_rowDragStarted = false;
            return 0;
        }
        if (g_dragScroll) {
            g_dragScroll = false;
            if (GetCapture() == h) ReleaseCapture();
        }
        return 0;
    case WM_LBUTTONDBLCLK: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        HandleDoubleClick(p);
        return 0;
    }
    case WM_RBUTTONUP: {
        POINT p{ GET_X_LPARAM(l), GET_Y_LPARAM(l) };
        if (g_page != 0) break;
        bool handled = false;
        for (int i = 0; i < 8 && !handled; i++) {
            if (!PtIn(g_geo.tabs[i], p)) continue;
            POINT sp = p;
            ClientToScreen(h, &sp);
            HMENU mnu = CreatePopupMenu();
            std::wstring label = std::wstring(L"清空「") + TabName(i) + L"」分类";
            AppendMenuW(mnu, MF_STRING, MENU_CLEAR_KIND, label.c_str());
            UINT cmd = TrackPopupMenu(mnu, TPM_RIGHTBUTTON | TPM_RETURNCMD, sp.x, sp.y, 0, h, nullptr);
            DestroyMenu(mnu);
            if (cmd == MENU_CLEAR_KIND) ClearCurrentTab();
            handled = true;
        }
        if (handled) return 0;

        int idx = RowIndexAt(p);
        if (idx >= 0) {
            g_current = g_records[idx].id;
            if (!g_checked.empty() && !g_checked.count(g_current)) g_checked.clear();
            POINT sp = p;
            ClientToScreen(h, &sp);
            HMENU mnu = CreatePopupMenu();
            AppendMenuW(mnu, MF_STRING, 401, L"复制到剪贴板");
            AppendMenuW(mnu, MF_STRING, 402, L"收藏 / 取消收藏");
            AppendMenuW(mnu, MF_STRING, 403, L"保存到文件");
            if (IsImageRecordKind(g_records[idx].kind)) {
                AppendMenuW(mnu, MF_SEPARATOR, 0, nullptr);
                AppendMenuW(mnu, MF_STRING, 404, L"编辑图片");
            }
            AppendMenuW(mnu, MF_STRING, 405, L"删除这条记录");
            UINT cmd = TrackPopupMenu(mnu, TPM_RIGHTBUTTON | TPM_RETURNCMD, sp.x, sp.y, 0, h, nullptr);
            DestroyMenu(mnu);
            if (cmd == 401) {
                Record r;
                if (g_store.Get(g_current, r)) {
                    if (IsImageRecordKind(r.kind)) SetClipboardImage(r.image);
                    else SetClipboardText(r.content);
                }
            } else if (cmd == 402) {
                g_store.ToggleFavorite(g_current);
                RefreshList();
            } else if (cmd == 403) {
                ExportSingle();
            } else if (cmd == 404) {
                EditCheckedImage();
            } else if (cmd == 405) {
                if (MessageBoxW(h, L"确定删除这条记录吗？", L"删除记录", MB_YESNO | MB_ICONQUESTION) == IDYES) {
                    g_store.Delete(g_current);
                    g_current = 0;
                    RefreshList();
                }
            }
            InvalidateRect(h, nullptr, FALSE);
            return 0;
        }
        break;
    }
    case WM_MOUSEWHEEL: {
        if (g_page != 0) return 0;
        int delta = GET_WHEEL_DELTA_WPARAM(w);
        if(g_imagePreview&&IsWindowVisible(g_imagePreview)&&g_current){
            MoveImagePreview(delta>0?-1:1);
            return 0;
        }
        ScrollBy(-delta / 120 * S(52));
        return 0;
    }
    case WM_COMMAND: {
        int id = LOWORD(w), code = HIWORD(w);
        if (id == ID_SEARCH_EDIT && code == EN_CHANGE) { RefreshList(); return 0; }
        if (id == ID_TEXT && code == EN_CHANGE) {
            if (!g_loadingText && g_current) {
                std::wstring v = GetText(g_text);
                g_store.UpdateText(g_current, v);
                for (auto& x : g_records) if (x.id == g_current) x.content = v;
            }
            return 0;
        }
        switch (id) {
        case MENU_EXPORT_CHECKED: ExportChecked(); return 0;
        case MENU_EXPORT_KIND: ExportKind(); return 0;
        case MENU_EXPORT_ALL: ExportRecords(g_store.List(L"all"), L"保存全部记录"); return 0;
        case MENU_SHOW: DockMain(true); return 0;
        case MENU_CAPTURE: TriggerCapture(h); return 0;
        case MENU_SETTINGS: OpenSettingsWindow(); return 0;
        case MENU_EXIT: DestroyWindow(h); return 0;
        }
        break;
    }
    case WM_KEYDOWN: {
        if(g_page==0&&g_imagePreview&&IsWindowVisible(g_imagePreview)&&g_current){
            if(w==VK_LEFT||w==VK_UP){MoveImagePreview(-1);return 0;}
            if(w==VK_RIGHT||w==VK_DOWN){MoveImagePreview(1);return 0;}
        }
        if (MatchShortcut(L"RecordSave",(UINT)w,
            (GetKeyState(VK_CONTROL)&0x8000)!=0,
            (GetKeyState(VK_SHIFT)&0x8000)!=0,
            (GetKeyState(VK_MENU)&0x8000)!=0)) { ExportSingle(); return 0; }
        if (g_page == 1) {
            if (w == VK_ESCAPE) { ClosePreview(); return 0; }
            break;
        }
        if (w == VK_ESCAPE) {
            if (g_searchVisible) ToggleSearch(false);
            else ShowWindow(h, SW_HIDE);
            return 0;
        }
        if (w == 'F' && (GetKeyState(VK_CONTROL) & 0x8000)) { ToggleSearch(!g_searchVisible); return 0; }
        if (w == VK_SPACE) {
            int idx = g_hover.part == HP_ROW || g_hover.part == HP_CHECK ? g_hover.index : RowIndexAt(POINT{ 0,0 });
            if (idx >= 0 && idx < (int)g_records.size()) ToggleCheckAt(idx);
            return 0;
        }
        if (w == VK_DELETE && g_current) { DeleteChecked(); return 0; }
        break;
    }
    case WM_HOTKEY:
        if (w == ID_HOTKEY_CAPTURE) { TriggerCapture(h); return 0; }
        if (w == ID_HOTKEY_HISTORY) { DockMain(true); return 0; }
        return 0;
    case WM_CLIPBOARDUPDATE: PostMessageW(h, WM_APP + 0x43, 0, 0); return 0;
    case WM_APP + 0x43: OnClipboardChanged(); return 0;
    case WM_APP + 60: ToggleSearch(false); return 0;
    case WM_APP + 61: ClosePreview(); return 0;
    case WM_TIMER:
        if (w == 9003) { KillTimer(h, 9003); OnClipboardChanged(); return 0; }
        break;
    case WM_CAPTURE_READY: {
        auto* r = (CaptureResult*)l;
        if (r) {
            if (!r->png.empty()) {
                g_lastCaptureRect = r->rect;
                g_hasLastCaptureRect = true;
                OpenCaptureEditor(h, r->png, &r->rect);
            } else {
                MessageBoxW(h, L"截图获取失败。", L"截图", MB_ICONERROR);
                DockMain(true);
            }
            delete r;
        }
        return 0;
    }
    case WM_LONG_CAPTURE_STARTED: DockForLongCapture(); InvalidateRect(h, nullptr, FALSE); return 0;
    case WM_INPUT: {
        if (HandleLongCaptureRawInput((HRAWINPUT)l)) InvalidateRect(h, nullptr, FALSE);
        return DefWindowProcW(h, m, w, l);
    }
    case WM_LONG_CAPTURE_DONE: {
        UnregisterLongCaptureKeyboard();
        auto* r = (CaptureResult*)l;
        if (r) {
            if (!r->error.empty()) MessageBoxW(h, r->error.c_str(), L"长截图未完成", MB_ICONWARNING);
            else if (!r->png.empty()) {
                g_hasLastCaptureRect = false;
                OpenCaptureEditor(h, r->png, nullptr);
            }
            delete r;
        }
        InvalidateRect(h, nullptr, FALSE);
        return 0;
    }
    case WM_APP + 25: DockMain(true); return 0;
    case WM_EDITOR_SAVE: {
        auto* r = (CaptureResult*)l;
        if (r) {
            if (!r->png.empty()) {
                bool saveAs = (r->recordLabel == L"__SAVE_AS__");
                // 标记编辑器生成 PNG；保存时不再转成 JPG。
                const std::vector<BYTE>& png = r->png;
                if (r->recordId > 0) {
                    if (saveAs) g_store.Add(L"image", L"图片记录", png);
                    else g_store.UpdateImage(r->recordId, png);
                } else g_store.Add(L"screenshot", L"截屏记录", png);
                SetClipboardImage(r->png);
                g_hasLastCaptureRect = false;
                SetTab(saveAs ? 2 : (r->recordId > 0 ? g_tab : 1));
                DockMain(true);
            }
            delete r;
        }
        return 0;
    }
    case WM_APP + 40: HandleTrayCallback(w, l); return 0;
    case WM_DROPFILES: {
        HDROP drop = (HDROP)w;
        UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
        int addedImages=0, addedFiles=0, addedTexts=0;
        for (UINT i = 0; i < n; i++) {
            UINT chars = DragQueryFileW(drop, i, nullptr, 0);
            std::wstring p(chars + 1, L'\0');
            DragQueryFileW(drop, i, p.data(), chars + 1); p.resize(chars);
            std::filesystem::path fp(p);
            if (!std::filesystem::is_regular_file(fp)) continue;
            std::wstring name = fp.filename().wstring();
            std::unique_ptr<Bitmap> b(new Bitmap(p.c_str()));
            if (b && b->GetLastStatus() == Ok) {
                std::vector<BYTE> png;
                if (BitmapToPng(b.get(), png) && !png.empty()) {
                    if (g_store.AddImportedImage(name, png)) addedImages++;
                }
                continue;
            }
            std::ifstream in(fp, std::ios::binary);
            if (!in) continue;
            std::vector<BYTE> bytes((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
            if (bytes.empty()) continue;
            std::wstring ext = fp.extension().wstring();
            std::transform(ext.begin(),ext.end(),ext.begin(),towlower);
            bool textFile = (ext==L".txt"||ext==L".md"||ext==L".log"||ext==L".csv"||ext==L".json"||ext==L".xml"||ext==L".ini");
            if (textFile) {
                std::string u(bytes.begin(),bytes.end());
                std::wstring content;
                if (bytes.size()>=2 && bytes[0]==0xFF && bytes[1]==0xFE) {
                    content.assign((wchar_t*)(bytes.data()+2),(bytes.size()-2)/2);
                } else if (bytes.size()>=3 && bytes[0]==0xEF && bytes[1]==0xBB && bytes[2]==0xBF) {
                    content=Utf8ToWide(std::string((char*)bytes.data()+3,bytes.size()-3));
                } else content=Utf8ToWide(u);
                if (!content.empty() && g_store.Add(L"text",content,{})) addedTexts++;
            } else {
                if (g_store.AddFile(name,bytes)) addedFiles++;
            }
        }
        DragFinish(drop);
        int typeCount = (addedFiles > 0) + (addedTexts > 0) + (addedImages > 0);
        if (typeCount > 1) SetTab(0);
        else if (addedFiles) SetTab(7);
        else if (addedTexts) SetTab(3);
        else SetTab(2);
        DockMain(true);
        return 0;
    }
    case WM_CLOSE: ShowWindow(h, SW_HIDE); return 0;
    case WM_DESTROY:
        StopLongCapture();
        WaitLongCapture();
        RemoveClipboardFormatListener(h);
        RemoveTray();
        UnregisterHotKey(h, ID_HOTKEY_CAPTURE);
        UnregisterHotKey(h, ID_HOTKEY_HISTORY);
        UnregisterHotKey(h, ID_HOTKEY_OLD3);
        UnregisterHotKey(h, ID_HOTKEY_OLD4);
        UnregisterLongCaptureKeyboard();
        g_main = nullptr;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

int APIENTRY wWinMain(HINSTANCE inst, HINSTANCE, LPWSTR, int) {
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argc >= 3 && wcscmp(argv[1], L"--copy") == 0) {
        bool ok = SetClipboardText(argv[2]);
        if (argv) LocalFree(argv);
        return ok ? 0 : 1;
    }
    if (argc >= 2 && wcscmp(argv[1], L"--toggle-view") == 0) {
        bool ok = ToggleExplorerFilesAndExtensions();
        if (argv) LocalFree(argv);
        if (!ok) MessageBoxW(nullptr, L"切换失败：无法修改资源管理器设置。", L"WINDOWS助手", MB_ICONERROR | MB_TOPMOST);
        return ok ? 0 : 1;
    }
    if (argc >= 3 && wcscmp(argv[1], L"--admin-cmd") == 0) {
        bool ok = LaunchAdminCmd(argv[2]);
        if (argv) LocalFree(argv);
        if (!ok && GetLastError() != ERROR_CANCELLED)
            MessageBoxW(nullptr, L"无法启动管理员命令提示符。", L"WINDOWS助手", MB_ICONERROR | MB_TOPMOST);
        return ok ? 0 : 1;
    }
    if (argc >= 3 && wcscmp(argv[1], L"--export-tree") == 0) {
        bool ok = ExportFolderTree(argv[2]);
        if (argv) LocalFree(argv);
        return ok ? 0 : 1;
    }
    if (argv) LocalFree(argv);

    HANDLE singleInstanceMutex = CreateMutexW(nullptr, TRUE, L"Local\\LinuoWindowsAssistant_SingleInstance");
    if (singleInstanceMutex && GetLastError() == ERROR_ALREADY_EXISTS) {
        HWND existing = FindWindowW(MAIN_CLASS, nullptr);
        if (existing) {
            ShowWindow(existing, SW_SHOW);
            SetForegroundWindow(existing);
        }
        CloseHandle(singleInstanceMutex);
        return 0;
    }

    g_inst = inst;
    // OLE 拖放必须调用 OleInitialize；仅 CoInitializeEx 不会完整初始化 OLE 拖放子系统。
    HRESULT oleResult = OleInitialize(nullptr);
    if (FAILED(oleResult)) {
        MessageBoxW(nullptr, L"Windows 拖放组件初始化失败，程序无法正常启动。", L"WINDOWS助手", MB_ICONERROR);
        if (singleInstanceMutex) CloseHandle(singleInstanceMutex);
        return 1;
    }
    GdiplusStartupInput gdip;
    ULONG_PTR token = 0;
    GdiplusStartup(&token, &gdip, nullptr);
    INITCOMMONCONTROLSEX ic{ sizeof(ic), ICC_STANDARD_CLASSES | ICC_WIN95_CLASSES };
    InitCommonControlsEx(&ic);

    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DROPSHADOW;
    wc.lpfnWndProc = MainProc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = (HICON)LoadImageW(inst, MAKEINTRESOURCEW(101), IMAGE_ICON, 0, 0, LR_DEFAULTSIZE);
    if (!wc.hIcon) wc.hIcon = LoadIcon(nullptr, IDI_APPLICATION);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = MAIN_CLASS;
    RegisterClassExW(&wc);

    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW, MAIN_CLASS, L"WINDOWS助手", WS_POPUP,
                             0, 0, 384, 400, nullptr, nullptr, inst, nullptr);
    g_main = h;
    DragAcceptFiles(h, TRUE);
    DockMain(true);

    MSG msg;
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    if (g_f10) DeleteObject(g_f10);
    if (g_f11) DeleteObject(g_f11);
    if (g_f11b) DeleteObject(g_f11b);
    if (g_f12) DeleteObject(g_f12);
    if (g_f12b) DeleteObject(g_f12b);
    if (g_f13b) DeleteObject(g_f13b);
    if (g_f15b) DeleteObject(g_f15b);
    if (g_brCard) DeleteObject(g_brCard);
    if (g_brBg) DeleteObject(g_brBg);
    OleUninitialize();
    GdiplusShutdown(token);
    if (singleInstanceMutex) CloseHandle(singleInstanceMutex);
    return (int)msg.wParam;
}
