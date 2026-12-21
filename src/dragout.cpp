#include "dragout.h"
#include "common.h"

#include <ole2.h>
#include <shlobj.h>
#include <algorithm>
#include <string>
#include <vector>

// ===========================================================================
// 剪贴板记录拖出：一个 IDataObject（CF_HDROP + CF_UNICODETEXT）配一个 IDropSource，
// 这样勾选的图片以文件形式拖进微信输入框、文本以纯文本拖进任意输入框，
// 图片与文本混合勾选时两种格式同时提供，由目标程序自行取用。
// ===========================================================================

namespace {

static const wchar_t kTempFolder[] = L"LinuoDrag";

static std::wstring TempRoot() {
    wchar_t tmp[MAX_PATH]{};
    GetTempPathW(MAX_PATH, tmp);
    std::wstring root = tmp;
    if (!root.empty() && root.back() != L'\\') root += L'\\';
    root += kTempFolder;
    CreateDirectoryW(root.c_str(), nullptr);
    return root;
}

// 清掉 24 小时前的临时图片，避免长期堆积
static void CleanupOldTemp() {
    std::wstring root = TempRoot();
    FILETIME nowFt{};
    GetSystemTimeAsFileTime(&nowFt);
    ULARGE_INTEGER now{};
    now.LowPart = nowFt.dwLowDateTime;
    now.HighPart = nowFt.dwHighDateTime;
    const ULONGLONG dayTicks = 24ULL * 60ULL * 60ULL * 10000000ULL;

    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((root + L"\\*.png").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        ULARGE_INTEGER wt{};
        wt.LowPart = fd.ftLastWriteTime.dwLowDateTime;
        wt.HighPart = fd.ftLastWriteTime.dwHighDateTime;
        if (now.QuadPart > wt.QuadPart && now.QuadPart - wt.QuadPart > dayTicks) {
            DeleteFileW((root + L"\\" + fd.cFileName).c_str());
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

static bool WritePngFile(const std::wstring& path, const std::vector<BYTE>& data) {
    if (data.empty()) return false;
    HANDLE f = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return false;
    bool ok = true;
    size_t left = data.size();
    const BYTE* p = data.data();
    while (left > 0) {
        DWORD wrote = 0;
        DWORD chunk = (DWORD)std::min<size_t>(left, 1u << 20);
        if (!WriteFile(f, p, chunk, &wrote, nullptr) || wrote == 0) { ok = false; break; }
        p += wrote;
        left -= wrote;
    }
    CloseHandle(f);
    if (!ok) DeleteFileW(path.c_str());
    return ok;
}

// CF_HDROP：DROPFILES + 宽字符绝对路径列表
static bool MakeHdropMedium(const std::vector<std::wstring>& paths, STGMEDIUM& med) {
    if (paths.empty()) return false;
    size_t chars = 1;
    for (const auto& s : paths) chars += s.size() + 1;
    SIZE_T bytes = sizeof(DROPFILES) + chars * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!hg) return false;
    DROPFILES* df = (DROPFILES*)GlobalLock(hg);
    if (!df) { GlobalFree(hg); return false; }
    df->pFiles = sizeof(DROPFILES);
    df->fWide = TRUE;
    wchar_t* dst = (wchar_t*)((BYTE*)df + sizeof(DROPFILES));
    for (const auto& s : paths) {
        memcpy(dst, s.c_str(), s.size() * sizeof(wchar_t));
        dst += s.size();
        *dst++ = 0;
    }
    *dst = 0;
    GlobalUnlock(hg);
    med.tymed = TYMED_HGLOBAL;
    med.hGlobal = hg;
    med.pUnkForRelease = nullptr;
    return true;
}

static bool MakeTextMedium(const std::wstring& text, STGMEDIUM& med) {
    if (text.empty()) return false;
    SIZE_T bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, bytes);
    if (!hg) return false;
    void* p = GlobalLock(hg);
    if (!p) { GlobalFree(hg); return false; }
    memcpy(p, text.c_str(), bytes);
    GlobalUnlock(hg);
    med.tymed = TYMED_HGLOBAL;
    med.hGlobal = hg;
    med.pUnkForRelease = nullptr;
    return true;
}

static bool CopyMedium(const STGMEDIUM& src, STGMEDIUM* out) {
    if (src.tymed != TYMED_HGLOBAL || !src.hGlobal || !out) return false;
    SIZE_T sz = GlobalSize(src.hGlobal);
    if (!sz) return false;
    HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE, sz);
    if (!hg) return false;
    void* dst = GlobalLock(hg);
    const void* srv = GlobalLock(src.hGlobal);
    if (dst && srv) memcpy(dst, srv, sz);
    if (srv) GlobalUnlock(src.hGlobal);
    if (dst) GlobalUnlock(hg);
    if (!dst || !srv) { GlobalFree(hg); return false; }
    out->tymed = TYMED_HGLOBAL;
    out->hGlobal = hg;
    out->pUnkForRelease = nullptr;
    return true;
}

class DragData : public IDataObject {
public:
    DragData() {}
    ~DragData() {
        for (int i = 0; i < 4; i++) if (m_have[i]) ReleaseStgMedium(&m_med[i]);
    }

