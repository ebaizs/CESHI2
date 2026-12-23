
#include "editor.h"
#include "shortcuts.h"
#include "text_services.h"
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <commctrl.h>

using namespace Gdiplus;
static constexpr wchar_t EDITOR_CLASS[]=L"LinuoNativeAnnotationEditor";
static constexpr wchar_t CANVAS_CLASS[]=L"LinuoNativeAnnotationCanvas";
static HFONT g_editorFont=nullptr,g_editorFontBold=nullptr,g_editorFontSmall=nullptr;

// 标记界面配色：跟随主程序主题，在浅色/深色之间切换。
static bool g_editorDark = false;
static std::vector<HWND> g_editorWindows;
static HBRUSH g_editorBgBrush = nullptr;
static HBRUSH g_editorCardBrush = nullptr;
static COLORREF kUiBg       = RGB(250,251,253);
static COLORREF kUiCard     = RGB(255,255,255);
static COLORREF kUiLine     = RGB(228,232,240);
static COLORREF kUiLineSoft = RGB(238,242,248);
static COLORREF kUiText     = RGB(24,31,45);
static COLORREF kUiSub      = RGB(138,148,166);
static COLORREF kUiLabel    = RGB(112,124,142);
static COLORREF kUiAccent   = RGB(58,113,246);
static COLORREF kUiAccentSoft = RGB(232,240,255);
static COLORREF kUiHover    = RGB(244,247,252);
static COLORREF kUiDanger   = RGB(196,84,84);
static COLORREF kUiCanvasBg = RGB(243,246,250);
static constexpr int  kBottomBarH = 112;

static void RebuildEditorThemeBrushes() {
    if (g_editorBgBrush) DeleteObject(g_editorBgBrush);
    if (g_editorCardBrush) DeleteObject(g_editorCardBrush);
    g_editorBgBrush = CreateSolidBrush(kUiBg);
    g_editorCardBrush = CreateSolidBrush(kUiCard);
}

void SetCaptureEditorTheme(bool darkMode) {
    g_editorDark = darkMode;
    if (g_editorDark) {
        // 与主程序 PAL_DARK 保持一致的深色层级。
        kUiBg        = RGB(22,26,35);
        kUiCard      = RGB(30,34,44);
        kUiLine      = RGB(45,52,67);
        kUiLineSoft  = RGB(39,46,60);
        kUiText      = RGB(236,240,248);
        kUiSub       = RGB(141,151,170);
        kUiLabel     = RGB(158,168,188);
        kUiAccent    = RGB(79,140,255);
        kUiAccentSoft= RGB(35,49,75);
        kUiHover     = RGB(39,46,60);
        kUiDanger    = RGB(235,110,118);
        kUiCanvasBg  = RGB(17,20,27);
    } else {
        kUiBg        = RGB(250,251,253);
        kUiCard      = RGB(255,255,255);
        kUiLine      = RGB(228,232,240);
        kUiLineSoft  = RGB(238,242,248);
        kUiText      = RGB(24,31,45);
        kUiSub       = RGB(138,148,166);
        kUiLabel     = RGB(112,124,142);
        kUiAccent    = RGB(58,113,246);
        kUiAccentSoft= RGB(232,240,255);
        kUiHover     = RGB(244,247,252);
        kUiDanger    = RGB(196,84,84);
        kUiCanvasBg  = RGB(243,246,250);
    }
    RebuildEditorThemeBrushes();
    for (HWND editor : g_editorWindows) {
        if (IsWindow(editor)) {
            RedrawWindow(editor, nullptr, nullptr,
                         RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN | RDW_UPDATENOW);
        }
    }
}

enum { T_SELECT=0,T_PEN=1,T_RECT=2,T_ELLIPSE=3,T_CIRCLE=4,T_TEXT=5,T_DOODLE=6,T_ARROW=7,T_CROP=8,T_LENGTH=9,T_NUMBER=10,T_MOSAIC=11,T_HIGHLIGHT=12 };
enum {
    C_SELECT=501,C_PEN,C_RECT,C_ELLIPSE,C_CIRCLE,C_TEXT,C_DOODLE,C_ARROW,C_LENGTH,C_NUMBER,C_MOSAIC,
    C_RED,C_YELLOW,C_BLUE,C_GREEN,C_BLACK,C_PURPLE,
    C_WIDTH7,C_WIDTH4,C_WIDTH2,C_SOLID,C_DASH,C_DOT,C_FONT36,C_FONT26,C_FONT18,
    C_MOSAIC8,C_MOSAIC12,C_MOSAIC18,
    C_UNDO,C_REDO,C_DELETE,C_CLEAR,C_LONG,C_SAVE,C_CANCEL,C_TEXTINPUT,C_CROP,C_PROPPANEL,C_OCR,C_TRANSLATE,
    C_HIGHLIGHT,C_HL_WIDTH8,C_HL_WIDTH11,C_HL_WIDTH14,C_HL_OP30,C_HL_OP45,C_HL_OP60,
    C_NUM_ALPHA,C_NUM_DIGIT,C_NUM_CIRCLE,C_NUM_SQUARE,C_NUM_NONE,
    C_TXBG_NONE,C_TXBG_WHITE,C_TXBG_BLUE,C_TXBG_YELLOW,C_TXBG_RED,C_TXBG_GRAY,
    C_TEXT_NORMAL,C_TEXT_BOLD,C_TEXT_ITALIC,C_TEXT_BORDER,C_TEXT_STRIKE
};

struct Mark {
    int type=T_PEN;
    std::vector<PointF> pts;
    Color color=Color(255,229,57,53);
    float width=4;
    int style=0;
    float font=26;
    std::wstring text;
    int opacity=45;          // 荧光笔透明度百分比
    int numberMode=1;        // 0=A-Z，1=1-20
    int numberBorder=0;      // 0=圆圈，1=方框，2=无框
    int textBackground=0;    // -1无背景，0白、1蓝、2黄、3红、4灰（半透明）
    bool textBold=false;
    bool textItalic=false;
    bool textBorder=false;
    bool textStrike=false;
};

struct EditorHistoryAction {
    enum Kind { MarkAdded, CanvasState } kind = MarkAdded;
    Mark mark;
    // CanvasState stores the bitmap and mark coordinates before a raster edit such as crop or mosaic.
    std::vector<BYTE> basePng;
    std::vector<Mark> marks;
};

struct EditorState {
    HWND hwnd=nullptr,canvas=nullptr,owner=nullptr,textEdit=nullptr;
    int64_t recordId=0; std::wstring recordLabel=L"截屏记录";
    RECT sourceRect{}; bool hasRect=false;
    std::vector<BYTE> bytes;
    std::unique_ptr<Bitmap> base;
    std::vector<Mark> marks;
    std::vector<EditorHistoryAction> undoActions;
    std::vector<EditorHistoryAction> redoActions;
    int selected=-1,tool=T_SELECT;
    int mosaicCell=12;
    int highlightWidth=11, highlightOpacity=45;
    int numberMode=1, numberBorder=0;
    int textBackground=0;
    bool textBold=false,textItalic=false,textBorder=false,textStrike=false;
    bool drawing=false,moving=false;
    bool showPropertyPreview=false; // 调整属性时在画布右上角显示效果预览，开始绘制后隐藏
    bool textPlaceholder=false; // 文字输入框当前显示的是提示文字，而不是实际标注内容
    PointF start{},last{}; Mark draft;
    Color color=Color(255,229,57,53);
    float width=4,font=26; int style=0;
    float scale=1, viewZoom=1.0f, panX=0.0f, panY=0.0f; RECT dest{};
    bool panning=false; POINT panStart{}; float panBaseX=0,panBaseY=0;
    // Persistent off-screen surface: all mouse-move redraws happen here, then one BitBlt is presented.
    HDC backDC=nullptr; HBITMAP backBmp=nullptr; HGDIOBJ oldBackBmp=nullptr;
    int backW=0,backH=0;
    int barSepX=0;
    HWND textPopup=nullptr;
    bool pendingTextPopup=false;
    int pendingTextMark=-1;
    POINT pendingTextPoint{};
};

// 标准化文本换行：内部统一使用 LF，供 GDI+ 正确计算和绘制多行文本。
static std::wstring NormalizeTextNewlines(const std::wstring& value){
    std::wstring out;
    out.reserve(value.size());
    for(size_t i=0;i<value.size();++i){
        if(value[i]==L'\r'){
            if(i+1<value.size()&&value[i+1]==L'\n')++i;
            out.push_back(L'\n');
        }else{
            out.push_back(value[i]);
        }
    }
    return out;
}

// 长度标记始终单行：把粘贴或旧数据中的换行替换为空格。
static std::wstring NormalizeSingleLineText(const std::wstring& value){
    std::wstring out;
    out.reserve(value.size());
    bool pendingSpace=false;
    for(wchar_t ch:value){
        if(ch==L'\r'||ch==L'\n'){
            pendingSpace=true;
            continue;
        }
        if(pendingSpace){
            if(!out.empty()&&out.back()!=L' ')out.push_back(L' ');
            pendingSpace=false;
        }
        out.push_back(ch);
    }
    if(pendingSpace&&!out.empty()&&out.back()!=L' ')out.push_back(L' ');
    return out;
}

// 将内部 LF 转换为 Windows EDIT 多行控件使用的 CRLF。
static std::wstring ToEditNewlines(const std::wstring& value){
    std::wstring out;
    out.reserve(value.size()+8);
    for(wchar_t ch:value){
        if(ch==L'\n')out+=L"\r\n";
        else if(ch!=L'\r')out.push_back(ch);
    }
    return out;
}

static int ActiveTextPropertyType(const EditorState* s){
    if(!s)return -1;
    if(s->tool==T_SELECT&&s->selected>=0&&s->selected<(int)s->marks.size())
        return s->marks[s->selected].type;
    return s->tool;
}

static EditorState* Get(HWND h){return (EditorState*)GetWindowLongPtrW(h,GWLP_USERDATA);}

static void PushHistoryAction(EditorState* s, EditorHistoryAction action) {
    if (!s) return;
    s->undoActions.push_back(std::move(action));
    if (s->undoActions.size() > 80) s->undoActions.erase(s->undoActions.begin());
    s->redoActions.clear();
}
static void RecordAddedMark(EditorState* s, const Mark& mark) {
    EditorHistoryAction action;
    action.kind = EditorHistoryAction::MarkAdded;
    action.mark = mark;
    PushHistoryAction(s, std::move(action));
}
static bool CaptureCanvasState(EditorState* s, EditorHistoryAction& action) {
    if (!s || !s->base) return false;
    action.kind = EditorHistoryAction::CanvasState;
    action.marks = s->marks;
    return BitmapToPng(s->base.get(), action.basePng) && !action.basePng.empty();
}
// 将框选区域按像素块平均颜色进行马赛克处理；底图以新位图写入，便于完整撤销/重做。
static bool ApplyMosaicRegion(EditorState* s, PointF a, PointF b) {
    if (!s || !s->base) return false;
    const int imageW = (int)s->base->GetWidth();
    const int imageH = (int)s->base->GetHeight();
    const int left = std::clamp((int)floorf(std::min(a.X, b.X)), 0, imageW);
    const int top = std::clamp((int)floorf(std::min(a.Y, b.Y)), 0, imageH);
    const int right = std::clamp((int)ceilf(std::max(a.X, b.X)), 0, imageW);
    const int bottom = std::clamp((int)ceilf(std::max(a.Y, b.Y)), 0, imageH);
    if (right - left < 5 || bottom - top < 5) return false;

    EditorHistoryAction undoState;
    if (!CaptureCanvasState(s, undoState)) return false;

    std::unique_ptr<Bitmap> pixelated;
    try {
        pixelated.reset(new Bitmap(imageW, imageH, PixelFormat32bppARGB));
    } catch (...) { return false; }
    if (!pixelated || pixelated->GetLastStatus() != Ok) return false;

    {
        Graphics copy(pixelated.get());
        copy.SetCompositingMode(CompositingModeSourceCopy);
        copy.SetInterpolationMode(InterpolationModeHighQualityBicubic);
        copy.DrawImage(s->base.get(), 0, 0, imageW, imageH);
    }

    BitmapData data{};
    Rect lockRect(0, 0, imageW, imageH);
    if (pixelated->LockBits(&lockRect, ImageLockModeRead | ImageLockModeWrite,
                            PixelFormat32bppARGB, &data) != Ok) return false;

    const int cell = std::clamp(s->mosaicCell, 5, 32);
    for (int by = top; by < bottom; by += cell) {
        const int ey = std::min(bottom, by + cell);
        for (int bx = left; bx < right; bx += cell) {
            const int ex = std::min(right, bx + cell);
            unsigned long long sumB = 0, sumG = 0, sumR = 0, sumA = 0;
            unsigned long long count = 0;
            for (int y = by; y < ey; ++y) {
                BYTE* row = (BYTE*)data.Scan0 + (LONG_PTR)y * data.Stride;
                for (int x = bx; x < ex; ++x) {
                    BYTE* px = row + (LONG_PTR)x * 4;
                    sumB += px[0]; sumG += px[1]; sumR += px[2]; sumA += px[3]; ++count;
                }
            }
            if (!count) continue;
            const BYTE avgB = (BYTE)(sumB / count);
            const BYTE avgG = (BYTE)(sumG / count);
            const BYTE avgR = (BYTE)(sumR / count);
            const BYTE avgA = (BYTE)(sumA / count);
            for (int y = by; y < ey; ++y) {
                BYTE* row = (BYTE*)data.Scan0 + (LONG_PTR)y * data.Stride;
                for (int x = bx; x < ex; ++x) {
                    BYTE* px = row + (LONG_PTR)x * 4;
                    px[0] = avgB; px[1] = avgG; px[2] = avgR; px[3] = avgA;
                }
            }
        }
    }
    pixelated->UnlockBits(&data);

    s->base = std::move(pixelated);
    PushHistoryAction(s, std::move(undoState));
    s->selected = -1;
    if (s->canvas) InvalidateRect(s->canvas, nullptr, FALSE);
    return true;
}
static void UndoEditor(EditorState* s) {
    if (!s || s->undoActions.empty()) return;
    EditorHistoryAction action = std::move(s->undoActions.back());
    s->undoActions.pop_back();
    if (action.kind == EditorHistoryAction::MarkAdded) {
        if (!s->marks.empty()) s->marks.pop_back();
        s->redoActions.push_back(std::move(action));
    } else {
        auto restored = BitmapFromPng(action.basePng);
        if (!restored) { s->undoActions.push_back(std::move(action)); return; }
        EditorHistoryAction redoState;
        if (!CaptureCanvasState(s, redoState)) { s->undoActions.push_back(std::move(action)); return; }
        s->base = std::move(restored);
        s->marks = std::move(action.marks);
        s->redoActions.push_back(std::move(redoState));
        s->viewZoom = 1.0f; s->panX = s->panY = 0.0f;
    }
    s->selected = -1;
    if (s->canvas) InvalidateRect(s->canvas, nullptr, FALSE);
}
static void RedoEditor(EditorState* s) {
    if (!s || s->redoActions.empty()) return;
    EditorHistoryAction action = std::move(s->redoActions.back());
    s->redoActions.pop_back();
    if (action.kind == EditorHistoryAction::MarkAdded) {
        s->marks.push_back(action.mark);
        s->undoActions.push_back(std::move(action));
    } else {
        auto restored = BitmapFromPng(action.basePng);
        if (!restored) { s->redoActions.push_back(std::move(action)); return; }
        EditorHistoryAction undoState;
        if (!CaptureCanvasState(s, undoState)) { s->redoActions.push_back(std::move(action)); return; }
        s->base = std::move(restored);
        s->marks = std::move(action.marks);
        s->undoActions.push_back(std::move(undoState));
        s->viewZoom = 1.0f; s->panX = s->panY = 0.0f;
    }
    s->selected = -1;
    if (s->canvas) InvalidateRect(s->canvas, nullptr, FALSE);
}

// OCR reads the current canvas bitmap, not the original imported bytes. This also
// lets the user crop a region first and then recognize only the visible crop.
static void OpenOcrForCurrentCanvas(EditorState* s, HWND owner){
    if(!s){OpenOcrTool(owner,{});return;}
    std::vector<BYTE> currentPng;
    if(s->base && BitmapToPng(s->base.get(),currentPng) && !currentPng.empty()){
        OpenOcrTool(owner,currentPng);
    }else{
        OpenOcrTool(owner,s->bytes);
    }
}

static void OpenTranslateForCurrentCanvas(EditorState* s, HWND owner){
    if(!s){OpenTranslateTool(owner,{});return;}
    std::vector<BYTE> currentPng;
    if(s->base && BitmapToPng(s->base.get(),currentPng) && !currentPng.empty()){
        OpenTranslateTool(owner,currentPng);
    }else{
        OpenTranslateTool(owner,s->bytes);
    }
}

// 编辑器工具快捷键。文字输入框获得焦点时，单字母工具快捷键增加 Ctrl+Shift+字母的
// 触发方式，避开 Ctrl+C/X/A 等常用文本编辑快捷键；原快捷键在画布获得焦点时不变。
static void SelectTool(EditorState* s,int t);
static const wchar_t* MatchEditorToolShortcut(UINT vk,bool ctrl,bool shift,bool alt,bool textEntry){
    static const wchar_t* actions[]={L"Select",L"Crop",L"Pen",L"Rect",L"Ellipse",L"Circle",L"Text",L"Doodle",L"Arrow"};
    // 正在文字编辑框中输入时，未带修饰键的字母/空格优先作为正文，不触发工具切换。
    if(textEntry&&!ctrl&&!shift&&!alt)return nullptr;
    for(const wchar_t* action:actions){
        if(MatchShortcut(action,vk,ctrl,shift,alt))return action;
        // 默认工具快捷键多为单键；在文字输入框内按 Ctrl+Shift+原快捷键切换，避免占用复制/剪切/全选。
        if(textEntry&&ctrl&&shift&&!alt&&MatchShortcut(action,vk,false,false,false))return action;
    }
    return nullptr;
}
static bool DispatchEditorToolShortcut(EditorState* s,const wchar_t* action){
    if(!s||!action||!s->canvas||!IsWindow(s->canvas))return false;
    int tool=-1;
    if(_wcsicmp(action,L"Select")==0)tool=T_SELECT;
    else if(_wcsicmp(action,L"Crop")==0)tool=T_CROP;
    else if(_wcsicmp(action,L"Pen")==0)tool=T_PEN;
    else if(_wcsicmp(action,L"Rect")==0)tool=T_RECT;
    else if(_wcsicmp(action,L"Ellipse")==0)tool=T_ELLIPSE;
    else if(_wcsicmp(action,L"Circle")==0)tool=T_CIRCLE;
    else if(_wcsicmp(action,L"Text")==0)tool=T_TEXT;
    else if(_wcsicmp(action,L"Doodle")==0)tool=T_DOODLE;
    else if(_wcsicmp(action,L"Arrow")==0)tool=T_ARROW;
    if(tool<0)return false;
    SelectTool(s,tool);
    SetFocus(s->canvas);
    return true;
}

