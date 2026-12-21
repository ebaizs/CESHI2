#include "text_services.h"
#include "windows_ocr.h"
#include "translator.h"
#include <windows.h>
#include <string>
#include <utility>
#include <vector>
#include <algorithm>
#include <cwchar>
#include <cwctype>
#include <memory>
#include <new>
#include <cstring>
#include <thread>
#include <cmath>
#include <limits>

namespace {
constexpr wchar_t OCR_RESULT_CLASS[] = L"LinuoOcrPositionResult";
constexpr wchar_t TRANSLATE_RESULT_CLASS[] = L"LinuoTranslatorResult";
constexpr int TR_COPY = 7301;
constexpr int TR_TOGGLE_SOURCE = 7302;
constexpr int TR_SETTINGS = 7303;
constexpr UINT WM_TRANSLATION_FINISHED = WM_APP + 0x351;
constexpr UINT WM_OCR_FINISHED = WM_APP + 0x352;

static bool CopyStringToClipboard(HWND owner, const std::wstring& text) {
    if (text.empty()) return false;
    const SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (!memory) return false;
    void* target = GlobalLock(memory);
    if (!target) { GlobalFree(memory); return false; }
    std::memcpy(target, text.c_str(), bytes);
    GlobalUnlock(memory);
    if (!OpenClipboard(owner)) { GlobalFree(memory); return false; }
    EmptyClipboard();
    const bool ok = SetClipboardData(CF_UNICODETEXT, memory) != nullptr;
    CloseClipboard();
    if (!ok) GlobalFree(memory);
    return ok;
}

static bool CopyEditText(HWND edit) {
    if (!edit) return false;
    const int length = GetWindowTextLengthW(edit);
    std::wstring text(static_cast<size_t>(std::max(0, length)) + 1, L'\0');
    GetWindowTextW(edit, text.data(), length + 1);
    text.resize(static_cast<size_t>(std::max(0, length)));
    return CopyStringToClipboard(edit, text);
}

constexpr int OCR_TEXT_PANEL_WIDTH = 360;

struct OcrResultState {
    WindowsOcrResult result;
    std::unique_ptr<Gdiplus::Bitmap> image;
    HWND textView = nullptr;
    HWND copyButton = nullptr;
    HFONT textFont = nullptr;
    std::vector<BYTE> originalPng;
    bool busy = false;
    std::wstring status;
};

struct OcrAsyncPayload {
    WindowsOcrResult result;
};

static RECT OcrImageRect(HWND hwnd, const WindowsOcrResult& result, double& scale,
                          int panelWidth = OCR_TEXT_PANEL_WIDTH) {
    RECT client{};
    GetClientRect(hwnd, &client);
    const int imageAreaWidth = std::max(160, static_cast<int>(client.right) - panelWidth);
    const int margin = 18;
    const int availableW = std::max(80, imageAreaWidth - margin * 2);
    const int availableH = std::max(80, static_cast<int>(client.bottom) - margin * 2);
    const double imageW = std::max<uint32_t>(1, result.imageWidth);
    const double imageH = std::max<uint32_t>(1, result.imageHeight);
    scale = std::min(static_cast<double>(availableW) / imageW,
                     static_cast<double>(availableH) / imageH);
    if (!std::isfinite(scale) || scale <= 0.0) scale = 1.0;
    const int canvasW = std::max(1, static_cast<int>(std::lround(imageW * scale)));
    const int canvasH = std::max(1, static_cast<int>(std::lround(imageH * scale)));
    const int left = (imageAreaWidth - canvasW) / 2;
    const int top = (static_cast<int>(client.bottom) - canvasH) / 2;
    return RECT{ left, top, left + canvasW, top + canvasH };
}

static void LayoutOcrResult(HWND hwnd, OcrResultState* state) {
    if (!state || !state->textView) return;
    RECT client{};
    GetClientRect(hwnd, &client);
    const int panelLeft = std::max(0, static_cast<int>(client.right) - OCR_TEXT_PANEL_WIDTH);
    const int textLeft = panelLeft + 12;
    const int textTop = 72;
    const int textWidth = std::max(80, static_cast<int>(client.right) - textLeft - 12);
    const int textHeight = std::max(80, static_cast<int>(client.bottom) - textTop - 12);
    MoveWindow(state->textView, textLeft, textTop, textWidth, textHeight, TRUE);
    if (state->copyButton) MoveWindow(state->copyButton, static_cast<int>(client.right) - 94, 12, 78, 26, TRUE);
}

static void StartOcrBackground(HWND hwnd, OcrResultState* state) {
    if (!state || state->busy) return;
    state->busy = true;
    state->status = L"正在调用 Windows 系统 OCR，本机识别中…";
    if (state->textView) SetWindowTextW(state->textView, L"正在识别图片文字，请稍候…");
    InvalidateRect(hwnd, nullptr, FALSE);
    try {
        auto payload = std::make_unique<OcrAsyncPayload>();
        std::thread([hwnd, image = state->originalPng, payload = std::move(payload)]() mutable {
            payload->result = RecognizeWindowsOcrPng(image);
            OcrAsyncPayload* raw = payload.release();
            if (!PostMessageW(hwnd, WM_OCR_FINISHED, 0, reinterpret_cast<LPARAM>(raw))) delete raw;
        }).detach();
    } catch (...) {
        state->busy = false;
        state->status = L"无法启动 OCR 后台任务";
        if (state->textView) SetWindowTextW(state->textView, L"创建后台识别线程失败，请重试。");
        InvalidateRect(hwnd, nullptr, FALSE);
    }
}

static LRESULT CALLBACK OcrResultWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<OcrResultState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{};
        GetClientRect(hwnd, &rc);
        const int panelLeft = std::max(0, static_cast<int>(rc.right) - OCR_TEXT_PANEL_WIDTH);

        HBRUSH imageBackground = CreateSolidBrush(RGB(238, 241, 246));
        RECT imageArea{ 0, 0, panelLeft, rc.bottom };
        FillRect(dc, &imageArea, imageBackground);
        DeleteObject(imageBackground);

        HBRUSH panelBackground = CreateSolidBrush(RGB(255, 255, 255));
        RECT panel{ panelLeft, 0, rc.right, rc.bottom };
        FillRect(dc, &panel, panelBackground);
        DeleteObject(panelBackground);