    void AddHdrop(const std::vector<std::wstring>& paths) {
        m_fmt[0].cfFormat = CF_HDROP;
        m_fmt[0].ptd = nullptr;
        m_fmt[0].dwAspect = DVASPECT_CONTENT;
        m_fmt[0].lindex = -1;
        m_fmt[0].tymed = TYMED_HGLOBAL;
        m_have[0] = MakeHdropMedium(paths, m_med[0]);
    }
    void AddText(const std::wstring& text) {
        // Unicode 是首选格式，保留完整中文内容。
        m_fmt[1].cfFormat = CF_UNICODETEXT;
        m_fmt[1].ptd = nullptr;
        m_fmt[1].dwAspect = DVASPECT_CONTENT;
        m_fmt[1].lindex = -1;
        m_fmt[1].tymed = TYMED_HGLOBAL;
        m_have[1] = MakeTextMedium(text, m_med[1]);

        // 部分旧程序只查询 CF_TEXT，额外提供系统当前 ANSI 代码页版本。
        if (!text.empty()) {
            int bytes = WideCharToMultiByte(CP_ACP, 0, text.c_str(), -1, nullptr, 0, nullptr, nullptr);
            if (bytes > 0) {
                HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, (SIZE_T)bytes);
                if (hg) {
                    char* dst = (char*)GlobalLock(hg);
                    if (dst && WideCharToMultiByte(CP_ACP, 0, text.c_str(), -1, dst, bytes, nullptr, nullptr) > 0) {
                        GlobalUnlock(hg);
                        m_fmt[2].cfFormat = CF_TEXT;
                        m_fmt[2].ptd = nullptr;
                        m_fmt[2].dwAspect = DVASPECT_CONTENT;
                        m_fmt[2].lindex = -1;
                        m_fmt[2].tymed = TYMED_HGLOBAL;
                        m_med[2].tymed = TYMED_HGLOBAL;
                        m_med[2].hGlobal = hg;
                        m_med[2].pUnkForRelease = nullptr;
                        m_have[2] = true;
                    } else {
                        if (dst) GlobalUnlock(hg);
                        GlobalFree(hg);
                    }
                }
            }
        }
    }
    void AddPreferredCopy() {
        static UINT fmt = RegisterClipboardFormatW(L"Preferred DropEffect");
        if (!fmt) return;
        m_fmt[3].cfFormat = (CLIPFORMAT)fmt;
        m_fmt[3].ptd = nullptr;
        m_fmt[3].dwAspect = DVASPECT_CONTENT;
        m_fmt[3].lindex = -1;
        m_fmt[3].tymed = TYMED_HGLOBAL;
        HGLOBAL hg = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD));
        if (!hg) return;
        DWORD* p = (DWORD*)GlobalLock(hg);
        if (!p) { GlobalFree(hg); return; }
        *p = DROPEFFECT_COPY;
        GlobalUnlock(hg);
        m_med[3].tymed = TYMED_HGLOBAL;
        m_med[3].hGlobal = hg;
        m_med[3].pUnkForRelease = nullptr;
        m_have[3] = true;
    }

    // ---- IUnknown ----
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDataObject) {
            *ppv = static_cast<IDataObject*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG left = InterlockedDecrement(&m_ref);
        if (left == 0) delete this;
        return (ULONG)left;
    }

    // ---- IDataObject ----
    HRESULT STDMETHODCALLTYPE GetData(FORMATETC* in, STGMEDIUM* out) override {
        if (!in || !out) return E_POINTER;
        int i = Match(in);
        if (i < 0) return DV_E_FORMATETC;
        if (in->lindex != -1 && in->lindex != 0) return DV_E_LINDEX;
        if (!CopyMedium(m_med[i], out)) return E_OUTOFMEMORY;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetDataHere(FORMATETC*, STGMEDIUM*) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE QueryGetData(FORMATETC* in) override {
        if (!in) return E_INVALIDARG;
        if (Match(in) < 0) return DV_E_FORMATETC;
        if (in->lindex != -1 && in->lindex != 0) return DV_E_LINDEX;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GetCanonicalFormatEtc(FORMATETC*, FORMATETC* out) override {
        if (out) out->ptd = nullptr;
        return E_NOTIMPL;
    }
    HRESULT STDMETHODCALLTYPE SetData(FORMATETC*, STGMEDIUM*, BOOL) override { return E_NOTIMPL; }
    HRESULT STDMETHODCALLTYPE EnumFormatEtc(DWORD dir, IEnumFORMATETC** ppEnum) override {
        if (!ppEnum) return E_POINTER;
        *ppEnum = nullptr;
        if (dir != DATADIR_GET) return E_NOTIMPL;
        FORMATETC list[4]{};
        UINT n = 0;
        // 混合拖拽的第一阶段优先交付图片文件；文本稍后通过独立粘贴动作插入。
        const int order[] = { 0, 1, 2, 3 };
        for (int i : order) if (m_have[i]) list[n++] = m_fmt[i];
        if (n == 0) return E_NOTIMPL;
        return SHCreateStdEnumFmtEtc(n, list, ppEnum);
    }
    HRESULT STDMETHODCALLTYPE DAdvise(FORMATETC*, DWORD, IAdviseSink*, DWORD*) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE DUnadvise(DWORD) override { return OLE_E_ADVISENOTSUPPORTED; }
    HRESULT STDMETHODCALLTYPE EnumDAdvise(IEnumSTATDATA**) override { return OLE_E_ADVISENOTSUPPORTED; }

private:
    int Match(const FORMATETC* in) const {
        for (int i = 0; i < 4; i++) {
            if (!m_have[i]) continue;
            if ((UINT)in->cfFormat != (UINT)m_fmt[i].cfFormat) continue;
            if (!(in->tymed & m_fmt[i].tymed)) continue;
            return i;
        }
        return -1;
    }

    LONG m_ref = 1;
    FORMATETC m_fmt[4]{};
    STGMEDIUM m_med[4]{};
    bool m_have[4]{};
};

class DragSource : public IDropSource {
public:
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
        if (!ppv) return E_POINTER;
        if (riid == IID_IUnknown || riid == IID_IDropSource) {
            *ppv = static_cast<IDropSource*>(this);
            AddRef();
            return S_OK;
        }
        *ppv = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return (ULONG)InterlockedIncrement(&m_ref); }
    ULONG STDMETHODCALLTYPE Release() override {
        LONG left = InterlockedDecrement(&m_ref);
        if (left == 0) delete this;
        return (ULONG)left;
    }
    HRESULT STDMETHODCALLTYPE QueryContinueDrag(BOOL escape, DWORD keys) override {
        if (escape) return DRAGDROP_S_CANCEL;
        if (keys & MK_RBUTTON) return DRAGDROP_S_CANCEL;
        if (!(keys & MK_LBUTTON)) return DRAGDROP_S_DROP;
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE GiveFeedback(DWORD) override { return DRAGDROP_S_USEDEFAULTCURSORS; }
private:
    LONG m_ref = 1;
};

}  // namespace