// 新增文字/长度标记后，在落点附近弹出独立编辑框；不再要求预先填写共享文字框。
static constexpr int ID_MARK_TEXT_EDIT = 6101;
static constexpr int ID_MARK_TEXT_OK = 6102;
static constexpr int ID_MARK_TEXT_CANCEL = 6103;
struct MarkTextPopupContext {
    EditorState* editor=nullptr;
    HWND edit=nullptr;
    int markIndex=-1;
};
static LRESULT CALLBACK MarkTextEditProc(HWND hwnd,UINT msg,WPARAM w,LPARAM l,UINT_PTR,DWORD_PTR refData){
    HWND popup=(HWND)refData;
    // 输入文字时保留普通字母；工具快捷键可用 Ctrl+Shift+原快捷键切换，切换前先保存当前标注。
    if(msg==WM_KEYDOWN||msg==WM_SYSKEYDOWN){
        const bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0;
        const bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        const bool alt=(GetKeyState(VK_MENU)&0x8000)!=0;
        const wchar_t* action=MatchEditorToolShortcut((UINT)w,ctrl,shift,alt,true);
        if(action){
            auto* ctx=(MarkTextPopupContext*)GetWindowLongPtrW(popup,GWLP_USERDATA);
            EditorState* editor=ctx?ctx->editor:nullptr;
            if(editor&&IsWindow(editor->canvas)){
                // 切换工具前提交正在编辑的标注，避免丢失刚输入的内容。
                SendMessageW(popup,WM_COMMAND,MAKEWPARAM(ID_MARK_TEXT_OK,BN_CLICKED),(LPARAM)GetDlgItem(popup,ID_MARK_TEXT_OK));
                DispatchEditorToolShortcut(editor,action);
            }
            return 0;
        }
    }
    // 落点弹出框始终为单行编辑框；Alt+Enter 不在这里插入换行。
    if(msg==WM_SYSKEYDOWN && w==VK_RETURN)return 0;
    if((msg==WM_SYSCHAR||msg==WM_CHAR) && (w==VK_RETURN||w==L'\r'))return 0;
    if(msg==WM_KEYDOWN && (w==VK_RETURN||w==VK_ESCAPE)){
        SendMessageW(popup,WM_COMMAND,MAKEWPARAM(w==VK_RETURN?ID_MARK_TEXT_OK:ID_MARK_TEXT_CANCEL,BN_CLICKED),(LPARAM)GetDlgItem(popup,w==VK_RETURN?ID_MARK_TEXT_OK:ID_MARK_TEXT_CANCEL));
        return 0;
    }
    return DefSubclassProc(hwnd,msg,w,l);
}
static LRESULT CALLBACK MarkTextPopupProc(HWND h,UINT m,WPARAM w,LPARAM l){
    auto* ctx=(MarkTextPopupContext*)GetWindowLongPtrW(h,GWLP_USERDATA);
    switch(m){
    case WM_NCCREATE:{
        auto* cs=(CREATESTRUCTW*)l;
        ctx=(MarkTextPopupContext*)cs->lpCreateParams;
        SetWindowLongPtrW(h,GWLP_USERDATA,(LONG_PTR)ctx);
        return TRUE;
    }
    case WM_CREATE:{
        if(!ctx||!ctx->editor)return -1;

        CreateWindowExW(
            0,L"STATIC",L"输入标注文字：",
            WS_CHILD|WS_VISIBLE|SS_LEFT,
            16,12,320,20,
            h,nullptr,GetModuleHandleW(nullptr),nullptr
        );

        ctx->edit=CreateWindowExW(
            WS_EX_CLIENTEDGE,L"EDIT",L"请更改",
            WS_CHILD|WS_VISIBLE|WS_TABSTOP|ES_AUTOHSCROLL,
            16,36,320,30,
            h,(HMENU)(INT_PTR)ID_MARK_TEXT_EDIT,
            GetModuleHandleW(nullptr),nullptr
        );

        if(!ctx->edit)return -1;

        HWND ok=CreateWindowExW(
            0,L"BUTTON",L"确认",
            WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_DEFPUSHBUTTON,
            176,78,76,30,
            h,(HMENU)(INT_PTR)ID_MARK_TEXT_OK,
            GetModuleHandleW(nullptr),nullptr
        );

        HWND cancel=CreateWindowExW(
            0,L"BUTTON",L"取消",
            WS_CHILD|WS_VISIBLE|WS_TABSTOP|BS_PUSHBUTTON,
            260,78,76,30,
            h,(HMENU)(INT_PTR)ID_MARK_TEXT_CANCEL,
            GetModuleHandleW(nullptr),nullptr
        );

        if(g_editorFont){
            SendMessageW(ctx->edit,WM_SETFONT,(WPARAM)g_editorFont,TRUE);
            SendMessageW(ok,WM_SETFONT,(WPARAM)g_editorFont,TRUE);
            SendMessageW(cancel,WM_SETFONT,(WPARAM)g_editorFont,TRUE);
        }

        if(ctx->markIndex>=0&&ctx->markIndex<(int)ctx->editor->marks.size()){
            Mark& mark=ctx->editor->marks[ctx->markIndex];

            mark.text=(mark.type==T_LENGTH)
                ?NormalizeSingleLineText(mark.text)
                :NormalizeTextNewlines(mark.text);

            const std::wstring popupText=NormalizeSingleLineText(mark.text);
            SetWindowTextW(ctx->edit,popupText.c_str());
        }

        SetWindowSubclass(ctx->edit,MarkTextEditProc,1,(DWORD_PTR)h);
        SendMessageW(ctx->edit,EM_SETSEL,0,-1);
        SetFocus(ctx->edit);

        return 0;
    }

    case WM_COMMAND:
        if(LOWORD(w)==ID_MARK_TEXT_OK&&ctx&&ctx->editor){
            int n=GetWindowTextLengthW(ctx->edit);

            std::wstring value((size_t)std::max(0,n)+1,L'\0');

            GetWindowTextW(ctx->edit,value.data(),n+1);
            value.resize((size_t)std::max(0,n));

            EditorState* e=ctx->editor;

            if(ctx->markIndex>=0&&ctx->markIndex<(int)e->marks.size()){
                Mark& mark=e->marks[ctx->markIndex];

                value=(mark.type==T_LENGTH)
                    ?NormalizeSingleLineText(value)
                    :NormalizeTextNewlines(value);

                if(value.empty())value=L"请更改";

                mark.text=value;

                if(e->textEdit&&IsWindow(e->textEdit)){
                    const std::wstring editText=
                        (mark.type==T_LENGTH)?value:ToEditNewlines(value);

                    SetWindowTextW(e->textEdit,editText.c_str());
                }

                if(e->canvas)
                    InvalidateRect(e->canvas,nullptr,FALSE);
            }

            DestroyWindow(h);
            return 0;
        }

        if(LOWORD(w)==ID_MARK_TEXT_CANCEL){
            DestroyWindow(h);
            return 0;
        }

        break;

    case WM_KEYDOWN:
        if(w==VK_RETURN){
            SendMessageW(
                h,WM_COMMAND,
                MAKEWPARAM(ID_MARK_TEXT_OK,BN_CLICKED),
                (LPARAM)GetDlgItem(h,ID_MARK_TEXT_OK)
            );
            return 0;
        }

        if(w==VK_ESCAPE){
            DestroyWindow(h);
            return 0;
        }

        break;

    case WM_CLOSE:
        DestroyWindow(h);
        return 0;

    case WM_DESTROY:
        if(ctx&&ctx->editor){
            EditorState* e=ctx->editor;

            if(e->textPopup==h)
                e->textPopup=nullptr;

            if(IsWindow(e->hwnd)){
                EnableWindow(e->hwnd,TRUE);
                SetForegroundWindow(e->hwnd);

                if(e->canvas)
                    SetFocus(e->canvas);
            }
        }
        return 0;

    case WM_NCDESTROY:
        SetWindowLongPtrW(h,GWLP_USERDATA,0);
        delete ctx;
        return DefWindowProcW(h,m,w,l);
    }

    return DefWindowProcW(h,m,w,l);
}