        if (state && state->image && state->image->GetLastStatus() == Gdiplus::Ok) {
            double scale = 1.0;
            const RECT imageRect = OcrImageRect(hwnd, state->result, scale);
            Gdiplus::Graphics graphics(dc);
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            graphics.DrawImage(state->image.get(),
                Gdiplus::Rect(imageRect.left, imageRect.top,
                    imageRect.right - imageRect.left, imageRect.bottom - imageRect.top),
                0, 0, static_cast<INT>(state->result.imageWidth),
                static_cast<INT>(state->result.imageHeight), Gdiplus::UnitPixel);

            // 用一条细横线标出每行 OCR 文字的原图位置，不遮挡原有文字内容。
            Gdiplus::Pen marker(Gdiplus::Color(225, 35, 125, 220), 1.2f);
            marker.SetStartCap(Gdiplus::LineCapFlat);
            marker.SetEndCap(Gdiplus::LineCapFlat);
            for (const auto& line : state->result.lines) {
                if (line.width <= 0.0f || line.height <= 0.0f) continue;
                const double x1 = std::clamp(static_cast<double>(line.x), 0.0,
                    static_cast<double>(state->result.imageWidth));
                const double x2 = std::clamp(static_cast<double>(line.x + line.width), x1,
                    static_cast<double>(state->result.imageWidth));
                const double y = std::clamp(static_cast<double>(line.y + line.height), 0.0,
                    static_cast<double>(state->result.imageHeight));
                const Gdiplus::REAL drawX1 = static_cast<Gdiplus::REAL>(imageRect.left + x1 * scale);
                const Gdiplus::REAL drawX2 = static_cast<Gdiplus::REAL>(imageRect.left + x2 * scale);
                const Gdiplus::REAL drawY = static_cast<Gdiplus::REAL>(imageRect.top + y * scale);
                if (drawX2 > drawX1)
                    graphics.DrawLine(&marker, drawX1, drawY, drawX2, drawY);
            }

            Gdiplus::Pen imageBorder(Gdiplus::Color(255, 190, 197, 207), 1.0f);
            graphics.DrawRectangle(&imageBorder,
                static_cast<INT>(imageRect.left),
                static_cast<INT>(imageRect.top),
                static_cast<INT>(imageRect.right - imageRect.left - 1),
                static_cast<INT>(imageRect.bottom - imageRect.top - 1));
        }

        // 右侧为单一纯文本区域，保留系统 EDIT 控件的选中和 Ctrl+C 行为。
        HPEN separator = CreatePen(PS_SOLID, 1, RGB(225, 229, 235));
        HGDIOBJ oldPen = SelectObject(dc, separator);
        MoveToEx(dc, panelLeft, 0, nullptr);
        LineTo(dc, panelLeft, rc.bottom);
        SelectObject(dc, oldPen);
        DeleteObject(separator);