bool DragOutStart(const std::vector<DragPayloadItem>& items, HWND owner) {
    // owner 保留用于后续拖放提示；DoDragDrop 会在当前 STA 线程运行。
    (void)owner;
    CleanupOldTemp();

    std::wstring root = TempRoot();
    std::wstring text;
    std::vector<std::wstring> files;
    unsigned long long stamp = GetTickCount64();
    int seq = 0;

    for (const auto& it : items) {
        if (it.isImage) {
            if (it.png.empty()) continue;
            std::wstring path = root + L"\\" + std::to_wstring(stamp) + L"_" + std::to_wstring(seq++) + L".png";
            if (WritePngFile(path, it.png)) files.push_back(path);
        } else if (!it.text.empty()) {
            if (!text.empty()) text += L"\r\n";
            text += it.text;
        }
    }
    if (files.empty() && text.empty()) return false;

    DragData* data = new DragData();
    if (!files.empty()) data->AddHdrop(files);
    if (!text.empty()) data->AddText(text);
    data->AddPreferredCopy();

    DragSource* source = new DragSource();
    DWORD effect = DROPEFFECT_NONE;
    HRESULT hr = DoDragDrop(data, source, DROPEFFECT_COPY, &effect);
    source->Release();
    data->Release();

    if (hr == DRAGDROP_S_DROP) return true;
    return hr == S_OK && effect != DROPEFFECT_NONE;
}