static void OpenMarkTextPopup(EditorState* s,int markIndex,POINT canvasPoint){
    if(!s||!s->hwnd||!IsWindow(s->hwnd)||
       markIndex<0||markIndex>=(int)s->marks.size())
        return;

    if(s->textPopup&&IsWindow(s->textPopup))
        DestroyWindow(s->textPopup);

    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc=MarkTextPopupProc;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.hCursor=LoadCursor(nullptr,IDC_ARROW);
    wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);
    wc.lpszClassName=L"LinuoMarkTextPopup";

    RegisterClassExW(&wc);

    POINT screen=canvasPoint;
    ClientToScreen(s->canvas,&screen);

    // 弹窗尺寸：宽374px，高150px
    constexpr int popupW=374;
    constexpr int popupH=150;
    MONITORINFO mi{sizeof(mi)};HMONITOR mon=MonitorFromPoint(screen,MONITOR_DEFAULTTONEAREST);GetMonitorInfoW(mon,&mi);
    LONG x=screen.x+14,y=screen.y+14;
    if(x+popupW>mi.rcWork.right)x=screen.x-popupW-14;
    if(y+popupH>mi.rcWork.bottom)y=screen.y-popupH-14;
    x=std::clamp(x,mi.rcWork.left,mi.rcWork.right-popupW);
    y=std::clamp(y,mi.rcWork.top,mi.rcWork.bottom-popupH);
    auto* ctx=new MarkTextPopupContext();ctx->editor=s;ctx->markIndex=markIndex;
    if(s->textEdit&&IsWindow(s->textEdit)){
        s->textPlaceholder=false;
        Mark& mark=s->marks[markIndex];
        mark.text=(mark.type==T_LENGTH)?NormalizeSingleLineText(mark.text):NormalizeTextNewlines(mark.text);
        const std::wstring editText=(mark.type==T_LENGTH)?mark.text:ToEditNewlines(mark.text);
        SetWindowTextW(s->textEdit,editText.c_str());
    }
    EnableWindow(s->hwnd,FALSE);
    HWND popup=CreateWindowExW(WS_EX_TOOLWINDOW|WS_EX_TOPMOST,L"LinuoMarkTextPopup",L"编辑标注文字",
        WS_POPUP|WS_CAPTION|WS_SYSMENU,x,y,popupW,popupH,s->hwnd,nullptr,GetModuleHandleW(nullptr),ctx);
    if(!popup){EnableWindow(s->hwnd,TRUE);return;}
    s->textPopup=popup;ShowWindow(popup,SW_SHOW);UpdateWindow(popup);SetForegroundWindow(popup);
    if(ctx->edit)SetFocus(ctx->edit);
}
static void LayoutCanvas(EditorState* s) {
    RECT rc{}; GetClientRect(s->canvas,&rc);
    int cw=rc.right,ch=rc.bottom;
    UINT iw=s->base?s->base->GetWidth():1,ih=s->base?s->base->GetHeight():1;
    float sc=std::min((float)std::max(1,cw-24)/iw,(float)std::max(1,ch-24)/ih);
    sc=std::min(sc,1.0f)*s->viewZoom; s->scale=sc;
    int w=(int)(iw*sc),h=(int)(ih*sc),x=(cw-w)/2+(int)s->panX,y=(ch-h)/2+(int)s->panY;
    s->dest={x,y,x+w,y+h};
}
static PointF ToImage(EditorState* s,POINT p){
    LayoutCanvas(s); float sc=std::max(.0001f,s->scale);
    return PointF((p.x-s->dest.left)/sc,(p.y-s->dest.top)/sc);
}
static RectF MarkTextBounds(const Mark& m) {
    if(m.pts.empty())return RectF();
    if(m.type==T_NUMBER){
        const float fs=m.font*0.60f;
        float d=std::max(14.4f,m.font*0.81f);
        if(m.text.size()>1)d=std::max(d,fs*1.65f); // 两位数时扩大圆形，避免 10-20 被挤压
        const PointF c=m.pts[0];
        return RectF(c.X-d*0.5f,c.Y-d*0.5f,d,d);
    }
    const std::wstring layoutText=(m.type==T_LENGTH)?NormalizeSingleLineText(m.text):NormalizeTextNewlines(m.text);
    float maxChars=0,lines=1,cur=0;
    for(wchar_t ch:layoutText){if(ch==L'\n'){maxChars=std::max(maxChars,cur);cur=0;lines++;}else cur+=(ch<128?0.62f:1.0f);}
    maxChars=std::max(maxChars,cur);
    const float fs=m.font*0.60f;
    float ww=std::max(fs*1.5f,maxChars*fs*1.08f+8.0f),hh=std::max(fs*1.5f,lines*fs*1.35f+6.0f);
    PointF center=m.pts[0];
    if(m.type==T_LENGTH&&m.pts.size()>=2)center=PointF((m.pts[0].X+m.pts[1].X)*0.5f,(m.pts[0].Y+m.pts[1].Y)*0.5f);
    return RectF(center.X-ww/2.0f,center.Y-hh/2.0f,ww,hh);
}
static int NextNumberMark(const EditorState* s) {
    int next = 1;
    if (!s) return next;
    for (const auto& mark : s->marks) {
        if (mark.type != T_NUMBER) continue;
        try { next = std::max(next, std::stoi(mark.text) + 1); }
        catch (...) {}
    }
    return next;
}
static RectF MarkBounds(const Mark& m) {
    if(m.pts.empty())return RectF();
    if(m.type==T_TEXT || m.type==T_LENGTH || m.type==T_NUMBER){
        RectF text=MarkTextBounds(m);
        if(m.type==T_LENGTH&&m.pts.size()>=2){
            float l=std::min(text.X,std::min(m.pts[0].X,m.pts[1].X)-10.0f);
            float t=std::min(text.Y,std::min(m.pts[0].Y,m.pts[1].Y)-10.0f);
            float r=std::max(text.X+text.Width,std::max(m.pts[0].X,m.pts[1].X)+10.0f);
            float b=std::max(text.Y+text.Height,std::max(m.pts[0].Y,m.pts[1].Y)+10.0f);
            return RectF(l,t,r-l,b-t);
        }
        return text;
    }
    float minx=m.pts[0].X,maxx=minx,miny=m.pts[0].Y,maxy=miny;
    for(auto&p:m.pts){minx=std::min(minx,p.X);maxx=std::max(maxx,p.X);miny=std::min(miny,p.Y);maxy=std::max(maxy,p.Y);}
    return RectF(minx-10,miny-10,std::max(20.0f,maxx-minx+20),std::max(20.0f,maxy-miny+20));
}
static void ConfigurePen(Pen& pen,const Mark& m){
    pen.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    pen.SetLineJoin(LineJoinRound);
    if(m.style==1)pen.SetDashStyle(DashStyleDash);
    else if(m.style==2)pen.SetDashStyle(DashStyleDot);
}
static void DrawMark(Graphics& g,const Mark& m) {
    if(m.pts.empty())return;
    Pen pen(m.color,std::max(1.0f,m.width)); ConfigurePen(pen,m);
    if(m.type==T_HIGHLIGHT){
        const BYTE alpha=(BYTE)std::clamp(m.opacity,1,100)*255/100;
        Pen marker(Color(alpha,m.color.GetR(),m.color.GetG(),m.color.GetB()),
                   std::max(8.0f,m.width));
        marker.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        marker.SetLineJoin(LineJoinRound);
        if(m.pts.size()==1) {
            const REAL d=std::max(8.0f,m.width);
            SolidBrush dot(Color(alpha,m.color.GetR(),m.color.GetG(),m.color.GetB()));
            g.FillEllipse(&dot,m.pts[0].X-d*0.5f,m.pts[0].Y-d*0.5f,d,d);
        } else {
            // 整条荧光笔轨迹只绘制一次，避免逐段 alpha 叠加造成接头色斑。
            GraphicsPath path;
            path.AddLines(m.pts.data(),(INT)m.pts.size());
            g.DrawPath(&marker,&path);
        }
    } else if(m.type==T_PEN||m.type==T_ARROW||m.type==T_DOODLE){
        if(m.pts.size()==1)g.DrawEllipse(&pen,m.pts[0].X-0.5f,m.pts[0].Y-0.5f,1.0f,1.0f);
        else {
            GraphicsPath path;
            path.AddLines(m.pts.data(),(INT)m.pts.size());
            g.DrawPath(&pen,&path);
        }
        if(m.type==T_ARROW&&m.pts.size()>=2){
            auto a=m.pts.front(),b=m.pts.back();
            float ang=atan2f(b.Y-a.Y,b.X-a.X),len=std::max(7.0f,m.width*2.6f);
            // 箭头头部不填充：用线条勾出一个封闭的三角形轮廓。
            PointF base(b.X-len*cosf(ang),b.Y-len*sinf(ang));
            const float half=len*0.42f;
            PointF left(base.X-half*sinf(ang),base.Y+half*cosf(ang));
            PointF right(base.X+half*sinf(ang),base.Y-half*cosf(ang));
            const PointF head[3]={b,left,right};
            g.DrawPolygon(&pen,head,3);
        }
    } else if((m.type==T_RECT||m.type==T_ELLIPSE||m.type==T_CIRCLE)&&m.pts.size()>=2){
        auto a=m.pts.front(),b=m.pts.back();
        RectF r(std::min(a.X,b.X),std::min(a.Y,b.Y),fabsf(a.X-b.X),fabsf(a.Y-b.Y));
        if(m.type==T_RECT)g.DrawRectangle(&pen,r);
        else g.DrawEllipse(&pen,r);
    } else if(m.type==T_MOSAIC && m.pts.size()>=2){
        auto a=m.pts.front(),b=m.pts.back();
        RectF r(std::min(a.X,b.X),std::min(a.Y,b.Y),fabsf(a.X-b.X),fabsf(a.Y-b.Y));
        SolidBrush shade(Color(30,58,113,246));
        g.FillRectangle(&shade,r);
        Pen outline(Color(230,58,113,246),2.0f); outline.SetDashStyle(DashStyleDash);
        g.DrawRectangle(&outline,r);
        Pen grid(Color(110,58,113,246),0.8f);
        const REAL step=std::max(8.0f,(REAL)std::max(5.0f,m.width*4.0f));
        for(REAL x=r.X+step;x<r.X+r.Width;x+=step)g.DrawLine(&grid,x,r.Y,x,r.Y+r.Height);
        for(REAL y=r.Y+step;y<r.Y+r.Height;y+=step)g.DrawLine(&grid,r.X,y,r.X+r.Width,y);
    } else if(m.type==T_LENGTH && m.pts.size()>=2){
        PointF a=m.pts.front(),b=m.pts.back();
// 双箭头线宽与线型直接采用属性栏设置。
        const float linkedWidth=std::max(1.0f,m.width);
        pen.SetWidth(linkedWidth);
        const float dx=b.X-a.X,dy=b.Y-a.Y;
        const float ang=atan2f(dy,dx);
        const float len=std::max(4.2f,linkedWidth*2.1f);
        g.DrawLine(&pen,a,b);
        PointF a1(a.X+len*cosf(ang-0.5236f),a.Y+len*sinf(ang-0.5236f));
        PointF a2(a.X+len*cosf(ang+0.5236f),a.Y+len*sinf(ang+0.5236f));
        PointF b1(b.X-len*cosf(ang-0.5236f),b.Y-len*sinf(ang-0.5236f));
        PointF b2(b.X-len*cosf(ang+0.5236f),b.Y-len*sinf(ang+0.5236f));
        g.DrawLine(&pen,a,a1);g.DrawLine(&pen,a,a2);g.DrawLine(&pen,b,b1);g.DrawLine(&pen,b,b2);
        const float fs=m.font*0.60f;
        Font f(L"Microsoft YaHei UI",fs,FontStyleBold,UnitPixel);SolidBrush br(m.color);
        if(!m.text.empty()){
            const std::wstring oneLineText=NormalizeSingleLineText(m.text);
            RectF box=MarkTextBounds(m);
            RectF measured;
            if(!oneLineText.empty())g.MeasureString(oneLineText.c_str(),(INT)oneLineText.size(),&f,PointF(0,0),&measured);
            const float labelW=std::max(box.Width,measured.Width+12.0f);
            const float labelH=std::max(box.Height,measured.Height+6.0f);
            const float centerX=(a.X+b.X)*0.5f,centerY=(a.Y+b.Y)*0.5f;
            box=RectF(centerX-labelW*0.5f,centerY-labelH*0.5f,labelW,labelH);
            SolidBrush bg(Color(205,255,255,255));
            g.FillRectangle(&bg,box);
            StringFormat fmt;
            fmt.SetAlignment(StringAlignmentCenter);
            fmt.SetLineAlignment(StringAlignmentCenter);
            fmt.SetFormatFlags(StringFormatFlagsNoWrap);
            fmt.SetTrimming(StringTrimmingNone);
            g.DrawString(oneLineText.c_str(),(INT)oneLineText.size(),&f,box,&fmt,&br);
        }
    } else if(m.type==T_NUMBER){
        RectF box=MarkTextBounds(m);
        if(m.numberBorder==0) g.DrawEllipse(&pen,box);
        else if(m.numberBorder==1) g.DrawRectangle(&pen,box);
        Font f(L"Microsoft YaHei UI",m.font*0.60f,FontStyleBold,UnitPixel);SolidBrush br(m.color);
        StringFormat fmt;fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(m.text.c_str(),(INT)m.text.size(),&f,box,&fmt,&br);
    } else if(m.type==T_TEXT){
        INT fontStyle=FontStyleRegular;
        if(m.textBold)fontStyle|=FontStyleBold;
        if(m.textItalic)fontStyle|=FontStyleItalic;
        Font f(L"Microsoft YaHei UI",m.font*0.60f,fontStyle,UnitPixel);
        SolidBrush br(m.color);
        if(!m.text.empty()){
            RectF box=MarkTextBounds(m);
            // 文字专属半透明底色：选项与正文颜色相互独立。
            if(m.textBackground>=0){
                BYTE bgAlpha=202; BYTE bgR=255,bgG=255,bgB=255;
                switch(m.textBackground){
                case 1:bgR=55;bgG=126;bgB=232;break;
                case 2:bgR=255;bgG=220;bgB=75;break;
                case 3:bgR=235;bgG=76;bgB=76;break;
                case 4:bgR=135;bgG=142;bgB=153;break;
                default:break;
                }
                SolidBrush bg(Color(bgAlpha,bgR,bgG,bgB));
                g.FillRectangle(&bg,box);
            }
            StringFormat fmt;fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);fmt.SetTrimming(StringTrimmingNone);
            g.DrawString(m.text.c_str(),(INT)m.text.size(),&f,box,&fmt,&br);
            if(m.textBorder){
                Pen border(m.color,std::max(1.0f,m.font/18.0f));
                g.DrawRectangle(&border,box);
            }
            if(m.textStrike){
                Pen strike(m.color,std::max(1.0f,m.font/16.0f));
                // “加横线”按下划线处理，绘制在文字基线下方。
                g.DrawLine(&strike,box.X+3.0f,box.Y+box.Height-4.0f,box.X+box.Width-3.0f,box.Y+box.Height-4.0f);
            }
        }
    }
}
static bool IsEditorPropertyButton(int id){
    return (id>=C_RED&&id<=C_PURPLE) ||
           (id>=C_WIDTH7&&id<=C_DOT) ||
           (id>=C_FONT36&&id<=C_FONT18) ||
           (id>=C_MOSAIC8&&id<=C_MOSAIC18) ||
           (id>=C_HL_WIDTH8&&id<=C_TEXT_STRIKE);
}
static void ShowPropertyPreview(EditorState* s){
    if(!s||!s->canvas)return;
    s->showPropertyPreview=true;
    InvalidateRect(s->canvas,nullptr,FALSE);
}
static void DrawPropertyPreview(EditorState* s,Graphics& g,int canvasW,int canvasH){
    if(!s||!s->showPropertyPreview||canvasW<180||canvasH<90)return;
    const REAL cardW=204.0f,cardH=96.0f;
    const REAL x=std::max(10.0f,(REAL)canvasW-cardW-16.0f),y=14.0f;
    const REAL r=10.0f;
    GraphicsPath path;
    path.AddArc(x,y,r*2,r*2,180,90);path.AddArc(x+cardW-r*2,y,r*2,r*2,270,90);
    path.AddArc(x+cardW-r*2,y+cardH-r*2,r*2,r*2,0,90);path.AddArc(x,y+cardH-r*2,r*2,r*2,90,90);path.CloseFigure();
    SolidBrush shadow(g_editorDark?Color(85,0,0,0):Color(45,35,48,68));
    g.TranslateTransform(0.0f,3.0f);g.FillPath(&shadow,&path);g.TranslateTransform(0.0f,-3.0f);
    SolidBrush card(g_editorDark?Color(248,31,37,49):Color(248,255,255,255));
    Pen border(g_editorDark?Color(255,61,72,91):Color(255,220,226,235),1.0f);
    g.FillPath(&card,&path);g.DrawPath(&border,&path);

    const int type=ActiveTextPropertyType(s);
    const wchar_t* title=L"效果预览";
    const wchar_t* caption=L"当前工具参数";
    Font titleFont(L"Microsoft YaHei UI",11.0f,FontStyleBold,UnitPixel);
    Font captionFont(L"Microsoft YaHei UI",8.5f,FontStyleRegular,UnitPixel);
    SolidBrush titleBrush(g_editorDark?Color(255,239,243,250):Color(255,36,45,60));
    SolidBrush subBrush(g_editorDark?Color(255,151,163,183):Color(255,132,143,160));
    g.DrawString(title,-1,&titleFont,PointF(x+12.0f,y+8.0f),&titleBrush);
    g.DrawString(caption,-1,&captionFont,PointF(x+12.0f,y+24.0f),&subBrush);

    const REAL left=x+14.0f,top=y+48.0f,areaW=cardW-28.0f,areaH=36.0f;
    const Color markColor=s->color;
    SolidBrush markBrush(markColor);
    const REAL cx=left+areaW*0.5f,cy=top+areaH*0.5f;
    const REAL lineWidth=std::clamp(s->width,1.0f,12.0f);
    Pen sample(markColor,lineWidth);sample.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    if(s->style==1)sample.SetDashStyle(DashStyleDash);else if(s->style==2)sample.SetDashStyle(DashStyleDot);

    if(type==T_RECT){g.DrawRectangle(&sample,cx-34.0f,cy-12.0f,68.0f,24.0f);}
    else if(type==T_ELLIPSE||type==T_CIRCLE){g.DrawEllipse(&sample,cx-34.0f,cy-12.0f,68.0f,24.0f);}
    else if(type==T_TEXT){
        INT fs=(INT)std::clamp(s->font*0.62f,8.0f,22.0f);INT style=FontStyleRegular;
        if(s->textBold)style|=FontStyleBold;if(s->textItalic)style|=FontStyleItalic;
        Font previewFont(L"Microsoft YaHei UI",(REAL)fs,style,UnitPixel);
        if(s->textBackground>=0){
            BYTE a=210,rr=255,gg=255,bb=255;
            if(s->textBackground==1){rr=55;gg=126;bb=232;}else if(s->textBackground==2){rr=255;gg=220;bb=75;}
            else if(s->textBackground==3){rr=235;gg=76;bb=76;}else if(s->textBackground==4){rr=135;gg=142;bb=153;}
            SolidBrush bg(Color(a,rr,gg,bb));g.FillRectangle(&bg,left+12.0f,top+2.0f,areaW-24.0f,areaH-4.0f);
        }
        RectF textBox(left+8.0f,top,areaW-16.0f,areaH);StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"文字预览",-1,&previewFont,textBox,&fmt,&markBrush);
        if(s->textBorder){Pen p(markColor,1.0f);g.DrawRectangle(&p,left+12.0f,top+2.0f,areaW-24.0f,areaH-4.0f);}
        if(s->textStrike){Pen p(markColor,1.2f);g.DrawLine(&p,left+30.0f,cy,left+areaW-30.0f,cy);}
    }else if(type==T_NUMBER){
        if(s->numberBorder==0)g.DrawEllipse(&sample,cx-15.0f,cy-15.0f,30.0f,30.0f);
        else if(s->numberBorder==1)g.DrawRectangle(&sample,cx-15.0f,cy-15.0f,30.0f,30.0f);
        Font f(L"Microsoft YaHei UI",15.0f,FontStyleBold,UnitPixel);StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        const wchar_t* value=s->numberMode==0?L"A":L"1";
        RectF box(cx-13.0f,cy-14.0f,26.0f,28.0f);g.DrawString(value,-1,&f,box,&fmt,&markBrush);
    }else if(type==T_MOSAIC){
        const REAL tile=(REAL)std::clamp(s->mosaicCell,5,18);const REAL startX=cx-tile*2.0f,startY=cy-tile*1.2f;
        for(int yy=0;yy<2;yy++)for(int xx=0;xx<4;xx++){
            BYTE v=((xx+yy)&1)?145:205;SolidBrush px(Color(255,v,v,v));
            g.FillRectangle(&px,startX+xx*tile,startY+yy*tile,tile-1.0f,tile-1.0f);
        }
    }else if(type==T_HIGHLIGHT){
        Pen hl(Color((BYTE)(std::clamp(s->highlightOpacity,1,100)*255/100),markColor.GetR(),markColor.GetG(),markColor.GetB()),(REAL)s->highlightWidth*0.75f);
        hl.SetLineCap(LineCapRound,LineCapRound,DashCapRound);g.DrawLine(&hl,left+18.0f,cy+2.0f,left+areaW-18.0f,cy-2.0f);
    }else{
        g.DrawLine(&sample,left+18.0f,cy,left+areaW-18.0f,cy);
        if(type==T_ARROW){
            // 工具栏示例同样使用不填充的三角形箭头轮廓。
            const REAL tipX=left+areaW-18.0f,baseX=tipX-10.0f,headHalf=5.0f;
            const PointF head[3]={{tipX,cy},{baseX,cy-headHalf},{baseX,cy+headHalf}};
            g.DrawPolygon(&sample,head,3);
        }
    }
}

static void DrawCanvasToDC(EditorState* s,HDC dc) {
    Graphics g(dc);
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    g.Clear(Color(255,GetRValue(kUiCanvasBg),GetGValue(kUiCanvasBg),GetBValue(kUiCanvasBg)));
    LayoutCanvas(s);
    if(s->base){
        Rect dst(s->dest.left,s->dest.top,s->dest.right-s->dest.left,s->dest.bottom-s->dest.top);
        COLORREF shadowColor = g_editorDark ? RGB(29,34,45) : RGB(232,236,243);
        COLORREF frameColor  = g_editorDark ? RGB(58,66,84) : RGB(222,227,237);
        SolidBrush shadow(Color(255,GetRValue(shadowColor),GetGValue(shadowColor),GetBValue(shadowColor)));
        g.FillRectangle(&shadow,(REAL)dst.X,(REAL)dst.Y+3,(REAL)dst.Width,(REAL)dst.Height);
        g.DrawImage(s->base.get(),dst);
        Pen frame(Color(255,GetRValue(frameColor),GetGValue(frameColor),GetBValue(frameColor)),1.0f);
        g.DrawRectangle(&frame,(REAL)dst.X-0.5f,(REAL)dst.Y-0.5f,(REAL)dst.Width,(REAL)dst.Height);
    }
    GraphicsState st=g.Save();
    g.TranslateTransform((REAL)s->dest.left,(REAL)s->dest.top);
    g.ScaleTransform(s->scale,s->scale);
    for(size_t i=0;i<s->marks.size();i++){
        DrawMark(g,s->marks[i]);
        if((int)i==s->selected){
            auto r=MarkBounds(s->marks[i]);
            Pen p(Color(255,GetRValue(kUiAccent),GetGValue(kUiAccent),GetBValue(kUiAccent)),1.5f);p.SetDashStyle(DashStyleDash);g.DrawRectangle(&p,r);
        }
    }
    if(s->drawing)DrawMark(g,s->draft);
    g.Restore(st);
    RECT canvasRect{};
    if(s->canvas)GetClientRect(s->canvas,&canvasRect);
    DrawPropertyPreview(s,g,canvasRect.right,canvasRect.bottom);
}
static void ReleaseBackBuffer(EditorState* s){
    if(s->backDC){if(s->oldBackBmp)SelectObject(s->backDC,s->oldBackBmp);if(s->backBmp)DeleteObject(s->backBmp);DeleteDC(s->backDC);}
    s->backDC=nullptr;s->backBmp=nullptr;s->oldBackBmp=nullptr;s->backW=s->backH=0;
}
static bool EnsureBackBuffer(EditorState* s,HDC reference,int w,int h){
    if(w<=0||h<=0)return false;
    if(s->backDC&&s->backBmp&&s->backW==w&&s->backH==h)return true;
    ReleaseBackBuffer(s);
    s->backDC=CreateCompatibleDC(reference);if(!s->backDC)return false;
    s->backBmp=CreateCompatibleBitmap(reference,w,h);
    if(!s->backBmp){ReleaseBackBuffer(s);return false;}
    s->oldBackBmp=SelectObject(s->backDC,s->backBmp);s->backW=w;s->backH=h;
    return true;
}
static void RefreshToolButtons(EditorState* s){
    const int ids[]={C_SELECT,C_CROP,C_PEN,C_RECT,C_ELLIPSE,C_CIRCLE,C_TEXT,C_DOODLE,C_HIGHLIGHT,C_ARROW,C_LENGTH,C_NUMBER,C_MOSAIC,C_UNDO,C_REDO,
        C_RED,C_YELLOW,C_BLUE,C_GREEN,C_BLACK,C_PURPLE,
        C_WIDTH7,C_WIDTH4,C_WIDTH2,C_SOLID,C_DASH,C_DOT,C_FONT36,C_FONT26,C_FONT18,
        C_MOSAIC8,C_MOSAIC12,C_MOSAIC18,
        C_HL_WIDTH8,C_HL_WIDTH11,C_HL_WIDTH14,C_HL_OP30,C_HL_OP45,C_HL_OP60,
        C_NUM_ALPHA,C_NUM_DIGIT,C_NUM_CIRCLE,C_NUM_SQUARE,C_NUM_NONE,
        C_TXBG_NONE,C_TXBG_WHITE,C_TXBG_BLUE,C_TXBG_YELLOW,C_TXBG_RED,C_TXBG_GRAY,
        C_TEXT_NORMAL,C_TEXT_BOLD,C_TEXT_ITALIC,C_TEXT_BORDER,C_TEXT_STRIKE};
    for(int id:ids){HWND b=GetDlgItem(s->hwnd,id);if(b)InvalidateRect(b,nullptr,FALSE);}
}
static float PointSegmentDistance(PointF p,PointF a,PointF b){
    float dx=b.X-a.X,dy=b.Y-a.Y,den=dx*dx+dy*dy;
    float t=den>0?std::clamp(((p.X-a.X)*dx+(p.Y-a.Y)*dy)/den,0.0f,1.0f):0.0f;
    float x=a.X+t*dx,y=a.Y+t*dy;
    return hypotf(p.X-x,p.Y-y);
}
static bool HitLengthMark(const Mark& m,PointF p){
    if(m.pts.size()<2)return false;
    const PointF a=m.pts.front(),b=m.pts.back();
    const float tolerance=std::max(8.0f,m.width*1.8f);
    if(PointSegmentDistance(p,a,b)<=tolerance)return true;
float ang=atan2f(b.Y-a.Y,b.X-a.X);
float len=std::max(4.2f,m.width*2.1f);
    PointF a1(a.X+len*cosf(ang-0.5236f),a.Y+len*sinf(ang-0.5236f));
    PointF a2(a.X+len*cosf(ang+0.5236f),a.Y+len*sinf(ang+0.5236f));
    PointF b1(b.X-len*cosf(ang-0.5236f),b.Y-len*sinf(ang-0.5236f));
    PointF b2(b.X-len*cosf(ang+0.5236f),b.Y-len*sinf(ang+0.5236f));
    return PointSegmentDistance(p,a,a1)<=tolerance||PointSegmentDistance(p,a,a2)<=tolerance||
           PointSegmentDistance(p,b,b1)<=tolerance||PointSegmentDistance(p,b,b2)<=tolerance;
}
static int HitTest(EditorState*s,PointF p){
    for(int i=(int)s->marks.size()-1;i>=0;i--){
        const Mark& m=s->marks[i];
        if(m.type==T_LENGTH&&HitLengthMark(m,p))return i;
        if(MarkBounds(m).Contains(p))return i;
    }
    return -1;
}
static void LayoutEditor(EditorState*s);
static void LoadSelectedProperties(EditorState*s);
static void SetDraftEnd(EditorState* s,PointF q){
    if(s->draft.pts.size()<2)s->draft.pts.push_back(q);else s->draft.pts[1]=q;
    if(s->tool==T_CIRCLE){
        float dx=q.X-s->start.X,dy=q.Y-s->start.Y;
        float d=std::max(fabsf(dx),fabsf(dy));
        float sx=dx<0?-1.0f:1.0f,sy=dy<0?-1.0f:1.0f;
        s->draft.pts[1]=PointF(s->start.X+sx*d,s->start.Y+sy*d);
    }
}
static void FinishEditor(EditorState*s,bool save);
static void UpdateFreehandDraft(EditorState* s,PointF q,bool shiftDown){
    if(!s||s->draft.pts.empty())return;
    if(shiftDown){
        s->draft.pts.resize(1);
        s->draft.pts.push_back(q);
        return;
    }
    // Shift 松开后，从上一位置继续自由绘制，不丢失已形成的直线段。
    if(hypotf(q.X-s->draft.pts.back().X,q.Y-s->draft.pts.back().Y)>=1.2f)
        s->draft.pts.push_back(q);
}