        SetBkMode(dc, TRANSPARENT);
        HFONT titleFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        HGDIOBJ oldFont = SelectObject(dc, titleFont);
        SetTextColor(dc, RGB(38, 45, 58));
        RECT title{ panelLeft + 14, 12, rc.right - 12, 32 };
        DrawTextW(dc, L"图片文字识别结果", -1, &title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(dc, RGB(135, 144, 158));
        RECT hint{ panelLeft + 14, 34, rc.right - 190, 52 };
        const std::wstring hintText = state ? ((state->busy || !state->status.empty()) ? state->status : (L"识别完成 · " + std::to_wstring(state->result.lines.size()) + L" 行 · 可直接编辑")) : L"可直接编辑识别文本";
        DrawTextW(dc, hintText.c_str(), -1, &hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oldFont);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_OCR_FINISHED: {
        std::unique_ptr<OcrAsyncPayload> payload(reinterpret_cast<OcrAsyncPayload*>(lParam));
        if (!state || !payload) return 0;
        state->busy = false;
        if (!payload->result.error.empty()) {
            state->status = L"Windows 系统 OCR 识别失败";
            SetWindowTextW(state->textView, payload->result.error.c_str());
        } else {
            payload->result.imageWidth = state->result.imageWidth;
            payload->result.imageHeight = state->result.imageHeight;
            state->result = std::move(payload->result);
            SetWindowTextW(state->textView, state->result.text.c_str());
            state->status = state->result.engineName.empty()
                ? L"识别完成 · 可直接编辑或复制文本"
                : L"识别完成 · " + state->result.engineName;
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_COMMAND:
        if (LOWORD(wParam) == 7411 && state && state->textView) { CopyEditText(state->textView); return 0; }
        break;
    case WM_SIZE:
        LayoutOcrResult(hwnd, state);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_CLOSE:
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state) {
            if (state->textFont) DeleteObject(state->textFont);
            delete state;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}

static bool EnsureWindowClass(const wchar_t* className, WNDPROC proc) {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.style = CS_DROPSHADOW | CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = GetSysColorBrush(COLOR_WINDOW);
    wc.lpszClassName = className;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    return true;
}

static bool CreateOcrTextControl(HWND hwnd, OcrResultState* state) {
    if (!state) return false;
    const HINSTANCE instance = GetModuleHandleW(nullptr);
    state->textFont = CreateFontW(-15, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
        DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
        DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    if (!state->textFont) return false;

    state->textView = CreateWindowExW(0, L"EDIT", state->result.text.c_str(),
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
        ES_MULTILINE | ES_AUTOVSCROLL | ES_NOHIDESEL,
        0, 0, 100, 100, hwnd, nullptr, instance, nullptr);
    if (!state->textView) return false;
    SendMessageW(state->textView, WM_SETFONT,
        reinterpret_cast<WPARAM>(state->textFont), TRUE);
    state->copyButton = CreateWindowExW(0, L"BUTTON", L"复制全部",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 78, 26, hwnd,
        reinterpret_cast<HMENU>(static_cast<INT_PTR>(7411)), instance, nullptr);
    if (state->copyButton) SendMessageW(state->copyButton, WM_SETFONT,
        reinterpret_cast<WPARAM>(GetStockObject(DEFAULT_GUI_FONT)), TRUE);
    SendMessageW(state->textView, EM_SETMARGINS,
        EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(2, 2));
    LayoutOcrResult(hwnd, state);
    return true;
}

constexpr int TRANSLATE_TEXT_PANEL_WIDTH = 360;

struct TranslationOverlay {
    float x = 0.0f;
    float y = 0.0f;
    float width = 0.0f;
    float height = 0.0f;
    // Use the original OCR line height as the font-size reference. Never use
    // the whole paragraph height, otherwise a multi-line paragraph creates
    // an oversized font.
    float fontReferenceHeight = 0.0f;
    std::wstring text;
};

struct TranslateState {
    WindowsOcrResult recognition;
    std::unique_ptr<Gdiplus::Bitmap> image;
    std::unique_ptr<Gdiplus::Bitmap> translatedImage;
    std::wstring sourceText;
    std::wstring translatedText;
    std::vector<TranslationOverlay> overlays;
    HWND translatedView = nullptr;
    HWND status = nullptr;
    HWND copyButton = nullptr;
    HWND viewModeButton = nullptr;
    HWND settingsButton = nullptr;
    bool showingOriginal = false;
    HFONT textFont = nullptr;
    bool busy = false;
};

struct TranslatePayload {
    bool success = false;
    std::wstring source;
    std::wstring translated;
    std::vector<BYTE> translatedImage;
    std::wstring error;
};

static std::vector<std::wstring> SplitTranslationLines(const std::wstring& source) {
    std::vector<std::wstring> lines;
    std::wstring current;
    for (size_t i = 0; i < source.size(); ++i) {
        const wchar_t ch = source[i];
        if (ch == L'\r' || ch == L'\n') {
            if (ch == L'\r' && i + 1 < source.size() && source[i + 1] == L'\n') ++i;
            while (!current.empty() && std::iswspace(current.back())) current.pop_back();
            size_t first = 0;
            while (first < current.size() && std::iswspace(current[first])) ++first;
            if (first < current.size()) lines.push_back(current.substr(first));
            current.clear();
        } else {
            current.push_back(ch);
        }
    }
    while (!current.empty() && std::iswspace(current.back())) current.pop_back();
    size_t first = 0;
    while (first < current.size() && std::iswspace(current[first])) ++first;
    if (first < current.size()) lines.push_back(current.substr(first));
    if (lines.empty() && !source.empty()) lines.push_back(source);
    return lines;
}

struct TranslationParagraph {
    float left = (std::numeric_limits<float>::max)();
    float top = (std::numeric_limits<float>::max)();
    float right = (std::numeric_limits<float>::lowest)();
    float bottom = (std::numeric_limits<float>::lowest)();
    float lineHeightSum = 0.0f;
    size_t lineCount = 0;
    size_t sourceWeight = 0;
    std::wstring source;
};

static bool IsTranslationBoundary(wchar_t ch) {
    return ch == L'。' || ch == L'！' || ch == L'？' || ch == L'；' ||
           ch == L'!' || ch == L'?' || ch == L';' || ch == L'\n' || ch == L'\r';
}

static size_t FindTranslationCut(const std::wstring& text, size_t ideal,
                                 size_t minimum, size_t maximum) {
    if (minimum >= maximum) return minimum;
    ideal = (std::clamp)(ideal, minimum, maximum);
    const size_t span = maximum - minimum;
    const size_t window = (std::max)(static_cast<size_t>(8), span / 3);
    const size_t begin = ideal > window ? (std::max)(minimum, ideal - window) : minimum;
    const size_t end = (std::min)(maximum, ideal + window);

    size_t best = ideal;
    size_t bestDistance = (std::numeric_limits<size_t>::max)();
    bool foundPunctuation = false;
    for (size_t i = begin; i < end && i < text.size(); ++i) {
        if (!IsTranslationBoundary(text[i])) continue;
        const size_t candidate = i + 1;
        if (candidate < minimum || candidate > maximum) continue;
        const size_t distance = candidate > ideal ? candidate - ideal : ideal - candidate;
        if (!foundPunctuation || distance < bestDistance) {
            foundPunctuation = true;
            bestDistance = distance;
            best = candidate;
        }
    }
    if (foundPunctuation) return best;

    // When no sentence boundary is nearby, prefer a natural word boundary.
    for (size_t i = begin; i < end && i < text.size(); ++i) {
        if (!std::iswspace(text[i])) continue;
        const size_t candidate = i + 1;
        if (candidate < minimum || candidate > maximum) continue;
        const size_t distance = candidate > ideal ? candidate - ideal : ideal - candidate;
        if (distance < bestDistance) {
            bestDistance = distance;
            best = candidate;
        }
    }
    return best;
}

static std::vector<std::wstring> SplitTranslationByWeights(
    const std::wstring& translated, const std::vector<TranslationParagraph>& paragraphs) {
    std::vector<std::wstring> pieces;
    if (paragraphs.empty() || translated.empty()) return pieces;
    if (paragraphs.size() == 1) {
        pieces.push_back(translated);
        return pieces;
    }

    std::wstring flat;
    flat.reserve(translated.size());
    for (wchar_t ch : translated) {
        if (ch == L'\r' || ch == L'\n') {
            if (!flat.empty() && flat.back() != L' ') flat.push_back(L' ');
        } else {
            flat.push_back(ch);
        }
    }
    while (!flat.empty() && std::iswspace(flat.back())) flat.pop_back();
    if (flat.empty()) return pieces;

    size_t totalWeight = 0;
    for (const auto& paragraph : paragraphs)
        totalWeight += (std::max)(static_cast<size_t>(1), paragraph.sourceWeight);
    if (totalWeight == 0) totalWeight = paragraphs.size();

    pieces.reserve(paragraphs.size());
    size_t cursor = 0;
    size_t cumulativeWeight = 0;
    for (size_t i = 0; i < paragraphs.size(); ++i) {
        cumulativeWeight += (std::max)(static_cast<size_t>(1), paragraphs[i].sourceWeight);
        if (i + 1 == paragraphs.size()) {
            pieces.push_back(flat.substr(cursor));
            break;
        }
        const size_t remainingGroups = paragraphs.size() - i - 1;
        const size_t minimum = (std::min)(flat.size(), cursor + 1);
        const size_t maximum = flat.size() > remainingGroups
            ? flat.size() - remainingGroups : flat.size();
        const size_t ideal = static_cast<size_t>(
            (static_cast<long double>(flat.size()) * cumulativeWeight) / totalWeight);
        const size_t cut = FindTranslationCut(flat, ideal, minimum,
            (std::max)(minimum, maximum));
        pieces.push_back(flat.substr(cursor, cut - cursor));
        cursor = cut;
        while (cursor < flat.size() && std::iswspace(flat[cursor])) ++cursor;
    }
    return pieces;
}

static void BuildTranslationOverlays(TranslateState* state) {
    if (!state) return;
    state->overlays.clear();
    if (state->translatedText.empty() || state->recognition.lines.empty()) return;

    const auto& sourceLines = state->recognition.lines;
    std::vector<const WindowsOcrLine*> ordered;
    ordered.reserve(sourceLines.size());
    std::vector<float> lineHeights;
    lineHeights.reserve(sourceLines.size());
    for (const auto& line : sourceLines) {
        if (line.width <= 0.0f || line.height <= 0.0f || line.text.empty()) continue;
        ordered.push_back(&line);
        lineHeights.push_back(line.height);
    }
    if (ordered.empty()) return;

    std::sort(ordered.begin(), ordered.end(), [](const WindowsOcrLine* a, const WindowsOcrLine* b) {
        if (a->y != b->y) return a->y < b->y;
        return a->x < b->x;
    });
    std::sort(lineHeights.begin(), lineHeights.end());
    const float medianLineHeight = lineHeights[lineHeights.size() / 2];
    const float paragraphGap = (std::max)(2.0f, medianLineHeight * 0.80f);

    // Build blocks from nearby OCR rows. A noticeably larger vertical gap
    // starts a new paragraph/list item, preserving the source image layout.
    std::vector<TranslationParagraph> paragraphs;
    const WindowsOcrLine* previousLine = nullptr;
    for (const WindowsOcrLine* line : ordered) {
        bool startParagraph = paragraphs.empty();
        if (previousLine && !paragraphs.empty()) {
            const float verticalGap = line->y - (previousLine->y + previousLine->height);
            const bool reversedFlow = verticalGap < -medianLineHeight * 0.75f;
            const bool paragraphBreak = verticalGap > paragraphGap;
            const bool blockTooTall = paragraphs.back().lineCount >= 8;
            startParagraph = reversedFlow || paragraphBreak || blockTooTall;
        }
        if (startParagraph) paragraphs.emplace_back();

        auto& paragraph = paragraphs.back();
        paragraph.left = (std::min)(paragraph.left, line->x);
        paragraph.top = (std::min)(paragraph.top, line->y);
        paragraph.right = (std::max)(paragraph.right, line->x + line->width);
        paragraph.bottom = (std::max)(paragraph.bottom, line->y + line->height);
        paragraph.lineHeightSum += line->height;
        ++paragraph.lineCount;
        paragraph.sourceWeight += line->text.size();
        if (!paragraph.source.empty()) paragraph.source.push_back(L' ');
        paragraph.source += line->text;
        previousLine = line;
    }

    const auto translatedLines = SplitTranslationLines(state->translatedText);
    std::vector<std::wstring> paragraphTexts;
    if (translatedLines.size() == paragraphs.size()) {
        paragraphTexts = translatedLines;
    } else {
        paragraphTexts = SplitTranslationByWeights(state->translatedText, paragraphs);
    }

    const size_t count = (std::min)(paragraphs.size(), paragraphTexts.size());
    state->overlays.reserve(count);
    for (size_t i = 0; i < count; ++i) {
        const auto& paragraph = paragraphs[i];
        if (paragraphTexts[i].empty() || paragraph.right <= paragraph.left ||
            paragraph.bottom <= paragraph.top) continue;
        TranslationOverlay overlay;
        overlay.x = paragraph.left;
        overlay.y = paragraph.top;
        overlay.width = paragraph.right - paragraph.left;
        overlay.height = paragraph.bottom - paragraph.top;
        overlay.fontReferenceHeight = paragraph.lineCount
            ? paragraph.lineHeightSum / static_cast<float>(paragraph.lineCount)
            : medianLineHeight;
        overlay.text = paragraphTexts[i];
        state->overlays.push_back(std::move(overlay));
    }
}

static void RefreshTranslateTextView(TranslateState* state) {
    if (!state || !state->translatedView) return;
    const std::wstring& visibleText = state->showingOriginal
        ? state->sourceText : state->translatedText;
    SetWindowTextW(state->translatedView, visibleText.c_str());
    if (state->viewModeButton)
        SetWindowTextW(state->viewModeButton, state->showingOriginal ? L"译文" : L"原文");
}

static void SetTranslatedText(TranslateState* state, const std::wstring& text) {
    if (!state) return;
    state->translatedText = text;
    BuildTranslationOverlays(state);
    RefreshTranslateTextView(state);
}

static void DrawTranslationOverlays(Gdiplus::Graphics& graphics, TranslateState* state,
                                    const RECT& imageRect, double scale) {
    if (!state || state->showingOriginal || state->overlays.empty() || scale <= 0.0) return;
    graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
    graphics.SetTextRenderingHint(Gdiplus::TextRenderingHintAntiAliasGridFit);

    const float imageLeft = static_cast<float>(imageRect.left);
    const float imageTop = static_cast<float>(imageRect.top);
    const float imageRight = static_cast<float>(imageRect.right);
    const float imageBottom = static_cast<float>(imageRect.bottom);

    for (size_t index = 0; index < state->overlays.size(); ++index) {
        const auto& item = state->overlays[index];
        if (item.text.empty() || item.width <= 0.0f || item.height <= 0.0f) continue;

        const float originalX = imageLeft + static_cast<float>(item.x * scale);
        const float originalY = imageTop + static_cast<float>(item.y * scale);
        const float originalW = (std::max)(10.0f, static_cast<float>(item.width * scale));
        const float originalH = (std::max)(8.0f, static_cast<float>(item.height * scale));
        if (originalX >= imageRight || originalY >= imageBottom) continue;

        const float referenceLineHeight = (std::max)(6.0f,
            item.fontReferenceHeight > 0.0f
                ? static_cast<float>(item.fontReferenceHeight * scale)
                : originalH);
        // Keep each overlay close to the original paragraph width. If the
        // translation needs extra lines, reduce the font before growing its box.
        const float maxW = (std::min)(imageRight - originalX - 2.0f,
            (std::max)(originalW + 8.0f, originalW * 1.04f));
        float maxH = (std::min)(imageBottom - originalY - 2.0f,
            originalH + referenceLineHeight * 1.15f);
        if (index + 1 < state->overlays.size()) {
            const float nextY = imageTop + static_cast<float>(state->overlays[index + 1].y * scale);
            const float safeHeight = nextY - originalY - 3.0f;
            if (safeHeight > originalH) maxH = (std::min)(maxH, safeHeight);
        }
        if (maxW < 8.0f || maxH < 6.0f) continue;

        // OCR word boxes are slightly taller than the visible glyphs. Use
        // roughly 62% of a source line's height and a conservative 14 px cap.
        float fontSize = (std::clamp)(referenceLineHeight * 0.62f, 6.0f, 14.0f);
        float measuredW = 0.0f;
        float measuredH = 0.0f;
        std::unique_ptr<Gdiplus::Font> fittedFont;
        for (int attempt = 0; attempt < 36; ++attempt) {
            fittedFont = std::make_unique<Gdiplus::Font>(L"Microsoft YaHei UI", fontSize,
                Gdiplus::FontStyleRegular, Gdiplus::UnitPixel);
            Gdiplus::RectF measured{};
            Gdiplus::RectF measureLayout(0.0f, 0.0f,
                (std::max)(6.0f, maxW - 8.0f), 10000.0f);
            graphics.MeasureString(item.text.c_str(), static_cast<INT>(item.text.size()),
                fittedFont.get(), measureLayout, &measured);
            measuredW = measured.Width;
            measuredH = measured.Height;
            if ((measuredW <= maxW - 8.0f && measuredH <= maxH - 4.0f) || fontSize <= 6.0f)
                break;
            fontSize = (std::max)(6.0f, fontSize - 0.5f);
        }
        if (!fittedFont) continue;

        const float areaW = (std::clamp)((std::max)(originalW + 4.0f, measuredW + 8.0f),
            (std::min)(originalW + 4.0f, maxW), maxW);
        const float areaH = (std::clamp)((std::max)(originalH + 3.0f, measuredH + 4.0f),
            (std::min)(originalH + 3.0f, maxH), maxH);
        float boxX = originalX - 2.0f;
        float boxY = originalY - 2.0f;
        boxX = (std::clamp)(boxX, imageLeft + 1.0f,
            (std::max)(imageLeft + 1.0f, imageRight - areaW - 1.0f));
        boxY = (std::clamp)(boxY, imageTop + 1.0f,
            (std::max)(imageTop + 1.0f, imageBottom - areaH - 1.0f));

        Gdiplus::SolidBrush white(Gdiplus::Color(255, 255, 255, 255));
        graphics.FillRectangle(&white, boxX, boxY, areaW, areaH);

        Gdiplus::SolidBrush textBrush(Gdiplus::Color(255, 20, 23, 28));
        Gdiplus::StringFormat format;
        format.SetAlignment(Gdiplus::StringAlignmentNear);
        format.SetLineAlignment(Gdiplus::StringAlignmentNear);
        format.SetTrimming(Gdiplus::StringTrimmingWord);
        Gdiplus::RectF textRect(boxX + 3.0f, boxY + 1.5f,
            (std::max)(1.0f, areaW - 6.0f), (std::max)(1.0f, areaH - 3.0f));
        graphics.DrawString(item.text.c_str(), -1, fittedFont.get(), textRect, &format, &textBrush);
    }
}

static void LayoutTranslateWindow(HWND hwnd, TranslateState* state) {
    if (!state) return;
    RECT rc{}; GetClientRect(hwnd, &rc);
    const int panelLeft = std::max(0, static_cast<int>(rc.right) - TRANSLATE_TEXT_PANEL_WIDTH);
    const int margin = 12;
    const int top = 54;
    const int footer = 76;
    if (state->translatedView) {
        const int viewW = std::max(80, static_cast<int>(rc.right) - panelLeft - margin * 2);
        const int viewH = std::max(60, static_cast<int>(rc.bottom) - top - footer);
        MoveWindow(state->translatedView, panelLeft + margin, top, viewW, viewH, TRUE);
    }
    if (state->status)
        MoveWindow(state->status, panelLeft + margin, static_cast<int>(rc.bottom) - 66,
                   std::max(80, static_cast<int>(rc.right) - panelLeft - margin * 2), 18, TRUE);

    // 设置放在右侧面板顶部，靠近系统标题栏关闭按钮；底部只保留复制和原文/译文切换。
    if (state->settingsButton)
        MoveWindow(state->settingsButton, static_cast<int>(rc.right) - 70, 8, 56, 26, TRUE);
    if (state->viewModeButton)
        MoveWindow(state->viewModeButton, static_cast<int>(rc.right) - 154,
                   static_cast<int>(rc.bottom) - 40, 64, 28, TRUE);
    if (state->copyButton)
        MoveWindow(state->copyButton, static_cast<int>(rc.right) - 84,
                   static_cast<int>(rc.bottom) - 40, 70, 28, TRUE);
}

static void StartTranslation(HWND hwnd, TranslateState* state) {
    if (!state || state->busy) return;
    TranslatorConfig config;
    const bool configLoaded = LoadTranslatorConfig(config);
    if (!configLoaded || config.imageAppId.empty() || config.imageKey.empty()) {
        for (std::wstring* secret : { &config.imageAppId, &config.imageKey }) {
            if (!secret->empty()) SecureZeroMemory(secret->data(), secret->size() * sizeof(wchar_t));
        }
        Store store;
        std::wstring cached;
        if (store.FindTranslationHistory(state->sourceText, L"zh-Hans", cached)) {
            SetTranslatedText(state, cached);
            SetWindowTextW(state->status, L"已使用本地历史译文。");
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        }
        SetWindowTextW(state->status, L"首次使用图片翻译前，请先配置百度图片翻译 APP ID 和 AppKey。");
        OpenTranslatorSettings(hwnd);
        return;
    }

    state->busy = true;
    SetWindowTextW(state->status, L"正在调用百度图片翻译 V1.0，正在获取整图译文……");
    state->translatedImage.reset();
    SetTranslatedText(state, L"");
    InvalidateRect(hwnd, nullptr, FALSE);
    std::vector<BYTE> sourcePng;
    if (!state->image || !BitmapToPng(state->image.get(), sourcePng) || sourcePng.empty()) {
        state->busy = false;
        SetWindowTextW(state->status, L"原图编码失败，无法提交图片翻译。");
        return;
    }
    std::thread([hwnd, config = std::move(config), sourcePng = std::move(sourcePng)]() mutable {
        auto* payload = new (std::nothrow) TranslatePayload();
        if (!payload) {
            if (!sourcePng.empty()) SecureZeroMemory(sourcePng.data(), sourcePng.size());
            if (!config.imageAppId.empty()) SecureZeroMemory(config.imageAppId.data(), config.imageAppId.size() * sizeof(wchar_t));
            if (!config.imageKey.empty()) SecureZeroMemory(config.imageKey.data(), config.imageKey.size() * sizeof(wchar_t));
            return;
        }
        try {
            payload->success = TranslateBaiduImage(config, sourcePng, L"zh-Hans",
                payload->source, payload->translated, payload->translatedImage, payload->error);
        } catch (...) {
            payload->success = false;
            payload->error = L"图片翻译过程发生未处理错误，请重试。";
        }
        if (!sourcePng.empty()) SecureZeroMemory(sourcePng.data(), sourcePng.size());
        if (!config.imageAppId.empty())
            SecureZeroMemory(config.imageAppId.data(), config.imageAppId.size() * sizeof(wchar_t));
        if (!config.imageKey.empty())
            SecureZeroMemory(config.imageKey.data(), config.imageKey.size() * sizeof(wchar_t));
        if (!PostMessageW(hwnd, WM_TRANSLATION_FINISHED, 0, reinterpret_cast<LPARAM>(payload)))
            delete payload;
    }).detach();
}

static LRESULT CALLBACK TranslateResultWndProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam) {
    auto* state = reinterpret_cast<TranslateState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    switch (message) {
    case WM_NCCREATE: {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        return TRUE;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_CREATE: {
        state = reinterpret_cast<TranslateState*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
        const HINSTANCE instance = GetModuleHandleW(nullptr);
        state->textFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        state->translatedView = CreateWindowExW(WS_EX_CLIENTEDGE, L"EDIT", L"",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_VSCROLL |
            ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY | ES_NOHIDESEL,
            0, 0, 100, 100, hwnd, nullptr, instance, nullptr);
        state->status = CreateWindowExW(0, L"STATIC", L"正在准备图片翻译……",
            WS_CHILD | WS_VISIBLE | SS_LEFT, 0, 0, 100, 20, hwnd, nullptr, instance, nullptr);
        state->copyButton = CreateWindowExW(0, L"BUTTON", L"复制",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 70, 28,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(TR_COPY)), instance, nullptr);
        state->viewModeButton = CreateWindowExW(0, L"BUTTON", L"原文",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 64, 28,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(TR_TOGGLE_SOURCE)), instance, nullptr);
        state->settingsButton = CreateWindowExW(0, L"BUTTON", L"设置",
            WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON, 0, 0, 56, 26,
            hwnd, reinterpret_cast<HMENU>(static_cast<INT_PTR>(TR_SETTINGS)), instance, nullptr);
        HFONT controlFont = state->textFont
            ? state->textFont
            : reinterpret_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        for (HWND control : { state->translatedView, state->status, state->copyButton,
                              state->viewModeButton, state->settingsButton }) {
            if (control) SendMessageW(control, WM_SETFONT,
                reinterpret_cast<WPARAM>(controlFont), TRUE);
        }
        SendMessageW(state->translatedView, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(8, 8));
        LayoutTranslateWindow(hwnd, state);
        return 0;
    }
    case WM_PAINT: {
        PAINTSTRUCT ps{};
        HDC dc = BeginPaint(hwnd, &ps);
        RECT rc{}; GetClientRect(hwnd, &rc);
        const int panelLeft = std::max(0, static_cast<int>(rc.right) - TRANSLATE_TEXT_PANEL_WIDTH);
        HBRUSH imageBackground = CreateSolidBrush(RGB(238, 241, 246));
        RECT imageArea{ 0, 0, panelLeft, rc.bottom };
        FillRect(dc, &imageArea, imageBackground);
        DeleteObject(imageBackground);
        HBRUSH panelBackground = CreateSolidBrush(RGB(255, 255, 255));
        RECT panel{ panelLeft, 0, rc.right, rc.bottom };
        FillRect(dc, &panel, panelBackground);
        DeleteObject(panelBackground);

        if (state && state->image && state->image->GetLastStatus() == Gdiplus::Ok) {
            double scale = 1.0;
            const RECT imageRect = OcrImageRect(hwnd, state->recognition, scale, TRANSLATE_TEXT_PANEL_WIDTH);
            Gdiplus::Graphics graphics(dc);
            graphics.SetInterpolationMode(Gdiplus::InterpolationModeHighQualityBicubic);
            graphics.SetSmoothingMode(Gdiplus::SmoothingModeAntiAlias);
            graphics.SetPixelOffsetMode(Gdiplus::PixelOffsetModeHighQuality);
            Gdiplus::Bitmap* displayImage = (!state->showingOriginal && state->translatedImage)
                ? state->translatedImage.get() : state->image.get();
            graphics.DrawImage(displayImage,
                Gdiplus::Rect(imageRect.left, imageRect.top,
                    imageRect.right - imageRect.left, imageRect.bottom - imageRect.top),
                0, 0, static_cast<INT>(displayImage->GetWidth()),
                static_cast<INT>(displayImage->GetHeight()), Gdiplus::UnitPixel);
            Gdiplus::Pen imageBorder(Gdiplus::Color(255, 190, 197, 207), 1.0f);
            graphics.DrawRectangle(&imageBorder,
                static_cast<INT>(imageRect.left), static_cast<INT>(imageRect.top),
                static_cast<INT>(imageRect.right - imageRect.left - 1),
                static_cast<INT>(imageRect.bottom - imageRect.top - 1));
        }

        HPEN separator = CreatePen(PS_SOLID, 1, RGB(225, 229, 235));
        HGDIOBJ oldPen = SelectObject(dc, separator);
        MoveToEx(dc, panelLeft, 0, nullptr); LineTo(dc, panelLeft, rc.bottom);
        SelectObject(dc, oldPen); DeleteObject(separator);
        SetBkMode(dc, TRANSPARENT);
        HFONT titleFont = static_cast<HFONT>(GetStockObject(DEFAULT_GUI_FONT));
        HGDIOBJ oldFont = SelectObject(dc, titleFont);
        SetTextColor(dc, RGB(38, 45, 58));
        RECT title{ panelLeft + 14, 11, rc.right - 82, 31 };
        const wchar_t* titleText = state && state->showingOriginal
            ? L"识别文本（原文）" : L"识别文本（简体中文译文）";
        DrawTextW(dc, titleText, -1, &title, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SetTextColor(dc, RGB(135, 144, 158));
        RECT hint{ panelLeft + 14, 35, rc.right - 82, 51 };
        const wchar_t* hintText = state && state->showingOriginal
            ? L"图片显示原始文字；点击“译文”恢复覆盖结果"
            : L"图片文字已按原位置覆盖显示；点击“原文”查看原图";
        DrawTextW(dc, hintText, -1, &hint, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
        SelectObject(dc, oldFont);
        EndPaint(hwnd, &ps);
        return 0;
    }
    case WM_SIZE:
        LayoutTranslateWindow(hwnd, state);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    case WM_COMMAND:
        switch (LOWORD(wParam)) {
        case TR_TOGGLE_SOURCE:
            if (state) {
                state->showingOriginal = !state->showingOriginal;
                RefreshTranslateTextView(state);
                SetWindowTextW(state->status, state->showingOriginal
                    ? L"正在显示原文；点击“译文”可恢复图片翻译结果。"
                    : L"正在显示简体中文译文；点击“原文”可查看原图文字。");
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case TR_COPY: {
            if (!state) return 0;
            const std::wstring& visibleText = state->showingOriginal
                ? state->sourceText : state->translatedText;
            if (!CopyStringToClipboard(hwnd, visibleText))
                MessageBoxW(hwnd, L"当前显示内容为空或复制失败。", L"图片翻译", MB_ICONINFORMATION);
            return 0;
        }
        case TR_SETTINGS: OpenTranslatorSettings(hwnd); return 0;
        }
        break;
    case WM_TRANSLATOR_CONFIG_SAVED:
        StartTranslation(hwnd, state);
        return 0;
    case WM_TRANSLATION_FINISHED: {
        std::unique_ptr<TranslatePayload> payload(reinterpret_cast<TranslatePayload*>(lParam));
        if (!state || !payload) return 0;
        state->busy = false;
        if (payload->success) {
            if (!payload->source.empty()) state->sourceText = payload->source;
            state->translatedImage.reset();
            if (!payload->translatedImage.empty()) {
                state->translatedImage = BitmapFromPng(payload->translatedImage);
                if (!state->translatedImage || state->translatedImage->GetLastStatus() != Gdiplus::Ok) {
                    state->translatedImage.reset();
                }
            }
            SetTranslatedText(state, payload->translated);
            if (state->translatedImage) {
                SetWindowTextW(state->status, L"百度图片翻译完成：已采用接口返回的整图回填结果。");
            } else {
                SetWindowTextW(state->status, L"图片翻译已完成；接口未返回整图回填图，右侧已显示译文。");
            }
            Store store;
            store.AddTranslationHistory(state->sourceText, state->translatedText, L"zh-Hans");
        } else {
            Store store;
            std::wstring cached;
            if (store.FindTranslationHistory(state->sourceText, L"zh-Hans", cached)) {
                SetTranslatedText(state, cached);
                SetWindowTextW(state->status, L"联网翻译失败，已使用本地历史译文。");
            } else {
                std::wstring status = L"图片翻译失败：" + payload->error;
                SetWindowTextW(state->status, status.c_str());
            }
        }
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }
    case WM_CLOSE:
        if (state && state->busy) {
            MessageBoxW(hwnd, L"翻译请求正在进行，请等请求完成后再关闭窗口。", L"图片翻译", MB_ICONINFORMATION);
            return 0;
        }
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (state) {
            if (state->textFont) DeleteObject(state->textFont);
            delete state;
        }
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, 0);
        return 0;
    }
    return DefWindowProcW(hwnd, message, wParam, lParam);
}
} // namespace

void OpenOcrTool(HWND owner, const std::vector<BYTE>& png) {
    if (png.empty()) {
        MessageBoxW(owner, L"当前图片数据为空，无法识别。", L"文字识别", MB_OK | MB_ICONINFORMATION);
        return;
    }

    // 先显示窗口和原图，再在后台线程调用 Windows 系统 OCR，避免识别阻塞界面。
    auto sourceBitmap = BitmapFromPng(png);
    if (!sourceBitmap || sourceBitmap->GetLastStatus() != Gdiplus::Ok) {
        MessageBoxW(owner, L"无法读取待识别 PNG 图片。", L"文字识别", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!EnsureWindowClass(OCR_RESULT_CLASS, OcrResultWndProc)) {
        MessageBoxW(owner, L"无法创建 OCR 结果窗口。", L"文字识别", MB_OK | MB_ICONWARNING);
        return;
    }

    auto* state = new (std::nothrow) OcrResultState();
    if (!state) return;
    state->image = std::move(sourceBitmap);
    state->originalPng = png;
    state->result.imageWidth = state->image->GetWidth();
    state->result.imageHeight = state->image->GetHeight();

    RECT work{};
    HMONITOR monitor = owner && IsWindow(owner)
        ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
        : MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    if (monitor && GetMonitorInfoW(monitor, &monitorInfo)) work = monitorInfo.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    const int workWidth = std::max(640, static_cast<int>(work.right - work.left));
    const int workHeight = std::max(420, static_cast<int>(work.bottom - work.top));
    const int maxClientWidth = std::max(520, std::min(1440, workWidth - 40));
    const int maxClientHeight = std::max(320, std::min(900, workHeight - 110));
    const double sourceWidth = std::max<uint32_t>(1, state->result.imageWidth);
    const double sourceHeight = std::max<uint32_t>(1, state->result.imageHeight);
    const int maxImageWidth = std::max(160, maxClientWidth - OCR_TEXT_PANEL_WIDTH - 36);
    const int maxImageHeight = std::max(140, maxClientHeight - 36);
    const double displayScale = std::min(static_cast<double>(maxImageWidth) / sourceWidth,
                                         static_cast<double>(maxImageHeight) / sourceHeight);
    const int displayWidth = std::max(1, static_cast<int>(std::lround(sourceWidth * displayScale)));
    const int displayHeight = std::max(1, static_cast<int>(std::lround(sourceHeight * displayScale)));
    const int clientWidth = displayWidth + 36 + OCR_TEXT_PANEL_WIDTH;
    const int clientHeight = displayHeight + 36;
    const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    const DWORD exStyle = WS_EX_APPWINDOW;
    RECT outer{ 0, 0, clientWidth, clientHeight };
    AdjustWindowRectEx(&outer, style, FALSE, exStyle);
    const int windowWidth = outer.right - outer.left;
    const int windowHeight = outer.bottom - outer.top;
    int x = work.left + (static_cast<int>(work.right - work.left) - windowWidth) / 2;
    int y = work.top + (static_cast<int>(work.bottom - work.top) - windowHeight) / 2;
    x = std::clamp(x, static_cast<int>(work.left),
        std::max(static_cast<int>(work.left), static_cast<int>(work.right) - windowWidth));
    y = std::clamp(y, static_cast<int>(work.top),
        std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - windowHeight));

    HWND dialog = CreateWindowExW(exStyle, OCR_RESULT_CLASS, L"图片文字识别 · Windows 系统 OCR",
        style, x, y, windowWidth, windowHeight, owner, nullptr, GetModuleHandleW(nullptr), state);
    if (!dialog) {
        delete state;
        MessageBoxW(owner, L"无法打开 OCR 结果窗口。", L"文字识别", MB_OK | MB_ICONWARNING);
        return;
    }
    if (!CreateOcrTextControl(dialog, state)) {
        DestroyWindow(dialog);
        MessageBoxW(owner, L"无法创建右侧识别文本区域。", L"文字识别", MB_OK | MB_ICONWARNING);
        return;
    }
    SetWindowTextW(state->textView, L"正在识别图片文字，请稍候…");
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    SetForegroundWindow(dialog);

    StartOcrBackground(dialog, state);
}

void OpenTranslateTool(HWND owner, const std::vector<BYTE>& png) {
    if (png.empty()) {
        MessageBoxW(owner, L"当前图片数据为空，无法翻译。", L"图片翻译", MB_ICONINFORMATION);
        return;
    }

    // 图片翻译 V1.0 自带 OCR，不再依赖本地 OCR 先行识别，避免识别不全导致无法翻译。
    WindowsOcrResult recognized;
    auto sourceBitmap = BitmapFromPng(png);
    if (!sourceBitmap || sourceBitmap->GetLastStatus() != Gdiplus::Ok) {
        MessageBoxW(owner, L"无法读取待翻译图片。", L"图片翻译", MB_OK | MB_ICONWARNING);
        return;
    }
    recognized.imageWidth = sourceBitmap->GetWidth();
    recognized.imageHeight = sourceBitmap->GetHeight();
    if (!EnsureWindowClass(TRANSLATE_RESULT_CLASS, TranslateResultWndProc)) {
        MessageBoxW(owner, L"无法创建图片翻译结果窗口。", L"图片翻译", MB_OK | MB_ICONWARNING);
        return;
    }

    auto* state = new (std::nothrow) TranslateState();
    if (!state) return;
    state->sourceText = recognized.text;
    state->recognition = std::move(recognized);
    state->image = std::move(sourceBitmap);
    if (!state->image || state->image->GetLastStatus() != Gdiplus::Ok) {
        delete state;
        MessageBoxW(owner, L"无法加载原图进行图片翻译。", L"图片翻译", MB_OK | MB_ICONWARNING);
        return;
    }

    RECT work{};
    HMONITOR monitor = owner && IsWindow(owner)
        ? MonitorFromWindow(owner, MONITOR_DEFAULTTONEAREST)
        : MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO monitorInfo{ sizeof(monitorInfo) };
    if (monitor && GetMonitorInfoW(monitor, &monitorInfo)) work = monitorInfo.rcWork;
    else SystemParametersInfoW(SPI_GETWORKAREA, 0, &work, 0);

    const int workWidth = std::max(640, static_cast<int>(work.right - work.left));
    const int workHeight = std::max(420, static_cast<int>(work.bottom - work.top));
    const int maxClientWidth = std::max(520, std::min(1440, workWidth - 40));
    const int maxClientHeight = std::max(320, std::min(900, workHeight - 110));
    const double sourceWidth = std::max<uint32_t>(1, state->recognition.imageWidth);
    const double sourceHeight = std::max<uint32_t>(1, state->recognition.imageHeight);
    const int maxImageWidth = std::max(160, maxClientWidth - TRANSLATE_TEXT_PANEL_WIDTH - 36);
    const int maxImageHeight = std::max(140, maxClientHeight - 36);
    const double displayScale = std::min(
        static_cast<double>(maxImageWidth) / sourceWidth,
        static_cast<double>(maxImageHeight) / sourceHeight);
    const int displayWidth = std::max(1, static_cast<int>(std::lround(sourceWidth * displayScale)));
    const int displayHeight = std::max(1, static_cast<int>(std::lround(sourceHeight * displayScale)));
    const int clientWidth = displayWidth + 36 + TRANSLATE_TEXT_PANEL_WIDTH;
    const int clientHeight = displayHeight + 36;

    const DWORD style = WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN;
    const DWORD exStyle = WS_EX_APPWINDOW;
    RECT outer{ 0, 0, clientWidth, clientHeight };
    AdjustWindowRectEx(&outer, style, FALSE, exStyle);
    const int windowWidth = outer.right - outer.left;
    const int windowHeight = outer.bottom - outer.top;
    int x = work.left + (static_cast<int>(work.right - work.left) - windowWidth) / 2;
    int y = work.top + (static_cast<int>(work.bottom - work.top) - windowHeight) / 2;
    x = std::clamp(x, static_cast<int>(work.left),
        std::max(static_cast<int>(work.left), static_cast<int>(work.right) - windowWidth));
    y = std::clamp(y, static_cast<int>(work.top),
        std::max(static_cast<int>(work.top), static_cast<int>(work.bottom) - windowHeight));

    HWND dialog = CreateWindowExW(exStyle,
        TRANSLATE_RESULT_CLASS, L"百度图片翻译",
        style,
        x, y, windowWidth, windowHeight, owner, nullptr, GetModuleHandleW(nullptr), state);
    if (!dialog) {
        delete state;
        MessageBoxW(owner, L"无法打开图片翻译结果窗口。", L"图片翻译", MB_OK | MB_ICONWARNING);
        return;
    }
    ShowWindow(dialog, SW_SHOW);
    UpdateWindow(dialog);
    SetForegroundWindow(dialog);
    StartTranslation(dialog, state);
}