// 图片放下后，单独把文本粘贴进目标输入框。
// 先通过 OleGetClipboard 保存原始 IDataObject，临时换成文本，发送 Ctrl+V 后恢复。
bool DragOutPasteText(const std::wstring& text, HWND owner) {
    if (text.empty()) return false;

    // 只在鼠标所在窗口确实是放置目标、且它成为前台窗口时执行粘贴，
    // 避免把文本误粘贴回本程序或其它无关窗口。
    POINT pt{};
    if (!GetCursorPos(&pt)) return false;
    HWND under = WindowFromPoint(pt);
    HWND target = under ? GetAncestor(under, GA_ROOT) : nullptr;
    HWND ownerRoot = owner ? GetAncestor(owner, GA_ROOT) : nullptr;
    if (!target || target == ownerRoot) return false;

    HWND foreground = GetForegroundWindow();
    HWND foregroundRoot = foreground ? GetAncestor(foreground, GA_ROOT) : nullptr;
    if (foregroundRoot != target) {
        SetForegroundWindow(target);
        Sleep(100);
        foreground = GetForegroundWindow();
        foregroundRoot = foreground ? GetAncestor(foreground, GA_ROOT) : nullptr;
    }
    if (foregroundRoot != target) return false;

    // 保存拖拽前的整个 OLE 剪贴板对象，而不只保存纯文本，避免丢失原来的图片/文件等内容。
    IDataObject* previous = nullptr;
    HRESULT getHr = OleGetClipboard(&previous);
    if (FAILED(getHr)) return false;

    DragData* textData = new DragData();
    if (!textData) {
        if (previous) previous->Release();
        return false;
    }
    textData->AddText(text);
    HRESULT setHr = OleSetClipboard(textData);
    textData->Release(); // OleSetClipboard 成功时会持有自己的引用。
    if (FAILED(setHr)) {
        if (previous) previous->Release();
        return false;
    }

    HRESULT flushHr = OleFlushClipboard();
    if (FAILED(flushHr)) {
        if (previous) {
            OleSetClipboard(previous);
            OleFlushClipboard();
            previous->Release();
        } else {
            OleSetClipboard(nullptr);
        }
        return false;
    }

    // 图片已经由第一阶段放入目标；短暂等待后，再将文字粘贴到目标当前焦点。
    Sleep(120);
    INPUT keys[4]{};
    keys[0].type = INPUT_KEYBOARD;
    keys[0].ki.wVk = VK_CONTROL;
    keys[1].type = INPUT_KEYBOARD;
    keys[1].ki.wVk = 'V';
    keys[2].type = INPUT_KEYBOARD;
    keys[2].ki.wVk = 'V';
    keys[2].ki.dwFlags = KEYEVENTF_KEYUP;
    keys[3].type = INPUT_KEYBOARD;
    keys[3].ki.wVk = VK_CONTROL;
    keys[3].ki.dwFlags = KEYEVENTF_KEYUP;
    bool pasted = SendInput(4, keys, sizeof(INPUT)) == 4;

    // 让目标程序有时间读取 CF_UNICODETEXT，再恢复拖拽前的剪贴板对象。
    Sleep(300);
    HRESULT restoreHr = previous ? OleSetClipboard(previous) : OleSetClipboard(nullptr);
    if (SUCCEEDED(restoreHr)) OleFlushClipboard();
    if (previous) previous->Release();

    return pasted && SUCCEEDED(restoreHr);
}