static LRESULT CALLBACK CanvasProc(HWND h,UINT m,WPARAM w,LPARAM l){
    EditorState*s=GetParent(h)?Get(GetParent(h)):nullptr;
    if(!s)return DefWindowProcW(h,m,w,l);
    switch(m){
    case WM_PAINT:{
        PAINTSTRUCT ps;HDC target=BeginPaint(h,&ps);RECT rc{};GetClientRect(h,&rc);
        if(EnsureBackBuffer(s,target,rc.right,rc.bottom)){
            DrawCanvasToDC(s,s->backDC);
            BitBlt(target,0,0,rc.right,rc.bottom,s->backDC,0,0,SRCCOPY);
        }else DrawCanvasToDC(s,target);
        EndPaint(h,&ps);return 0;
    }
    case WM_MOUSEWHEEL:{
        POINT pt{GET_X_LPARAM(l),GET_Y_LPARAM(l)};ScreenToClient(h,&pt);LayoutCanvas(s);
        float old=s->scale;float factor=GET_WHEEL_DELTA_WPARAM(w)>0?1.15f:1.0f/1.15f;
        float next=std::clamp(s->viewZoom*factor,0.25f,6.0f);if(next==s->viewZoom)return 0;
        float ix=(pt.x-s->dest.left)/std::max(.0001f,old),iy=(pt.y-s->dest.top)/std::max(.0001f,old);
        s->viewZoom=next;LayoutCanvas(s);float baseScale=s->scale;
        s->panX+=(pt.x-(s->dest.left+ix*baseScale));s->panY+=(pt.y-(s->dest.top+iy*baseScale));
        InvalidateRect(h,nullptr,FALSE);return 0;
    }
    case WM_MBUTTONDOWN:{SetCapture(h);s->panning=true;s->panStart={GET_X_LPARAM(l),GET_Y_LPARAM(l)};s->panBaseX=s->panX;s->panBaseY=s->panY;return 0;}
    case WM_MBUTTONUP:if(s->panning){s->panning=false;if(GetCapture()==h)ReleaseCapture();}return 0;
    case WM_LBUTTONDOWN:{
        s->showPropertyPreview=false;
        POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        PointF q=ToImage(s,p);SetFocus(h);SetCapture(h);s->start=q;s->last=q;
        if(s->tool==T_TEXT){
            Mark mark;mark.type=T_TEXT;mark.color=s->color;mark.font=s->font;mark.text=L"请更改";
            mark.textBackground=s->textBackground;mark.textBold=s->textBold;mark.textItalic=s->textItalic;
            mark.textBorder=s->textBorder;mark.textStrike=s->textStrike;mark.pts.push_back(q);
            s->marks.push_back(mark);RecordAddedMark(s,s->marks.back());s->pendingTextPopup=true;s->pendingTextMark=(int)s->marks.size()-1;s->pendingTextPoint=p;
            s->drawing=false;InvalidateRect(h,nullptr,FALSE);return 0;
        }
        if(s->tool==T_SELECT){
            s->selected=HitTest(s,q);s->moving=s->selected>=0;
            if(s->selected>=0)LoadSelectedProperties(s);
            else if(s->textEdit){s->textPlaceholder=false;SetWindowTextW(s->textEdit,L"");}
            LayoutEditor(s);RefreshToolButtons(s);
        }
        else if(s->tool==T_CROP){s->drawing=true;s->draft=Mark();s->draft.type=T_RECT;s->draft.color=Color(255,22,132,255);s->draft.width=2;s->draft.pts.push_back(q);}
        else if(s->tool==T_MOSAIC){s->drawing=true;s->draft=Mark();s->draft.type=T_MOSAIC;s->draft.color=Color(255,58,113,246);s->draft.width=(float)s->mosaicCell*0.25f;s->draft.pts.push_back(q);}
        else{
            if(s->tool==T_NUMBER){
                int next=NextNumberMark(s);
                if(s->numberMode==0){next=1;for(const auto& mk:s->marks)if(mk.type==T_NUMBER&&mk.numberMode==0)++next;}
                if(next>(s->numberMode==0?26:20)){MessageBoxW(s->hwnd,s->numberMode==0?L"字母序号已达到 Z。":L"序号已达到 20，不能继续添加。",L"序号标记",MB_ICONINFORMATION);ReleaseCapture();return 0;}
            }
            s->drawing=true;s->draft=Mark();s->draft.type=s->tool;s->draft.color=s->color;s->draft.width=s->width;s->draft.font=s->font;s->draft.style=s->style;s->draft.pts.push_back(q);
            if(s->tool==T_NUMBER){
                int n=NextNumberMark(s);
                if(s->numberMode==0){n=1;for(const auto& mk:s->marks)if(mk.type==T_NUMBER&&mk.numberMode==0)++n;}
                s->draft.numberMode=s->numberMode;s->draft.numberBorder=s->numberBorder;
                if(s->numberMode==0)s->draft.text=std::wstring(1,(wchar_t)(L'A'+(n-1)%26));
                else s->draft.text=std::to_wstring(n);
            }
            if(s->tool==T_HIGHLIGHT){s->draft.width=(float)s->highlightWidth;s->draft.opacity=s->highlightOpacity;}
            if(s->tool==T_LENGTH){
                s->draft.text=L"请更改";
             s->draft.width=s->width;s->draft.style=s->style;
            }
        }
        InvalidateRect(h,nullptr,FALSE);return 0;
    }
    case WM_MOUSEMOVE:{
        POINT p{GET_X_LPARAM(l),GET_Y_LPARAM(l)};PointF q=ToImage(s,p);
        if(s->panning){s->panX=s->panBaseX+(p.x-s->panStart.x);s->panY=s->panBaseY+(p.y-s->panStart.y);InvalidateRect(h,nullptr,FALSE);return 0;}
        if(s->drawing){
            if(s->tool==T_NUMBER){ }
            else if(s->tool==T_DOODLE||s->tool==T_HIGHLIGHT){
                const bool shiftDown=(GetKeyState(VK_SHIFT)&0x8000)!=0;
                UpdateFreehandDraft(s,q,shiftDown);
            }else SetDraftEnd(s,q);
            InvalidateRect(h,nullptr,FALSE);
        }else if(s->moving&&s->selected>=0){
            float dx=q.X-s->last.X,dy=q.Y-s->last.Y;
            for(auto&pt:s->marks[s->selected].pts){pt.X+=dx;pt.Y+=dy;}
            InvalidateRect(h,nullptr,FALSE);
        }
        s->last=q;return 0;
    }
    case WM_LBUTTONUP:{
        POINT releasePoint{GET_X_LPARAM(l),GET_Y_LPARAM(l)};
        if(GetCapture()==h)ReleaseCapture();
        if(s->drawing){
            if(s->tool==T_LENGTH)SetDraftEnd(s,ToImage(s,releasePoint));
            if(s->tool==T_DOODLE||s->tool==T_HIGHLIGHT)
                UpdateFreehandDraft(s,ToImage(s,releasePoint),(GetKeyState(VK_SHIFT)&0x8000)!=0);
            if(s->tool==T_CROP&&s->draft.pts.size()>=2){
                auto a=s->draft.pts.front(),b=s->draft.pts.back();
                int x=std::max(0,(int)floorf(std::min(a.X,b.X))),y=std::max(0,(int)floorf(std::min(a.Y,b.Y)));
                int right=std::min((int)s->base->GetWidth(),(int)ceilf(std::max(a.X,b.X)));
                int bottom=std::min((int)s->base->GetHeight(),(int)ceilf(std::max(a.Y,b.Y)));
                if(right-x>20&&bottom-y>20){
                    Bitmap* cut=s->base->Clone(x,y,right-x,bottom-y,PixelFormat32bppARGB);
                    if(cut&&cut->GetLastStatus()==Ok){
                        EditorHistoryAction cropUndo;
                        if(CaptureCanvasState(s,cropUndo)){
                            PushHistoryAction(s,std::move(cropUndo));
                            s->base.reset(cut);
                            for(auto&mk:s->marks)for(auto&pt:mk.pts){pt.X-=x;pt.Y-=y;}
                            s->viewZoom=1.0f;s->panX=s->panY=0;
                        }else{
                            delete cut;
                            MessageBoxW(s->hwnd,L"无法创建裁切撤销记录，本次裁切已取消。",L"图片裁切",MB_ICONWARNING);
                        }
                    }else if(cut)delete cut;
                }
            }else if(s->tool==T_MOSAIC&&s->draft.pts.size()>=2){
                ApplyMosaicRegion(s,s->draft.pts.front(),s->draft.pts.back());
            }else if(s->tool==T_LENGTH&&s->draft.pts.size()>=2){
                s->marks.push_back(s->draft);RecordAddedMark(s,s->marks.back());
                s->pendingTextPopup=true;s->pendingTextMark=(int)s->marks.size()-1;
                s->pendingTextPoint=releasePoint;
            }else if((s->tool==T_NUMBER&&s->draft.pts.size()>=1) ||
                     (s->tool!=T_LENGTH&&s->tool!=T_NUMBER&&s->tool!=T_TEXT&&s->tool!=T_CROP&&s->tool!=T_MOSAIC&&s->draft.pts.size()>=1)){
                s->marks.push_back(s->draft);RecordAddedMark(s,s->marks.back());
            }
            s->drawing=false;s->selected=-1;
            s->showPropertyPreview=false;
            if(s->tool==T_CROP)s->tool=T_SELECT;
            LayoutEditor(s);
            RefreshToolButtons(s);SetFocus(h);
        }
        s->moving=false;
        if(s->tool==T_SELECT){if(s->selected>=0)LoadSelectedProperties(s);LayoutEditor(s);RefreshToolButtons(s);}
        InvalidateRect(h,nullptr,FALSE);
        if(s->pendingTextPopup){int index=s->pendingTextMark;POINT popupPoint=s->pendingTextPoint;s->pendingTextPopup=false;s->pendingTextMark=-1;OpenMarkTextPopup(s,index,popupPoint);}
        return 0;
    }

    case WM_KEYDOWN: {
        bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0;
        bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        bool alt=(GetKeyState(VK_MENU)&0x8000)!=0;
        auto match=[&](const wchar_t* id){return MatchShortcut(id,(UINT)w,ctrl,shift,alt);};
        if(match(L"Undo")){UndoEditor(s);return 0;}
        if(match(L"Redo")){RedoEditor(s);return 0;}
        if(match(L"Select")){SelectTool(s,T_SELECT);return 0;}
        if(match(L"Crop")){SelectTool(s,T_CROP);return 0;}
        if(match(L"Pen")){SelectTool(s,T_PEN);return 0;}
        if(match(L"Rect")){SelectTool(s,T_RECT);return 0;}
        if(match(L"Ellipse")){SelectTool(s,T_ELLIPSE);return 0;}
        if(match(L"Circle")){SelectTool(s,T_CIRCLE);return 0;}
        if(match(L"Text")){SelectTool(s,T_TEXT);return 0;}
        if(match(L"Doodle")){SelectTool(s,T_DOODLE);return 0;}
        if(match(L"Arrow")){SelectTool(s,T_ARROW);return 0;}
        if(match(L"Delete")){if(s->selected>=0&&s->selected<(int)s->marks.size()){s->marks.erase(s->marks.begin()+s->selected);s->selected=-1;s->moving=false;InvalidateRect(h,nullptr,FALSE);}return 0;}
        if(match(L"Clear")){if(MessageBoxW(GetParent(h),L"确定清空全部标记吗？",L"清空标记",MB_YESNO|MB_ICONQUESTION)==IDYES){s->marks.clear();s->selected=-1;InvalidateRect(h,nullptr,FALSE);}return 0;}
        if(match(L"Save")){FinishEditor(s,true);return 0;}
        if(match(L"Cancel")){PostMessageW(GetParent(h),WM_CLOSE,0,0);return 0;}
        if(match(L"OCR")){OpenOcrForCurrentCanvas(s,GetParent(h));return 0;}
        if(match(L"Translate")){OpenTranslateForCurrentCanvas(s,GetParent(h));return 0;}
        break;
    }
    case WM_ERASEBKGND:return 1;
    case WM_SIZE:InvalidateRect(h,nullptr,FALSE);return 0;
    }
    return DefWindowProcW(h,m,w,l);
}
static void SelectTool(EditorState*s,int t){
    s->tool=t;s->selected=-1;s->showPropertyPreview=false;
    if(s->textEdit){
        if(t==T_TEXT||t==T_LENGTH){
            int n=GetWindowTextLengthW(s->textEdit);
            if(n==0 || s->textPlaceholder){
                s->textPlaceholder=true;
                SetWindowTextW(s->textEdit,L"放置后可编辑文字");
            }
        }else{
            s->textPlaceholder=false;
            SetWindowTextW(s->textEdit,L"");
        }
    }
    if(s->hwnd)LayoutEditor(s);
    RefreshToolButtons(s);InvalidateRect(s->canvas,nullptr,FALSE);
    if(s->canvas)SetFocus(s->canvas);
}
static void UpdateSelected(EditorState*s){
    if(s->selected>=0&&s->selected<(int)s->marks.size()){
        auto&m=s->marks[s->selected];m.color=s->color;
        if(m.type==T_NUMBER){m.numberMode=s->numberMode;m.numberBorder=s->numberBorder;}
        if(m.type==T_HIGHLIGHT){m.width=(float)s->highlightWidth;m.opacity=s->highlightOpacity;}
        if(m.type==T_TEXT||m.type==T_LENGTH||m.type==T_NUMBER){
            m.font=s->font;
            if(m.type==T_LENGTH||m.type==T_NUMBER){m.width=s->width;m.style=s->style;}
            if(m.type==T_TEXT){
                m.textBackground=s->textBackground;m.textBold=s->textBold;m.textItalic=s->textItalic;
                m.textBorder=s->textBorder;m.textStrike=s->textStrike;
            }
        }else{m.width=s->width;m.style=s->style;}
        InvalidateRect(s->canvas,nullptr,FALSE);
    }
    RefreshToolButtons(s);
}
static void LoadSelectedProperties(EditorState*s){
    if(s->selected<0||s->selected>=(int)s->marks.size())return;
    const Mark&m=s->marks[s->selected];
    s->color=m.color;s->width=m.width;s->style=m.style;s->font=m.font;s->numberMode=m.numberMode;s->numberBorder=m.numberBorder;if(m.type==T_HIGHLIGHT){s->highlightWidth=(int)m.width;s->highlightOpacity=m.opacity;}
    if(m.type==T_TEXT){
        s->textBackground=m.textBackground;s->textBold=m.textBold;s->textItalic=m.textItalic;
        s->textBorder=m.textBorder;s->textStrike=m.textStrike;
    }
    if(s->textEdit&&(m.type==T_TEXT||m.type==T_LENGTH)){
        s->textPlaceholder=false;
        Mark& editable=s->marks[s->selected];
        editable.text=(editable.type==T_LENGTH)?NormalizeSingleLineText(editable.text):NormalizeTextNewlines(editable.text);
        const std::wstring editText=(editable.type==T_LENGTH)?editable.text:ToEditNewlines(editable.text);
        SetWindowTextW(s->textEdit,editText.c_str());
    }
    RefreshToolButtons(s);
}
// 把所有标记与底图做并集；若标记越过原图边缘，则扩展画布并平移底图/标记，确保保存后不会裁掉内容。
static std::unique_ptr<Bitmap> BuildExpandedAnnotatedBitmap(EditorState* s){
    if(!s||!s->base)return nullptr;
    const REAL baseW=(REAL)s->base->GetWidth(), baseH=(REAL)s->base->GetHeight();
    REAL minX=0.0f,minY=0.0f,maxX=baseW,maxY=baseH;
    for(const auto& mark:s->marks){
        if(mark.pts.empty())continue;
        const RectF b=MarkBounds(mark);
        // 只在标记确实越过原图边缘时扩展，避免仅靠近边缘的标记产生多余白边。
        const REAL pad=std::max(4.0f,mark.width*1.2f);
        if(b.X<0.0f)minX=std::min(minX,b.X-pad);
        if(b.Y<0.0f)minY=std::min(minY,b.Y-pad);
        if(b.X+b.Width>baseW)maxX=std::max(maxX,b.X+b.Width+pad);
        if(b.Y+b.Height>baseH)maxY=std::max(maxY,b.Y+b.Height+pad);
    }
    const LONG left=(LONG)floorf(minX),top=(LONG)floorf(minY);
    const LONG right=(LONG)ceilf(maxX),bottom=(LONG)ceilf(maxY);
    const LONGLONG outW=(LONGLONG)right-left,outH=(LONGLONG)bottom-top;
    // 防止意外远距离点击造成异常大的内存分配。
    if(outW<=0||outH<=0||outW>60000||outH>60000||outW*outH>200000000LL)return nullptr;
    std::unique_ptr<Bitmap> out;
    try {
        if(left==0&&top==0&&right==(LONG)baseW&&bottom==(LONG)baseH)
            out.reset(s->base->Clone(0,0,(INT)baseW,(INT)baseH,PixelFormat32bppARGB));
        else
            out.reset(new Bitmap((INT)outW,(INT)outH,PixelFormat32bppARGB));
    } catch (...) { return nullptr; }
    if(!out||out->GetLastStatus()!=Ok)return nullptr;
    Graphics g(out.get());
    g.SetSmoothingMode(SmoothingModeAntiAlias);
    g.SetInterpolationMode(InterpolationModeHighQualityBicubic);
    if(left!=0||top!=0||right!=(LONG)baseW||bottom!=(LONG)baseH){
        g.SetCompositingMode(CompositingModeSourceCopy);
        g.Clear(Color(255,255,255,255));
        g.SetCompositingMode(CompositingModeSourceOver);
        const REAL shiftX=(REAL)-left,shiftY=(REAL)-top;
        g.DrawImage(s->base.get(),shiftX,shiftY,baseW,baseH);
        g.TranslateTransform(shiftX,shiftY);
    }
    for(const auto& mark:s->marks)DrawMark(g,mark);
    return out;
}
static void FinishEditor(EditorState*s,bool save){
    if(!save)PostMessageW(s->owner,WM_APP+25,0,0);
    if(save){
        std::unique_ptr<Bitmap> out=BuildExpandedAnnotatedBitmap(s);
        if(!out){MessageBoxW(s->hwnd,L"图片扩展失败：标记范围过大或内存不足，请缩小标记范围后重试。",L"保存编辑图片",MB_ICONWARNING);return;}
        auto*r=new CaptureResult();
        if(!BitmapToPng(out.get(),r->png)||r->png.empty()){delete r;MessageBoxW(s->hwnd,L"图片编码失败，未保存本次修改。",L"保存编辑图片",MB_ICONWARNING);return;}
        r->recordId=s->recordId;r->recordLabel=s->recordLabel;
        if(s->recordId>0){int choice=MessageBoxW(s->hwnd,L"编辑完成，请选择保存方式：\n“是”：覆盖原图片记录\n“否”：另存为一条新图片记录\n“取消”：放弃本次保存。",L"保存编辑图片",MB_YESNOCANCEL|MB_ICONQUESTION);if(choice==IDCANCEL){delete r;DestroyWindow(s->hwnd);return;}if(choice==IDNO)r->recordLabel=L"__SAVE_AS__";}
        PostMessageW(s->owner,WM_EDITOR_SAVE,0,(LPARAM)r);
    }
    DestroyWindow(s->hwnd);
}
static void AddButton(HWND h,const wchar_t* text,int id,int x,int y,int w=48,int height=30){
    HWND b=CreateWindowW(L"BUTTON",text,WS_CHILD|WS_VISIBLE|BS_PUSHBUTTON|BS_OWNERDRAW,x,y,w,height,h,(HMENU)(INT_PTR)id,GetModuleHandleW(nullptr),nullptr);
    if(g_editorFont)SendMessageW(b,WM_SETFONT,(WPARAM)g_editorFont,TRUE);
}
static HWND AddLabel(HWND h,const wchar_t* text,int x,int y,int w,int height=16){
    HWND t=CreateWindowW(L"STATIC",text,WS_CHILD|WS_VISIBLE|SS_LEFT,x,y,w,height,h,nullptr,GetModuleHandleW(nullptr),nullptr);
    if(g_editorFontSmall)SendMessageW(t,WM_SETFONT,(WPARAM)g_editorFontSmall,TRUE);
    return t;
}

static LRESULT CALLBACK TextEditBorderProc(
    HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam,
    UINT_PTR subclassId, DWORD_PTR refData
){
    if (msg == WM_KEYDOWN || msg == WM_SYSKEYDOWN) {
        HWND parent = GetParent(hwnd);
        EditorState* state = parent ? Get(parent) : nullptr;
        const bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0;
        const bool shift=(GetKeyState(VK_SHIFT)&0x8000)!=0;
        const bool alt=(GetKeyState(VK_MENU)&0x8000)!=0;
        const wchar_t* action=MatchEditorToolShortcut((UINT)wParam,ctrl,shift,alt,true);
        if(state&&action&&DispatchEditorToolShortcut(state,action))return 0;
        if (wParam == VK_RETURN && state) {
            const bool altDown = (GetKeyState(VK_MENU) & 0x8000) != 0;
            if (altDown) {
                // 只有顶部共享属性输入框中的“文字”标记允许 Alt+Enter 换行。
                if (ActiveTextPropertyType(state) == T_TEXT) {
                    SendMessageW(hwnd, EM_REPLACESEL, TRUE, (LPARAM)L"\r\n");
                    SendMessageW(hwnd, EM_SCROLLCARET, 0, 0);
                }
                return 0;
            }
            // 普通 Enter 仍沿用原有行为：保存并关闭标记编辑窗口。
            FinishEditor(state, true);
            return 0;
        }
    }
    if ((msg == WM_CHAR || msg == WM_SYSCHAR) && (wParam == VK_RETURN || wParam == L'\r'))
        return 0;
    if(msg==WM_SETFOCUS){
        LRESULT result=DefSubclassProc(hwnd,msg,wParam,lParam);
        HWND parent=GetParent(hwnd);
        EditorState* state=parent?Get(parent):nullptr;
        if(state){
            if(state->textPlaceholder){state->textPlaceholder=false;SetWindowTextW(hwnd,L"");}
            if(state->canvas)InvalidateRect(state->canvas,nullptr,FALSE);
        }
        return result;
    }
    if(msg==WM_KILLFOCUS){
        LRESULT result=DefSubclassProc(hwnd,msg,wParam,lParam);
        HWND parent=GetParent(hwnd);
        EditorState* state=parent?Get(parent):nullptr;
        if(state){
            if(state->tool==T_TEXT&&state->selected<0&&GetWindowTextLengthW(hwnd)==0){
                state->textPlaceholder=true;
                SetWindowTextW(hwnd,L"放置后可编辑文字");
            }
            if(state->canvas)InvalidateRect(state->canvas,nullptr,FALSE);
        }
        return result;
    }
    return DefSubclassProc(hwnd,msg,wParam,lParam);
}

static void LayoutEditor(EditorState*s){
    RECT rc{}; GetClientRect(s->hwnd,&rc);
    int w=std::max(1,(int)rc.right), h=std::max(1,(int)rc.bottom);
    const int barTop=std::max(1,h-kBottomBarH);
    const int canvasH=std::max(1,barTop);
    MoveWindow(s->canvas,0,0,w,canvasH,FALSE);

    const bool hasSelected=(s->tool==T_SELECT&&s->selected>=0&&s->selected<(int)s->marks.size());
    int propertyTool=s->tool;
    if(hasSelected)propertyTool=s->marks[s->selected].type;
    const bool colorOn=(propertyTool==T_HIGHLIGHT||propertyTool==T_PEN||propertyTool==T_RECT||propertyTool==T_ELLIPSE||propertyTool==T_CIRCLE||propertyTool==T_TEXT||propertyTool==T_DOODLE||propertyTool==T_ARROW||propertyTool==T_LENGTH||propertyTool==T_NUMBER);
    const bool widthOn=(propertyTool==T_LENGTH||propertyTool==T_NUMBER||propertyTool==T_PEN||propertyTool==T_RECT||propertyTool==T_ELLIPSE||propertyTool==T_CIRCLE||propertyTool==T_DOODLE||propertyTool==T_ARROW);
    const bool styleOn=(propertyTool==T_LENGTH||propertyTool==T_NUMBER||propertyTool==T_PEN||propertyTool==T_RECT||propertyTool==T_ELLIPSE||propertyTool==T_CIRCLE||propertyTool==T_ARROW||propertyTool==T_DOODLE);
    const bool fontOn=(propertyTool==T_TEXT||propertyTool==T_LENGTH||propertyTool==T_NUMBER);
    const bool textOn=(propertyTool==T_TEXT||propertyTool==T_LENGTH);
    const bool mosaicOn=(propertyTool==T_MOSAIC);
    const bool highlightOn=(propertyTool==T_HIGHLIGHT);
    const bool numberOn=(propertyTool==T_NUMBER);
    const bool textDecorOn=(propertyTool==T_TEXT);

    const int colorIds[]={C_RED,C_YELLOW,C_BLUE,C_GREEN,C_BLACK,C_PURPLE};
    const int widthIds[]={C_WIDTH7,C_WIDTH4,C_WIDTH2};
    const int styleIds[]={C_SOLID,C_DASH,C_DOT};
    const int fontIds[]={C_FONT36,C_FONT26,C_FONT18};
    const int mosaicIds[]={C_MOSAIC8,C_MOSAIC12,C_MOSAIC18};
    const int hlWidthIds[]={C_HL_WIDTH8,C_HL_WIDTH11,C_HL_WIDTH14};
    const int hlOpacityIds[]={C_HL_OP30,C_HL_OP45,C_HL_OP60};
    const int numberModeIds[]={C_NUM_ALPHA,C_NUM_DIGIT};
    const int numberBorderIds[]={C_NUM_CIRCLE,C_NUM_SQUARE,C_NUM_NONE};
    const int textBgIds[]={C_TXBG_NONE,C_TXBG_WHITE,C_TXBG_BLUE,C_TXBG_YELLOW,C_TXBG_RED,C_TXBG_GRAY};
    const int textStyleIds[]={C_TEXT_NORMAL,C_TEXT_BOLD,C_TEXT_ITALIC,C_TEXT_BORDER,C_TEXT_STRIKE};
    auto hideGroup=[&](const int* ids,int n){for(int i=0;i<n;i++){HWND b=GetDlgItem(s->hwnd,ids[i]);if(b)ShowWindow(b,SW_HIDE);}};

    const int propY=barTop+70, propH=32, gap=4, groupGap=18;
    const int colorW=6*25+5*gap, widthW=3*34+2*gap, styleW=widthW, fontW=widthW, mosaicW=widthW;
    const int editW=std::clamp(w-760,150,220), textBgW=6*25+5*3, textStyleW=5*30+4*3;
    const int numModeButtonW=54;
    const int numModeW=2*numModeButtonW+gap, numBorderW=3*34+2*gap;
    int groups=(colorOn?1:0)+(widthOn?1:0)+(styleOn?1:0)+(fontOn?1:0)+(textOn?1:0)+(mosaicOn?1:0)+(highlightOn?2:0)+(numberOn?2:0)+(textDecorOn?2:0);
    int contentW=(colorOn?colorW:0)+(widthOn?widthW:0)+(styleOn?styleW:0)+(fontOn?fontW:0)+(textOn?editW:0)+(mosaicOn?mosaicW:0)+(highlightOn?widthW*2:0)+(numberOn?(numModeW+numBorderW):0)+(textDecorOn?(textBgW+textStyleW):0);
    if(groups>1)contentW+=(groups-1)*groupGap;
    const int propLeft=std::max(8,(w-contentW)/2);
    int gx=propLeft;
    auto beginGroup=[&](int groupW)->int{int x=gx;gx+=groupW+groupGap;return x;};
    const int rowY=propY+(propH-28)/2;

    if(colorOn){int x=beginGroup(colorW);for(int i=0;i<6;i++){HWND b=GetDlgItem(s->hwnd,colorIds[i]);if(b){MoveWindow(b,x+i*(25+gap),rowY,25,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}}else hideGroup(colorIds,6);
    if(widthOn){int x=beginGroup(widthW);for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,widthIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}}else hideGroup(widthIds,3);
    if(styleOn){int x=beginGroup(styleW);for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,styleIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}}else hideGroup(styleIds,3);
    if(fontOn){int x=beginGroup(fontW);for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,fontIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}}else hideGroup(fontIds,3);
    if(mosaicOn){int x=beginGroup(mosaicW);for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,mosaicIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}}else hideGroup(mosaicIds,3);
    if(highlightOn){
        int x=beginGroup(widthW); for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,hlWidthIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}
        x=beginGroup(widthW); for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,hlOpacityIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}
    }else{hideGroup(hlWidthIds,3);hideGroup(hlOpacityIds,3);}
    if(numberOn){
        int x=beginGroup(numModeW);for(int i=0;i<2;i++){HWND b=GetDlgItem(s->hwnd,numberModeIds[i]);if(b){MoveWindow(b,x+i*(numModeButtonW+gap),rowY,numModeButtonW,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}
        x=beginGroup(numBorderW);for(int i=0;i<3;i++){HWND b=GetDlgItem(s->hwnd,numberBorderIds[i]);if(b){MoveWindow(b,x+i*(34+gap),rowY,34,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}
    }else{hideGroup(numberModeIds,2);hideGroup(numberBorderIds,3);}
    if(textDecorOn){
        int x=beginGroup(textBgW);
        for(int i=0;i<6;i++){HWND b=GetDlgItem(s->hwnd,textBgIds[i]);if(b){MoveWindow(b,x+i*(25+3),rowY,25,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}
        x=beginGroup(textStyleW);
        for(int i=0;i<5;i++){HWND b=GetDlgItem(s->hwnd,textStyleIds[i]);if(b){MoveWindow(b,x+i*(30+3),rowY,30,28,TRUE);ShowWindow(b,SW_SHOWNOACTIVATE);}}
    }else{hideGroup(textBgIds,6);hideGroup(textStyleIds,5);}

    if(s->textEdit){
        if(textOn){
            int x=beginGroup(editW);
            MoveWindow(s->textEdit,x,propY+1,editW,propH-2,TRUE);
            HRGN rgn=CreateRoundRectRgn(1,1,editW-1,propH-2,10,10);
            if(rgn)SetWindowRgn(s->textEdit,rgn,TRUE);
            RECT fmtRc{8,4,editW-8,propH-6};SendMessageW(s->textEdit,EM_SETRECT,0,(LPARAM)&fmtRc);
            ShowWindow(s->textEdit,SW_SHOWNOACTIVATE);
        }else ShowWindow(s->textEdit,SW_HIDE);
    }

    const int toolIds[]={C_SELECT,C_CROP,C_PEN,C_RECT,C_ELLIPSE,C_CIRCLE,C_TEXT,C_DOODLE,C_HIGHLIGHT,C_ARROW,C_LENGTH,C_NUMBER,C_MOSAIC,C_UNDO,C_REDO,C_DELETE,C_CLEAR,C_LONG,C_OCR,C_TRANSLATE};
    const int count=(int)(sizeof(toolIds)/sizeof(toolIds[0]));
    const int saveW=36,cancelW=36,actionGap=5,toolGap=3,groupExtra=12;
    const int saveX=w-12-saveW;
    const int cancelX=saveX-actionGap-cancelW;
    const int toolRight=cancelX-12;
    const int toolLeftLimit=12;
    const int available=std::max(1,toolRight-toolLeftLimit-(count-1)*toolGap-groupExtra);
    const int buttonW=std::clamp(available/count,28,38);
    const int totalTools=count*buttonW+(count-1)*toolGap+groupExtra;
    const int toolLeft=std::max(toolLeftLimit,toolLeftLimit+(toolRight-toolLeftLimit-totalTools)/2);
    const int buttonH=40,toolY=barTop+7;
    int x=toolLeft;
    for(int i=0;i<count;i++){
        if(i==13)x+=groupExtra;
        HWND b=GetDlgItem(s->hwnd,toolIds[i]);
        if(b){MoveWindow(b,x,toolY,buttonW,buttonH,TRUE);ShowWindow(b,SW_SHOW);}
        x+=buttonW+toolGap;
    }
    s->barSepX=toolLeft+13*buttonW+12*toolGap+groupExtra/2;
    HWND sv=GetDlgItem(s->hwnd,C_SAVE),cn=GetDlgItem(s->hwnd,C_CANCEL);
    if(sv){MoveWindow(sv,saveX,toolY,saveW,buttonH,TRUE);ShowWindow(sv,SW_SHOW);}
    if(cn){MoveWindow(cn,cancelX,toolY,cancelW,buttonH,TRUE);ShowWindow(cn,SW_SHOW);}

    SetWindowPos(s->canvas,HWND_BOTTOM,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER);
    RedrawWindow(s->hwnd,nullptr,nullptr,RDW_INVALIDATE|RDW_ALLCHILDREN|RDW_UPDATENOW);
    if(s->canvas){InvalidateRect(s->canvas,nullptr,FALSE);UpdateWindow(s->canvas);}
}

static void EditorRoundRect(HDC dc,const RECT& rc,COLORREF fill,COLORREF border,int radius=8){
    Graphics g(dc);g.SetSmoothingMode(SmoothingModeAntiAlias);
    REAL x=(REAL)rc.left+.5f,y=(REAL)rc.top+.5f,w=(REAL)(rc.right-rc.left)-1,h=(REAL)(rc.bottom-rc.top)-1;
    if(w<=0||h<=0)return;
    REAL d=std::min((REAL)radius*2,std::min(w,h));GraphicsPath path;
    path.AddArc(x,y,d,d,180,90);path.AddArc(x+w-d,y,d,d,270,90);path.AddArc(x+w-d,y+h-d,d,d,0,90);path.AddArc(x,y+h-d,d,d,90,90);path.CloseFigure();
    SolidBrush b(Color(255,GetRValue(fill),GetGValue(fill),GetBValue(fill)));g.FillPath(&b,&path);
    Pen pen(Color(255,GetRValue(border),GetGValue(border),GetBValue(border)),1);g.DrawPath(&pen,&path);
}
static bool IsToolButton(int id){
    return id==C_SELECT||id==C_CROP||id==C_PEN||id==C_RECT||id==C_ELLIPSE||id==C_CIRCLE||id==C_TEXT||id==C_DOODLE||id==C_ARROW||id==C_LENGTH||id==C_NUMBER||id==C_MOSAIC||id==C_HIGHLIGHT;
}
static bool EditorButtonActive(EditorState* s,int id){
    if(id==C_CROP)return s->tool==T_CROP;
    if(id==C_SELECT)return s->tool==T_SELECT;
    if(id==C_PEN)return s->tool==T_PEN;
    if(id==C_RECT)return s->tool==T_RECT;
    if(id==C_ELLIPSE)return s->tool==T_ELLIPSE;
    if(id==C_CIRCLE)return s->tool==T_CIRCLE;
    if(id==C_TEXT)return s->tool==T_TEXT;
    if(id==C_DOODLE)return s->tool==T_DOODLE;
    if(id==C_ARROW)return s->tool==T_ARROW;
    if(id==C_LENGTH)return s->tool==T_LENGTH;
    if(id==C_NUMBER)return s->tool==T_NUMBER;
    if(id==C_MOSAIC)return s->tool==T_MOSAIC;
    if(id==C_HIGHLIGHT)return s->tool==T_HIGHLIGHT;
    if(id==C_RED)return s->color.GetR()>190&&s->color.GetG()<100&&s->color.GetB()<100;
    if(id==C_YELLOW)return s->color.GetR()>190&&s->color.GetG()>150&&s->color.GetB()<80;
    if(id==C_BLUE)return s->color.GetB()>150&&s->color.GetR()<100;
    if(id==C_GREEN)return s->color.GetG()>130&&s->color.GetR()<120;
    if(id==C_BLACK)return s->color.GetR()<60&&s->color.GetG()<60;
    if(id==C_PURPLE)return s->color.GetB()>120&&s->color.GetR()>100&&s->color.GetG()<120;
    if(id==C_WIDTH7)return s->width==7;if(id==C_WIDTH4)return s->width==4;if(id==C_WIDTH2)return s->width==2;
    if(id==C_SOLID)return s->style==0;if(id==C_DASH)return s->style==1;if(id==C_DOT)return s->style==2;
    if(id==C_FONT36)return s->font==36;if(id==C_FONT26)return s->font==26;if(id==C_FONT18)return s->font==18;
    if(id==C_MOSAIC8)return s->mosaicCell==8;if(id==C_MOSAIC12)return s->mosaicCell==12;if(id==C_MOSAIC18)return s->mosaicCell==18;
    if(id==C_HL_WIDTH8)return s->highlightWidth==8;if(id==C_HL_WIDTH11)return s->highlightWidth==11;if(id==C_HL_WIDTH14)return s->highlightWidth==14;
    if(id==C_HL_OP30)return s->highlightOpacity==30;if(id==C_HL_OP45)return s->highlightOpacity==45;if(id==C_HL_OP60)return s->highlightOpacity==60;
    if(id==C_NUM_ALPHA)return s->numberMode==0;if(id==C_NUM_DIGIT)return s->numberMode==1;
    if(id==C_NUM_CIRCLE)return s->numberBorder==0;if(id==C_NUM_SQUARE)return s->numberBorder==1;if(id==C_NUM_NONE)return s->numberBorder==2;
    if(id==C_TXBG_NONE)return s->textBackground<0;
    if(id==C_TXBG_WHITE)return s->textBackground==0;if(id==C_TXBG_BLUE)return s->textBackground==1;
    if(id==C_TXBG_YELLOW)return s->textBackground==2;if(id==C_TXBG_RED)return s->textBackground==3;if(id==C_TXBG_GRAY)return s->textBackground==4;
    if(id==C_TEXT_NORMAL)return !s->textBold&&!s->textItalic&&!s->textBorder&&!s->textStrike;
    if(id==C_TEXT_BOLD)return s->textBold;if(id==C_TEXT_ITALIC)return s->textItalic;
    if(id==C_TEXT_BORDER)return s->textBorder;if(id==C_TEXT_STRIKE)return s->textStrike;
    return false;
}
static COLORREF EditorButtonColor(int id){
    switch(id){case C_RED:return RGB(229,57,53);case C_YELLOW:return RGB(255,193,7);case C_BLUE:return RGB(30,136,229);case C_GREEN:return RGB(67,160,71);case C_BLACK:return RGB(25,28,33);case C_PURPLE:return RGB(142,68,173);default:return RGB(0,0,0);}
}
static void DrawToolGlyph(Graphics& g,int id,const RECT& r,COLORREF fg){
    Pen p(Color(255,GetRValue(fg),GetGValue(fg),GetBValue(fg)),2.0f);p.SetLineCap(LineCapRound,LineCapRound,DashCapRound);p.SetLineJoin(LineJoinRound);
    SolidBrush sb(Color(255,GetRValue(fg),GetGValue(fg),GetBValue(fg)));
    REAL cx=(r.left+r.right)/2.0f,cy=(r.top+r.bottom)/2.0f;
    if(id==C_SELECT){
        PointF pts[]={PointF(cx-7,cy-9),PointF(cx-6,cy+7),PointF(cx-1.5f,cy+3),PointF(cx+1.5f,cy+10),PointF(cx+5,cy+8.5f),PointF(cx+1.5f,cy+1.5f),PointF(cx+8,cy+1.5f)};
        g.DrawLines(&p,pts,7);
    }else if(id==C_CROP){
        g.DrawLine(&p,cx-9,cy-4,cx-9,cy-9);
        g.DrawLine(&p,cx-9,cy-9,cx-4,cy-9);
        g.DrawLine(&p,cx+4,cy-9,cx+9,cy-9);
        g.DrawLine(&p,cx+9,cy-9,cx+9,cy-4);
        g.DrawLine(&p,cx-9,cy+4,cx-9,cy+9);
        g.DrawLine(&p,cx-9,cy+9,cx-4,cy+9);
        g.DrawLine(&p,cx+4,cy+9,cx+9,cy+9);
        g.DrawLine(&p,cx+9,cy+9,cx+9,cy+4);
        g.DrawLine(&p,cx-4,cy+4,cx+4,cy-4);
    }else if(id==C_PEN){
        g.DrawLine(&p,cx-8,cy+7,cx+6,cy-7);
        g.DrawLine(&p,cx-9,cy+9,cx-5,cy+7);
    }else if(id==C_RECT){g.DrawRectangle(&p,cx-9.0f,cy-7.0f,18.0f,14.0f);}
    else if(id==C_ELLIPSE){g.DrawEllipse(&p,cx-10.0f,cy-7.0f,20.0f,14.0f);}
    else if(id==C_CIRCLE){g.DrawEllipse(&p,cx-8.0f,cy-8.0f,16.0f,16.0f);}
    else if(id==C_TEXT){Font f(L"Microsoft YaHei UI",16,FontStyleBold,UnitPixel);g.DrawString(L"T",1,&f,PointF(cx-5.5f,cy-10),&sb);}
    else if(id==C_DOODLE){PointF pts[]={PointF(cx-10,cy+3),PointF(cx-6,cy-7),PointF(cx-2,cy+5),PointF(cx+2,cy-5),PointF(cx+7,cy+3),PointF(cx+10,cy-4)};g.DrawLines(&p,pts,6);}
    else if(id==C_ARROW){g.DrawLine(&p,cx-10,cy+6,cx+8,cy-6);g.DrawLine(&p,cx+8,cy-6,cx+2,cy-6);g.DrawLine(&p,cx+8,cy-6,cx+7,cy+0.5f);}
    else if(id==C_LENGTH){g.DrawLine(&p,cx-10,cy,cx+10,cy);g.DrawLine(&p,cx-10,cy,cx-5,cy-4);g.DrawLine(&p,cx-10,cy,cx-5,cy+4);g.DrawLine(&p,cx+10,cy,cx+5,cy-4);g.DrawLine(&p,cx+10,cy,cx+5,cy+4);}
    else if(id==C_NUMBER){g.DrawEllipse(&p,RectF(cx-9.0f,cy-9.0f,18.0f,18.0f));Font f(L"Microsoft YaHei UI",11,FontStyleBold,UnitPixel);g.DrawString(L"1",1,&f,PointF(cx-3.5f,cy-7.0f),&sb);}
    else if(id==C_MOSAIC){
        // 留白更明显的像素块图案，避免原 3×3 网格过于密集。
        SolidBrush pixel(Color(255,GetRValue(fg),GetGValue(fg),GetBValue(fg)));
        const REAL tile=5.0f;
        g.FillRectangle(&pixel,cx-8.0f,cy-7.0f,tile,tile);
        g.FillRectangle(&pixel,cx+1.0f,cy-7.0f,tile,tile);
        g.FillRectangle(&pixel,cx-8.0f,cy+2.0f,tile,tile);
        g.FillRectangle(&pixel,cx+1.0f,cy+2.0f,tile,tile);
    }
    else if(id==C_HIGHLIGHT){Pen hp(Color(150,GetRValue(fg),GetGValue(fg),GetBValue(fg)),7.0f);hp.SetLineCap(LineCapRound,LineCapRound,DashCapRound);g.DrawLine(&hp,cx-9,cy+5,cx+8,cy-5);}
    else if(id==C_UNDO||id==C_REDO){
        // 重新绘制为更清晰的回转箭头：撤销向左回转，重做向右回转。
        const bool redo=(id==C_REDO);
        GraphicsPath path;
        if(!redo){
            path.AddBezier(PointF(cx+7.0f,cy+7.0f),PointF(cx+8.0f,cy-2.0f),PointF(cx+1.0f,cy-8.0f),PointF(cx-6.0f,cy-4.0f));
            g.DrawPath(&p,&path);
            g.DrawLine(&p,cx-6.0f,cy-4.0f,cx-1.0f,cy-9.0f);
            g.DrawLine(&p,cx-6.0f,cy-4.0f,cx+1.0f,cy-3.0f);
        }else{
            path.AddBezier(PointF(cx-7.0f,cy+7.0f),PointF(cx-8.0f,cy-2.0f),PointF(cx-1.0f,cy-8.0f),PointF(cx+6.0f,cy-4.0f));
            g.DrawPath(&p,&path);
            g.DrawLine(&p,cx+6.0f,cy-4.0f,cx+1.0f,cy-9.0f);
            g.DrawLine(&p,cx+6.0f,cy-4.0f,cx-1.0f,cy-3.0f);
        }
    }else if(id==C_DELETE){
        g.DrawLine(&p,cx-6,cy-5,cx+6,cy-5);
        g.DrawLine(&p,cx-2.5f,cy-5,cx-2.5f,cy-8);
        g.DrawLine(&p,cx+2.5f,cy-5,cx+2.5f,cy-8);
        g.DrawLine(&p,cx-2.5f,cy-8,cx+2.5f,cy-8);
        g.DrawLine(&p,cx-5,cy-5,cx-4,cy+8);
        g.DrawLine(&p,cx+5,cy-5,cx+4,cy+8);
        g.DrawLine(&p,cx-4,cy+8,cx+4,cy+8);
    }else if(id==C_CLEAR){
        Font f(L"Microsoft YaHei UI",15,FontStyleBold,UnitPixel);
        RectF textBox(cx-11.0f,cy-11.0f,22.0f,22.0f);StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"清",1,&f,textBox,&fmt,&sb);
    }else if(id==C_LONG){
        // 长截图：竖直上下双向箭头，表达连续向上/向下滚动。
        g.DrawLine(&p,cx,cy-5.0f,cx,cy+5.0f);
        g.DrawLine(&p,cx,cy-9.0f,cx-4.0f,cy-5.0f);
        g.DrawLine(&p,cx,cy-9.0f,cx+4.0f,cy-5.0f);
        g.DrawLine(&p,cx,cy+9.0f,cx-4.0f,cy+5.0f);
        g.DrawLine(&p,cx,cy+9.0f,cx+4.0f,cy+5.0f);
    }else if(id==C_OCR){
        g.DrawRectangle(&p,cx-9.0f,cy-8.0f,18.0f,16.0f);
        g.DrawLine(&p,cx-5,cy-3,cx+5,cy-3);
        g.DrawLine(&p,cx-5,cy+1,cx+3,cy+1);
        g.DrawLine(&p,cx-5,cy+5,cx+1,cy+5);
    }else if(id==C_TRANSLATE){
        // 图片识别/翻译图标采用示例中的“图片缩略图 + A 标识”样式。
        g.DrawRectangle(&p,cx-9.0f,cy-7.0f,14.0f,13.0f);
        g.DrawEllipse(&p,cx-5.5f,cy-4.5f,3.0f,3.0f);
        PointF mountain[]={PointF(cx-7.0f,cy+4.0f),PointF(cx-3.0f,cy),PointF(cx,cy+3.0f),PointF(cx+2.0f,cy+1.0f)};
        g.DrawLines(&p,mountain,4);
        g.DrawRectangle(&p,cx+1.0f,cy-9.0f,9.0f,9.0f);
        Font f(L"Microsoft YaHei UI",7,FontStyleBold,UnitPixel);
        g.DrawString(L"A",1,&f,PointF(cx+2.0f,cy-9.0f),&sb);
    }else if(id==C_SAVE){
        g.DrawRectangle(&p,cx-9.0f,cy-9.0f,18.0f,18.0f);
        g.DrawRectangle(&p,cx-5.0f,cy-8.0f,10.0f,5.0f);
        g.DrawRectangle(&p,cx-5.0f,cy+1.0f,10.0f,6.0f);
    }else if(id==C_CANCEL){
        g.DrawLine(&p,cx-7.0f,cy-7.0f,cx+7.0f,cy+7.0f);
        g.DrawLine(&p,cx+7.0f,cy-7.0f,cx-7.0f,cy+7.0f);
    }
}
static void DrawEditorButton(EditorState* s,const DRAWITEMSTRUCT* d){
    const int id=(int)d->CtlID;
    const bool active=EditorButtonActive(s,id);
    const bool hot=(d->itemState&ODS_HOTLIGHT)!=0;
    const bool down=(d->itemState&ODS_SELECTED)!=0;
    RECT r=d->rcItem;InflateRect(&r,-1,-1);
    if(r.right<=r.left||r.bottom<=r.top)return;
    const bool isProp=(id>=C_RED&&id<=C_PURPLE)||
        (id>=C_WIDTH7&&id<=C_DOT)||(id>=C_FONT36&&id<=C_FONT18)||
        (id>=C_MOSAIC8&&id<=C_MOSAIC18)||(id>=C_HL_WIDTH8&&id<=C_TEXT_STRIKE);
    const bool isTool=IsToolButton(id);
    COLORREF bg=kUiCard,edge=kUiCard,fg=kUiText;
    int radius=8;
    if(id==C_SAVE){bg=down?RGB(44,95,222):kUiAccent;edge=bg;fg=RGB(255,255,255);}
    else if(id==C_CANCEL){bg=down?kUiHover:(hot?kUiHover:kUiCard);edge=bg;fg=kUiSub;}
    else if(isProp){bg=active?kUiAccentSoft:(hot?kUiHover:kUiCard);edge=bg;}
    else{bg=active?kUiAccentSoft:(hot?kUiHover:kUiCard);edge=bg;if((id==C_DELETE||id==C_CLEAR)&&(hot||down))fg=kUiDanger;}
    if(active&&isTool)fg=kUiAccent;
    EditorRoundRect(d->hDC,r,bg,edge,radius);

    Graphics g(d->hDC);g.SetSmoothingMode(SmoothingModeAntiAlias);
    const REAL cx=(r.left+r.right)/2.0f,cy=(r.top+r.bottom)/2.0f;
    const Color glyphColor(255,GetRValue(fg),GetGValue(fg),GetBValue(fg));
    Pen glyphPen(glyphColor,1.8f);glyphPen.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
    SolidBrush glyphBrush(glyphColor);
    const bool hasIcon=isTool||id==C_UNDO||id==C_REDO||id==C_DELETE||id==C_CLEAR||id==C_LONG||id==C_OCR||id==C_TRANSLATE||id==C_SAVE||id==C_CANCEL;
    if(hasIcon){
        RECT iconRc=r;InflateRect(&iconRc,-4,-4);
        DrawToolGlyph(g,id,iconRc,fg);
    }else if(id>=C_RED&&id<=C_PURPLE){
        COLORREF c=EditorButtonColor(id);
        SolidBrush swatch(Color(255,GetRValue(c),GetGValue(c),GetBValue(c)));
        g.FillEllipse(&swatch,cx-7.0f,cy-7.0f,14.0f,14.0f);
        if(active){Pen ring(Color(255,GetRValue(kUiAccent),GetGValue(kUiAccent),GetBValue(kUiAccent)),1.8f);g.DrawEllipse(&ring,cx-10.0f,cy-10.0f,20.0f,20.0f);}
    }else if(id==C_WIDTH7||id==C_WIDTH4||id==C_WIDTH2){
        REAL sw=id==C_WIDTH7?5.5f:(id==C_WIDTH4?3.0f:1.5f);
        Pen sample(Color(255,GetRValue(kUiText),GetGValue(kUiText),GetBValue(kUiText)),sw);sample.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        g.DrawLine(&sample,(REAL)r.left+6.0f,cy,(REAL)r.right-6.0f,cy);
    }else if(id==C_SOLID||id==C_DASH||id==C_DOT){
        Pen sample(Color(255,GetRValue(kUiText),GetGValue(kUiText),GetBValue(kUiText)),2.0f);sample.SetLineCap(LineCapRound,LineCapRound,DashCapRound);
        if(id==C_DASH)sample.SetDashStyle(DashStyleDash);else if(id==C_DOT)sample.SetDashStyle(DashStyleDot);
        g.DrawLine(&sample,(REAL)r.left+6.0f,cy,(REAL)r.right-6.0f,cy);
    }else if(id==C_FONT36||id==C_FONT26||id==C_FONT18){
        const int fs=id==C_FONT36?20:(id==C_FONT26?16:13);
        Font f(L"Microsoft YaHei UI",(REAL)fs,FontStyleBold,UnitPixel);SolidBrush brush(Color(255,GetRValue(fg),GetGValue(fg),GetBValue(fg)));
        g.DrawString(L"A",1,&f,PointF(cx-5.0f,cy-fs*0.55f),&brush);
    }else if(id>=C_HL_WIDTH8&&id<=C_HL_WIDTH14){
        const REAL sw=id==C_HL_WIDTH8?3.0f:(id==C_HL_WIDTH11?5.0f:7.0f);
        const BYTE alpha=(BYTE)(std::clamp(s->highlightOpacity,1,100)*255/100);
        Pen sample(Color(alpha,s->color.GetR(),s->color.GetG(),s->color.GetB()),sw);
        sample.SetLineCap(LineCapRound,LineCapRound,DashCapRound);g.DrawLine(&sample,cx-10.0f,cy,cx+10.0f,cy);
    }else if(id>=C_HL_OP30&&id<=C_HL_OP60){
        const int op=id==C_HL_OP30?30:(id==C_HL_OP45?45:60);
        // 用棋盘底纹表现透明度；不显示文字，保持与上方工具栏一致的纯图标风格。
        SolidBrush light(Color(255,235,238,244)), dark(Color(255,205,211,222));
        g.FillRectangle(&light,cx-10.0f,cy-6.0f,20.0f,12.0f);
        g.FillRectangle(&dark,cx-10.0f,cy-6.0f,5.0f,6.0f);g.FillRectangle(&dark,cx,cy,5.0f,6.0f);
        SolidBrush sample(Color((BYTE)(op*255/100),s->color.GetR(),s->color.GetG(),s->color.GetB()));
        g.FillRectangle(&sample,cx-10.0f,cy-6.0f,20.0f,12.0f);
    }else if(id==C_NUM_ALPHA||id==C_NUM_DIGIT){
        const wchar_t* label=id==C_NUM_ALPHA?L"字母":L"数字";
        Font f(L"Microsoft YaHei UI",12.5f,FontStyleBold,UnitPixel);
        RectF tr((REAL)r.left+2.0f,(REAL)r.top+1.0f,(REAL)(r.right-r.left)-4.0f,(REAL)(r.bottom-r.top)-2.0f);StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(label,-1,&f,tr,&fmt,&glyphBrush);
    }else if(id==C_NUM_CIRCLE||id==C_NUM_SQUARE||id==C_NUM_NONE){
        if(id==C_NUM_CIRCLE)g.DrawEllipse(&glyphPen,cx-9.0f,cy-9.0f,18.0f,18.0f);
        else if(id==C_NUM_SQUARE)g.DrawRectangle(&glyphPen,cx-9.0f,cy-9.0f,18.0f,18.0f);
        Font f(L"Microsoft YaHei UI",10,FontStyleBold,UnitPixel);
        g.DrawString(L"A",1,&f,PointF(cx-4.0f,cy-7.0f),&glyphBrush);
    }else if(id==C_TXBG_NONE){
        // 空心 A + 斜杠表示无背景。
        Font f(L"Microsoft YaHei UI",14,FontStyleBold,UnitPixel);
        RectF tr(cx-8.0f,cy-10.0f,16.0f,20.0f);StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(L"A",1,&f,tr,&fmt,&glyphBrush);
        Pen slash(Color(255,GetRValue(kUiSub),GetGValue(kUiSub),GetBValue(kUiSub)),1.2f);
        g.DrawLine(&slash,cx-10.0f,cy+9.0f,cx+10.0f,cy-9.0f);
    }else if(id>=C_TXBG_WHITE&&id<=C_TXBG_GRAY){
        const COLORREF colors[]={RGB(255,255,255),RGB(55,126,232),RGB(255,220,75),RGB(235,76,76),RGB(135,142,153)};
        const COLORREF c=colors[id-C_TXBG_WHITE];
        SolidBrush checkerA(Color(255,238,241,246)),checkerB(Color(255,211,218,228));
        g.FillRectangle(&checkerA,cx-9.0f,cy-7.0f,18.0f,14.0f);
        g.FillRectangle(&checkerB,cx-9.0f,cy-7.0f,9.0f,7.0f);g.FillRectangle(&checkerB,cx,cy,9.0f,7.0f);
        SolidBrush bg(Color(205,GetRValue(c),GetGValue(c),GetBValue(c)));
        g.FillRectangle(&bg,cx-9.0f,cy-7.0f,18.0f,14.0f);
        Pen border(Color(255,GetRValue(active?kUiAccent:kUiSub),GetGValue(active?kUiAccent:kUiSub),GetBValue(active?kUiAccent:kUiSub)),active?1.8f:0.8f);
        g.DrawRectangle(&border,cx-9.0f,cy-7.0f,18.0f,14.0f);
    }else if(id==C_TEXT_NORMAL||id==C_TEXT_BOLD||id==C_TEXT_ITALIC||id==C_TEXT_BORDER||id==C_TEXT_STRIKE){
        const wchar_t* letter=L"A";INT fs=FontStyleRegular;
        if(id==C_TEXT_BOLD)fs=FontStyleBold;
        else if(id==C_TEXT_ITALIC)fs=FontStyleItalic;
        Font f(L"Microsoft YaHei UI",15,fs,UnitPixel);
        RectF tr(cx-7.0f,cy-11.0f,14.0f,22.0f);StringFormat fmt;
        fmt.SetAlignment(StringAlignmentCenter);fmt.SetLineAlignment(StringAlignmentCenter);
        g.DrawString(letter,1,&f,tr,&fmt,&glyphBrush);
        if(id==C_TEXT_BORDER)g.DrawRectangle(&glyphPen,cx-10.0f,cy-9.0f,20.0f,18.0f);
        if(id==C_TEXT_STRIKE)g.DrawLine(&glyphPen,cx-10.0f,cy+7.0f,cx+10.0f,cy+7.0f);
    }else if(id==C_MOSAIC8||id==C_MOSAIC12||id==C_MOSAIC18){
        const int cells=id==C_MOSAIC8?4:(id==C_MOSAIC12?3:2);
        const REAL sz=std::min(5.5f,20.0f/(REAL)cells),ox=cx-(REAL)cells*sz*0.5f,oy=cy-(REAL)cells*sz*0.5f;
        Pen grid(Color(255,GetRValue(kUiText),GetGValue(kUiText),GetBValue(kUiText)),0.8f);
        for(int yy=0;yy<cells;yy++)for(int xx=0;xx<cells;xx++){
            if(((xx+yy)&1)==0){SolidBrush cell(Color(255,GetRValue(kUiText),GetGValue(kUiText),GetBValue(kUiText)));g.FillRectangle(&cell,ox+xx*sz,oy+yy*sz,sz-0.7f,sz-0.7f);}
            else g.DrawRectangle(&grid,ox+xx*sz,oy+yy*sz,sz-0.7f,sz-0.7f);
        }
    }
}
static std::wstring EditorIniPath(){wchar_t app[MAX_PATH]{};GetEnvironmentVariableW(L"APPDATA",app,MAX_PATH);std::wstring d=app;d+=L"\\LinuoClipboard";CreateDirectoryW(d.c_str(),nullptr);return d+L"\\settings.ini";}
static void LoadEditorPrefs(EditorState*s){auto p=EditorIniPath();s->width=(float)GetPrivateProfileIntW(L"Annotation",L"Width",4,p.c_str());s->style=GetPrivateProfileIntW(L"Annotation",L"Style",0,p.c_str());s->font=(float)GetPrivateProfileIntW(L"Annotation",L"Font",26,p.c_str());s->mosaicCell=GetPrivateProfileIntW(L"Annotation",L"MosaicCell",12,p.c_str());DWORD rgb=GetPrivateProfileIntW(L"Annotation",L"Color",RGB(229,57,53),p.c_str());s->color=Color(255,GetRValue(rgb),GetGValue(rgb),GetBValue(rgb));if(s->width!=2&&s->width!=4&&s->width!=7)s->width=4;if(s->style<0||s->style>2)s->style=0;if(s->font!=18&&s->font!=26&&s->font!=36)s->font=26;if(s->mosaicCell!=8&&s->mosaicCell!=12&&s->mosaicCell!=18)s->mosaicCell=12;
s->highlightWidth=GetPrivateProfileIntW(L"Annotation",L"HighlightWidth",11,p.c_str());
s->highlightOpacity=GetPrivateProfileIntW(L"Annotation",L"HighlightOpacity",45,p.c_str());
s->numberMode=GetPrivateProfileIntW(L"Annotation",L"NumberMode",1,p.c_str());
s->numberBorder=GetPrivateProfileIntW(L"Annotation",L"NumberBorder",0,p.c_str());
if(s->highlightWidth!=8&&s->highlightWidth!=11&&s->highlightWidth!=14)s->highlightWidth=11;
if(s->highlightOpacity!=30&&s->highlightOpacity!=45&&s->highlightOpacity!=60)s->highlightOpacity=45;
if(s->numberMode<0||s->numberMode>1)s->numberMode=1;if(s->numberBorder<0||s->numberBorder>2)s->numberBorder=0;
s->textBackground=GetPrivateProfileIntW(L"Annotation",L"TextBackground",0,p.c_str());if(s->textBackground< -1||s->textBackground>4)s->textBackground=0;
s->textBold=GetPrivateProfileIntW(L"Annotation",L"TextBold",0,p.c_str())!=0;
s->textItalic=GetPrivateProfileIntW(L"Annotation",L"TextItalic",0,p.c_str())!=0;
s->textBorder=GetPrivateProfileIntW(L"Annotation",L"TextBorder",0,p.c_str())!=0;
s->textStrike=GetPrivateProfileIntW(L"Annotation",L"TextStrike",0,p.c_str())!=0;}
static void SaveEditorPrefs(EditorState*s){auto p=EditorIniPath();WritePrivateProfileStringW(L"Annotation",L"Width",std::to_wstring((int)s->width).c_str(),p.c_str());WritePrivateProfileStringW(L"Annotation",L"Style",std::to_wstring(s->style).c_str(),p.c_str());WritePrivateProfileStringW(L"Annotation",L"Font",std::to_wstring((int)s->font).c_str(),p.c_str());WritePrivateProfileStringW(L"Annotation",L"MosaicCell",std::to_wstring(s->mosaicCell).c_str(),p.c_str());COLORREF rgb=RGB(s->color.GetR(),s->color.GetG(),s->color.GetB());WritePrivateProfileStringW(L"Annotation",L"Color",std::to_wstring((DWORD)rgb).c_str(),p.c_str());
WritePrivateProfileStringW(L"Annotation",L"HighlightWidth",std::to_wstring(s->highlightWidth).c_str(),p.c_str());
WritePrivateProfileStringW(L"Annotation",L"HighlightOpacity",std::to_wstring(s->highlightOpacity).c_str(),p.c_str());
WritePrivateProfileStringW(L"Annotation",L"NumberMode",std::to_wstring(s->numberMode).c_str(),p.c_str());
WritePrivateProfileStringW(L"Annotation",L"NumberBorder",std::to_wstring(s->numberBorder).c_str(),p.c_str());
WritePrivateProfileStringW(L"Annotation",L"TextBackground",std::to_wstring(s->textBackground).c_str(),p.c_str());
WritePrivateProfileStringW(L"Annotation",L"TextBold",s->textBold?L"1":L"0",p.c_str());
WritePrivateProfileStringW(L"Annotation",L"TextItalic",s->textItalic?L"1":L"0",p.c_str());
WritePrivateProfileStringW(L"Annotation",L"TextBorder",s->textBorder?L"1":L"0",p.c_str());
WritePrivateProfileStringW(L"Annotation",L"TextStrike",s->textStrike?L"1":L"0",p.c_str());}

static LRESULT CALLBACK EditorProc(HWND h,UINT m,WPARAM w,LPARAM l){
    EditorState*s=Get(h);
    switch(m){
    case WM_NCCREATE:{auto*cs=(CREATESTRUCTW*)l;SetWindowLongPtrW(h,GWLP_USERDATA,(LONG_PTR)cs->lpCreateParams);return TRUE;}
    case WM_CREATE:{
        s=Get(h);s->hwnd=h;g_editorWindows.push_back(h);LoadEditorPrefs(s);HICON appIcon=(HICON)LoadImageW(GetModuleHandleW(nullptr),MAKEINTRESOURCEW(101),IMAGE_ICON,0,0,LR_DEFAULTSIZE);if(appIcon){SendMessageW(h,WM_SETICON,ICON_BIG,(LPARAM)appIcon);SendMessageW(h,WM_SETICON,ICON_SMALL,(LPARAM)appIcon);}
        g_editorFont=CreateFontW(-14,0,0,0,FW_NORMAL,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Microsoft YaHei UI");
        g_editorFontBold=CreateFontW(-14,0,0,0,FW_BOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Microsoft YaHei UI");
        g_editorFontSmall=CreateFontW(-11,0,0,0,FW_SEMIBOLD,FALSE,FALSE,FALSE,DEFAULT_CHARSET,OUT_DEFAULT_PRECIS,CLIP_DEFAULT_PRECIS,CLEARTYPE_QUALITY,DEFAULT_PITCH|FF_DONTCARE,L"Microsoft YaHei UI");
        const int toolIds[]={C_SELECT,C_CROP,C_PEN,C_RECT,C_ELLIPSE,C_CIRCLE,C_TEXT,C_DOODLE,C_HIGHLIGHT,C_ARROW,C_LENGTH,C_NUMBER,C_MOSAIC};
        const wchar_t* tips[]={L"选择并移动标记",L"框选图片区域并裁切",L"绘制直线",L"绘制矩形",L"绘制椭圆",L"按正方形比例绘制圆形",L"点击图片放置文字",L"连续自由涂鸦",L"荧光笔：半透明宽笔触",L"绘制箭头",L"绘制双箭头长度标记",L"依次放置序号（A-Z 或 1-20）",L"拖动框选区域并像素化"};
        for(int id:toolIds)AddButton(h,L"",id,8,84,36,40);
        AddButton(h,L"",C_OCR,0,0,36,40);AddButton(h,L"",C_TRANSLATE,0,0,36,40);
        const int colorIds[]={C_RED,C_YELLOW,C_BLUE,C_GREEN,C_BLACK,C_PURPLE};
        const wchar_t* colorTips[]={L"红色",L"黄色",L"蓝色",L"绿色",L"黑色",L"紫色"};
        for(int i=0;i<6;i++)AddButton(h,L"",colorIds[i],10+i*28,0,25,28);
        const int widths[]={C_WIDTH7,C_WIDTH4,C_WIDTH2};for(int i=0;i<3;i++)AddButton(h,L"",widths[i],10+i*38,0,34,28);
        const int styles[]={C_SOLID,C_DASH,C_DOT};for(int i=0;i<3;i++)AddButton(h,L"",styles[i],10+i*38,0,34,28);
        const int fonts[]={C_FONT36,C_FONT26,C_FONT18};for(int i=0;i<3;i++)AddButton(h,L"",fonts[i],10+i*38,0,34,28);
        const int mosaicIds[]={C_MOSAIC8,C_MOSAIC12,C_MOSAIC18};for(int i=0;i<3;i++)AddButton(h,L"",mosaicIds[i],10+i*38,0,34,28);
        const int hlWidths[]={C_HL_WIDTH8,C_HL_WIDTH11,C_HL_WIDTH14};for(int i=0;i<3;i++)AddButton(h,L"",hlWidths[i],0,0,34,28);
        const int hlOps[]={C_HL_OP30,C_HL_OP45,C_HL_OP60};for(int i=0;i<3;i++)AddButton(h,L"",hlOps[i],0,0,34,28);
        const int numModes[]={C_NUM_ALPHA,C_NUM_DIGIT};for(int i=0;i<2;i++)AddButton(h,L"",numModes[i],0,0,54,28);
        const int numBorders[]={C_NUM_CIRCLE,C_NUM_SQUARE,C_NUM_NONE};for(int i=0;i<3;i++)AddButton(h,L"",numBorders[i],0,0,34,28);
        const int textBgIds[]={C_TXBG_NONE,C_TXBG_WHITE,C_TXBG_BLUE,C_TXBG_YELLOW,C_TXBG_RED,C_TXBG_GRAY};
        for(int i=0;i<6;i++)AddButton(h,L"",textBgIds[i],0,0,25,28);
        const int textStyleIds[]={C_TEXT_NORMAL,C_TEXT_BOLD,C_TEXT_ITALIC,C_TEXT_BORDER,C_TEXT_STRIKE};
        for(int i=0;i<5;i++)AddButton(h,L"",textStyleIds[i],0,0,30,28);
        s->textEdit=CreateWindowExW(0,L"EDIT",L"",WS_CHILD|WS_TABSTOP|ES_MULTILINE|ES_AUTOVSCROLL|ES_WANTRETURN,0,0,250,30,h,(HMENU)C_TEXTINPUT,GetModuleHandleW(nullptr),nullptr);
        SetWindowPos(s->textEdit,nullptr,0,0,0,0,SWP_NOMOVE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOACTIVATE|SWP_FRAMECHANGED);
        SendMessageW(s->textEdit,EM_SETMARGINS,EC_LEFTMARGIN|EC_RIGHTMARGIN,MAKELPARAM(10,10));
        SetWindowSubclass(s->textEdit,TextEditBorderProc,1,0);
        if(g_editorFont)SendMessageW(s->textEdit,WM_SETFONT,(WPARAM)g_editorFont,TRUE);
        s->canvas=CreateWindowExW(0,CANVAS_CLASS,L"",WS_CHILD|WS_VISIBLE|WS_CLIPCHILDREN|WS_CLIPSIBLINGS,0,0,900,650,h,nullptr,GetModuleHandleW(nullptr),nullptr);
        AddButton(h,L"",C_UNDO,0,0,36,40);AddButton(h,L"",C_REDO,0,0,36,40);AddButton(h,L"",C_DELETE,0,0,36,40);AddButton(h,L"",C_CLEAR,0,0,36,40);AddButton(h,L"",C_LONG,0,0,36,40);
        AddButton(h,L"",C_SAVE,0,0,36,40);AddButton(h,L"",C_CANCEL,0,0,36,40);
        LayoutEditor(s);
        HWND tip=CreateWindowExW(WS_EX_TOPMOST,TOOLTIPS_CLASSW,nullptr,WS_POPUP|TTS_ALWAYSTIP|TTS_NOPREFIX,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,CW_USEDEFAULT,h,nullptr,GetModuleHandleW(nullptr),nullptr);
        if(tip){
            SendMessageW(tip,TTM_SETMAXTIPWIDTH,0,260);
            for(int i=0;i<13;i++){TOOLINFOW ti{sizeof(ti)};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=h;ti.uId=(UINT_PTR)GetDlgItem(h,toolIds[i]);ti.lpszText=(LPWSTR)tips[i];SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);}
            const int actionIds[]={C_UNDO,C_REDO,C_DELETE,C_CLEAR,C_LONG,C_OCR,C_TRANSLATE,C_SAVE,C_CANCEL};
            const wchar_t* actionTips[]={L"撤销上一步（Ctrl+Z）",L"重做上一步（Ctrl+Y）",L"删除选中的标注",L"清空全部标注",L"滚动长截图",L"识别图片文字",L"识别并翻译为简体中文",L"保存编辑结果",L"取消并关闭编辑器"};
            for(int i=0;i<9;i++){TOOLINFOW ti{sizeof(ti)};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=h;ti.uId=(UINT_PTR)GetDlgItem(h,actionIds[i]);ti.lpszText=(LPWSTR)actionTips[i];SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);}
            for(int i=0;i<6;i++){TOOLINFOW ti{sizeof(ti)};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=h;ti.uId=(UINT_PTR)GetDlgItem(h,colorIds[i]);ti.lpszText=(LPWSTR)colorTips[i];SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);}
            const int moreIds[]={C_WIDTH7,C_WIDTH4,C_WIDTH2,C_SOLID,C_DASH,C_DOT,C_FONT36,C_FONT26,C_FONT18,C_MOSAIC8,C_MOSAIC12,C_MOSAIC18};
            const wchar_t* moreTips[]={L"粗线（7 px）",L"中线（4 px）",L"细线（2 px）",L"实线",L"虚线",L"点线",L"大号文字（36 px）",L"中号文字（26 px）",L"小号文字（18 px）",L"细马赛克（8 px）",L"中马赛克（12 px）",L"粗马赛克（18 px）"};
            for(int i=0;i<12;i++){TOOLINFOW ti{sizeof(ti)};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=h;ti.uId=(UINT_PTR)GetDlgItem(h,moreIds[i]);ti.lpszText=(LPWSTR)moreTips[i];SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);}
            const int extraIds[]={C_HL_WIDTH8,C_HL_WIDTH11,C_HL_WIDTH14,C_HL_OP30,C_HL_OP45,C_HL_OP60,C_NUM_ALPHA,C_NUM_DIGIT,C_NUM_CIRCLE,C_NUM_SQUARE,C_NUM_NONE};
            const wchar_t* extraTips[]={L"荧光笔细笔触（8 px）",L"荧光笔中笔触（11 px）",L"荧光笔粗笔触（14 px）",L"荧光笔不透明度 30%",L"荧光笔不透明度 45%",L"荧光笔不透明度 60%",L"字母序号（A-Z）",L"数字序号（1-20）",L"圆圈字",L"方框字",L"无框字"};
            for(int i=0;i<11;i++){TOOLINFOW ti{sizeof(ti)};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=h;ti.uId=(UINT_PTR)GetDlgItem(h,extraIds[i]);ti.lpszText=(LPWSTR)extraTips[i];SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);}
            const int textIds[]={C_TXBG_NONE,C_TXBG_WHITE,C_TXBG_BLUE,C_TXBG_YELLOW,C_TXBG_RED,C_TXBG_GRAY,C_TEXT_NORMAL,C_TEXT_BOLD,C_TEXT_ITALIC,C_TEXT_BORDER,C_TEXT_STRIKE};
            const wchar_t* textTips[]={L"无背景",L"白色半透明背景",L"蓝色半透明背景",L"黄色半透明背景",L"红色半透明背景",L"灰色半透明背景",L"常规文字样式（清除其它文字效果）",L"文字加粗",L"文字斜体",L"文字加边框",L"文字加横线"};
            for(int i=0;i<11;i++){TOOLINFOW ti{sizeof(ti)};ti.uFlags=TTF_IDISHWND|TTF_SUBCLASS;ti.hwnd=h;ti.uId=(UINT_PTR)GetDlgItem(h,textIds[i]);ti.lpszText=(LPWSTR)textTips[i];SendMessageW(tip,TTM_ADDTOOLW,0,(LPARAM)&ti);}
        }
        RefreshToolButtons(s);return 0;
    }
    case WM_SIZE:if(s&&s->canvas)LayoutEditor(s);return 0;
    case WM_KEYDOWN:
        if (w == VK_RETURN && s) { FinishEditor(s, true); return 0; }
        if (w == VK_ESCAPE && s) { FinishEditor(s, false); return 0; }
        break;
    case WM_GETMINMAXINFO:{auto*mi=(MINMAXINFO*)l;mi->ptMinTrackSize.x=820;mi->ptMinTrackSize.y=620;return 0;}
    case WM_ERASEBKGND:{
        RECT rc{};GetClientRect(h,&rc);
        if (!g_editorBgBrush) RebuildEditorThemeBrushes();
        if (g_editorBgBrush) FillRect((HDC)w,&rc,g_editorBgBrush);
        return 1;
    }
    case WM_PAINT:{
        PAINTSTRUCT ps{};HDC dc=BeginPaint(h,&ps);
        RECT rc{};GetClientRect(h,&rc);
        int barTop=std::max(0,(int)rc.bottom-kBottomBarH);
        HBRUSH b=CreateSolidBrush(kUiBg);FillRect(dc,&rc,b);DeleteObject(b);
        RECT bar{0,barTop,rc.right,rc.bottom};
        HBRUSH wb=CreateSolidBrush(kUiCard);FillRect(dc,&bar,wb);DeleteObject(wb);
        HBRUSH lb=CreateSolidBrush(kUiLine);RECT topLine{0,barTop,rc.right,barTop+1};FillRect(dc,&topLine,lb);
        RECT rowLine{12,barTop+57,rc.right-12,barTop+58};FillRect(dc,&rowLine,lb);DeleteObject(lb);
        if(s&&s->barSepX>0){
            HBRUSH vb=CreateSolidBrush(kUiLineSoft);RECT vs{s->barSepX,barTop+13,s->barSepX+1,barTop+47};FillRect(dc,&vs,vb);DeleteObject(vb);
        }
        EndPaint(h,&ps);
        return 0;
    }
    case WM_CTLCOLORSTATIC:{
        HDC dc=(HDC)w;SetBkMode(dc,TRANSPARENT);SetTextColor(dc,kUiSub);
        if (!g_editorBgBrush) RebuildEditorThemeBrushes();
        return (LRESULT)(g_editorBgBrush ? g_editorBgBrush : GetStockObject(BLACK_BRUSH));
    }
    case WM_CTLCOLOREDIT:{
        HDC dc=(HDC)w;EditorState*st=Get(h);
        SetBkMode(dc,OPAQUE);SetBkColor(dc,kUiCard);
        SetTextColor(dc,(st&&st->textPlaceholder)?kUiLabel:kUiText);
        if (!g_editorCardBrush) RebuildEditorThemeBrushes();
        return (LRESULT)(g_editorCardBrush ? g_editorCardBrush : GetStockObject(WHITE_BRUSH));
    }
    case WM_DRAWITEM:{auto*d=(DRAWITEMSTRUCT*)l;if(d->CtlType==ODT_BUTTON){DrawEditorButton(s,d);return TRUE;}break;}
    case WM_COMMAND:if(!s)break;
        if(IsEditorPropertyButton(LOWORD(w)))ShowPropertyPreview(s);
        if(LOWORD(w)==C_TEXTINPUT&&HIWORD(w)==EN_CHANGE&&s->tool==T_SELECT&&s->selected>=0&&s->selected<(int)s->marks.size()&&(s->marks[s->selected].type==T_TEXT||s->marks[s->selected].type==T_LENGTH)){
            int n=GetWindowTextLengthW(s->textEdit);
            std::wstring raw((size_t)std::max(0,n)+1,L'\0');
            GetWindowTextW(s->textEdit,raw.data(),n+1);
            raw.resize((size_t)std::max(0,n));
            Mark& mark=s->marks[s->selected];
            std::wstring value=(mark.type==T_LENGTH)?NormalizeSingleLineText(raw):NormalizeTextNewlines(raw);
            const std::wstring editText=(mark.type==T_LENGTH)?value:ToEditNewlines(value);
            if(editText!=raw){
                DWORD selStart=0,selEnd=0;
                SendMessageW(s->textEdit,EM_GETSEL,(WPARAM)&selStart,(LPARAM)&selEnd);
                SetWindowTextW(s->textEdit,editText.c_str());
                const DWORD maxPos=(DWORD)editText.size();
                SendMessageW(s->textEdit,EM_SETSEL,(WPARAM)std::min(selStart,maxPos),(LPARAM)std::min(selEnd,maxPos));
            }
            mark.text=value;
            InvalidateRect(s->canvas,nullptr,FALSE);
            return 0;
        }
        switch(LOWORD(w)){
        case C_CROP:SelectTool(s,T_CROP);break;case C_SELECT:SelectTool(s,T_SELECT);break;case C_PEN:SelectTool(s,T_PEN);break;case C_RECT:SelectTool(s,T_RECT);break;case C_ELLIPSE:SelectTool(s,T_ELLIPSE);break;case C_CIRCLE:SelectTool(s,T_CIRCLE);break;case C_TEXT:SelectTool(s,T_TEXT);break;case C_DOODLE:SelectTool(s,T_DOODLE);break;case C_ARROW:SelectTool(s,T_ARROW);break;case C_LENGTH:SelectTool(s,T_LENGTH);break;case C_NUMBER:SelectTool(s,T_NUMBER);break;case C_MOSAIC:SelectTool(s,T_MOSAIC);break;case C_HIGHLIGHT:SelectTool(s,T_HIGHLIGHT);break;
        case C_RED:s->color=Color(255,229,57,53);UpdateSelected(s);SaveEditorPrefs(s);break;case C_YELLOW:s->color=Color(255,255,193,7);UpdateSelected(s);SaveEditorPrefs(s);break;case C_BLUE:s->color=Color(255,30,136,229);UpdateSelected(s);SaveEditorPrefs(s);break;case C_GREEN:s->color=Color(255,67,160,71);UpdateSelected(s);SaveEditorPrefs(s);break;case C_BLACK:s->color=Color(255,20,20,20);UpdateSelected(s);SaveEditorPrefs(s);break;case C_PURPLE:s->color=Color(255,142,68,173);UpdateSelected(s);SaveEditorPrefs(s);break;
        case C_WIDTH7:s->width=7;UpdateSelected(s);SaveEditorPrefs(s);break;case C_WIDTH4:s->width=4;UpdateSelected(s);SaveEditorPrefs(s);break;case C_WIDTH2:s->width=2;UpdateSelected(s);SaveEditorPrefs(s);break;
        case C_SOLID:s->style=0;UpdateSelected(s);SaveEditorPrefs(s);break;case C_DASH:s->style=1;UpdateSelected(s);SaveEditorPrefs(s);break;case C_DOT:s->style=2;UpdateSelected(s);SaveEditorPrefs(s);break;
        case C_FONT36:s->font=36;UpdateSelected(s);SaveEditorPrefs(s);break;case C_FONT26:s->font=26;UpdateSelected(s);SaveEditorPrefs(s);break;case C_FONT18:s->font=18;UpdateSelected(s);SaveEditorPrefs(s);break;
        case C_MOSAIC8:s->mosaicCell=8;SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_MOSAIC12:s->mosaicCell=12;SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_MOSAIC18:s->mosaicCell=18;SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_HL_WIDTH8:s->highlightWidth=8;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_HL_WIDTH11:s->highlightWidth=11;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_HL_WIDTH14:s->highlightWidth=14;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_HL_OP30:s->highlightOpacity=30;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_HL_OP45:s->highlightOpacity=45;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_HL_OP60:s->highlightOpacity=60;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_NUM_ALPHA:s->numberMode=0;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_NUM_DIGIT:s->numberMode=1;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_NUM_CIRCLE:s->numberBorder=0;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_NUM_SQUARE:s->numberBorder=1;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;case C_NUM_NONE:s->numberBorder=2;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TXBG_NONE:s->textBackground=-1;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TXBG_WHITE:s->textBackground=0;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TXBG_BLUE:s->textBackground=1;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TXBG_YELLOW:s->textBackground=2;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TXBG_RED:s->textBackground=3;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TXBG_GRAY:s->textBackground=4;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TEXT_NORMAL:s->textBold=false;s->textItalic=false;s->textBorder=false;s->textStrike=false;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TEXT_BOLD:s->textBold=!s->textBold;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TEXT_ITALIC:s->textItalic=!s->textItalic;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TEXT_BORDER:s->textBorder=!s->textBorder;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_TEXT_STRIKE:s->textStrike=!s->textStrike;UpdateSelected(s);SaveEditorPrefs(s);RefreshToolButtons(s);break;
        case C_UNDO:UndoEditor(s);break;case C_REDO:RedoEditor(s);break;
        case C_DELETE:if(s->selected>=0){s->marks.erase(s->marks.begin()+s->selected);s->selected=-1;InvalidateRect(s->canvas,nullptr,FALSE);}break;
        case C_CLEAR:if(MessageBoxW(h,L"确定清空全部标记吗？",L"清空标记",MB_YESNO|MB_ICONQUESTION)==IDYES){s->marks.clear();s->selected=-1;InvalidateRect(s->canvas,nullptr,FALSE);}break;
        case C_LONG:{
            if(!s->hasRect){MessageBoxW(h,L"长截图需要先框选一个可滚动区域。",L"滚动长截图",MB_ICONINFORMATION);break;}
            if(IsLongCaptureRunning()){MessageBoxW(h,L"已有长截图正在进行。",L"滚动长截图",MB_ICONINFORMATION);break;}
            if(MessageBoxW(h,L"即将自动滚动选中区域并采集长图。\n请将目标页面保持在前台；采集过程中按任意键即可结束。",L"滚动长截图",MB_OKCANCEL|MB_ICONINFORMATION)!=IDOK)break;
            bool keyMonitor=RegisterLongCaptureKeyboard(s->owner);
            if(!keyMonitor)MessageBoxW(h,L"键盘停止监听启动失败；长截图期间仍可点击主面板中的停止按钮。",L"提示",MB_ICONWARNING);
            if(StartLongCapture(s->owner,s->sourceRect)){PostMessageW(s->owner,WM_LONG_CAPTURE_STARTED,0,0);DestroyWindow(h);}
            else{UnregisterLongCaptureKeyboard();MessageBoxW(h,L"已有长截图正在进行。",L"滚动长截图",MB_ICONINFORMATION);}break;
        }
        case C_OCR:OpenOcrForCurrentCanvas(s,h);break;
        case C_TRANSLATE:OpenTranslateForCurrentCanvas(s,h);break;
        case C_SAVE:FinishEditor(s,true);break;case C_CANCEL:FinishEditor(s,false);break;
    }return 0;
    case WM_CLOSE:if(s)FinishEditor(s,false);return 0;
    case WM_DESTROY:
        if(s){ReleaseBackBuffer(s);delete s;}
        g_editorWindows.erase(std::remove(g_editorWindows.begin(),g_editorWindows.end(),h),g_editorWindows.end());
        if(g_editorFont){DeleteObject(g_editorFont);g_editorFont=nullptr;}
        if(g_editorFontBold){DeleteObject(g_editorFontBold);g_editorFontBold=nullptr;}
        if(g_editorFontSmall){DeleteObject(g_editorFontSmall);g_editorFontSmall=nullptr;}
        return 0;
    }
    return DefWindowProcW(h,m,w,l);
}

void OpenCaptureEditor(HWND owner,const std::vector<BYTE>& png,const RECT* sourceRect,int64_t recordId,const std::wstring& recordLabel){
    WNDCLASSEXW wc{sizeof(wc)};wc.style=CS_HREDRAW|CS_VREDRAW;wc.lpfnWndProc=EditorProc;wc.hInstance=GetModuleHandleW(nullptr);wc.hCursor=LoadCursor(nullptr,IDC_ARROW);wc.hbrBackground=(HBRUSH)(COLOR_WINDOW+1);wc.lpszClassName=EDITOR_CLASS;RegisterClassExW(&wc);
    WNDCLASSEXW cc{sizeof(cc)};cc.style=CS_HREDRAW|CS_VREDRAW;cc.lpfnWndProc=CanvasProc;cc.hInstance=GetModuleHandleW(nullptr);cc.hCursor=LoadCursor(nullptr,IDC_CROSS);cc.hbrBackground=(HBRUSH)GetStockObject(BLACK_BRUSH);cc.lpszClassName=CANVAS_CLASS;RegisterClassExW(&cc);
    auto*s=new EditorState();s->owner=owner;s->recordId=recordId;s->recordLabel=recordLabel;s->bytes=png;s->base=BitmapFromPng(png);
    if(!s->base){delete s;MessageBoxW(owner,L"无法读取截图图像。",L"截图编辑",MB_ICONERROR);ShowWindow(owner,SW_SHOW);return;}
    if(sourceRect){s->sourceRect=*sourceRect;s->hasRect=true;}
    HWND h=CreateWindowExW(WS_EX_APPWINDOW,EDITOR_CLASS,L"截图标注编辑",WS_OVERLAPPEDWINDOW|WS_VISIBLE|WS_CLIPCHILDREN,CW_USEDEFAULT,CW_USEDEFAULT,1120,820,nullptr,nullptr,GetModuleHandleW(nullptr),s);
    if(!h){delete s;MessageBoxW(owner,L"无法创建截图标注窗口。",L"截图编辑",MB_ICONERROR);return;}
    s->hwnd=h;ShowWindow(h,SW_SHOW);SetForegroundWindow(h);
}
