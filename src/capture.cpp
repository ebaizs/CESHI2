#include "capture.h"
#include <thread>
#include <algorithm>
#include <cmath>

using namespace Gdiplus;
static HWND g_owner=nullptr, g_overlay=nullptr;
static HBITMAP g_desktopShot=nullptr;
// 选区覆盖层使用持久双缓冲，避免鼠标移动时直接在屏幕 DC 上逐步绘制造成闪烁。
static HDC g_overlayBackDC=nullptr;
static HBITMAP g_overlayBackBmp=nullptr;
static HGDIOBJ g_overlayOldBmp=nullptr;
static int g_overlayBackW=0,g_overlayBackH=0;
static int g_vx=0,g_vy=0,g_vw=0,g_vh=0;
static POINT g_start{};
static RECT g_select{};
static bool g_drag=false;
static std::atomic<bool> g_stop{false};
static std::atomic<bool> g_running{false};
static std::thread g_worker;
static bool g_keyboardInputRegistered=false;
static constexpr wchar_t OVERLAY_CLASS[]=L"LinuoNativeCaptureOverlay";

static void ReleaseOverlayBackBuffer(){
    if(g_overlayBackDC){
        if(g_overlayOldBmp) SelectObject(g_overlayBackDC,g_overlayOldBmp);
        if(g_overlayBackBmp) DeleteObject(g_overlayBackBmp);
        DeleteDC(g_overlayBackDC);
    }
    g_overlayBackDC=nullptr;g_overlayBackBmp=nullptr;g_overlayOldBmp=nullptr;
    g_overlayBackW=g_overlayBackH=0;
}
static bool EnsureOverlayBackBuffer(HDC reference){
    if(g_overlayBackDC&&g_overlayBackBmp&&g_overlayBackW==g_vw&&g_overlayBackH==g_vh)return true;
    ReleaseOverlayBackBuffer();
    if(g_vw<=0||g_vh<=0)return false;
    g_overlayBackDC=CreateCompatibleDC(reference);
    if(!g_overlayBackDC)return false;
    g_overlayBackBmp=CreateCompatibleBitmap(reference,g_vw,g_vh);
    if(!g_overlayBackBmp){ReleaseOverlayBackBuffer();return false;}
    g_overlayOldBmp=SelectObject(g_overlayBackDC,g_overlayBackBmp);
    g_overlayBackW=g_vw;g_overlayBackH=g_vh;
    return true;
}
static RECT SelectionPaintRect(const RECT& r){
    RECT out{r.left-g_vx-4,r.top-g_vy-34,r.right-g_vx+155,r.bottom-g_vy+5};
out.left=std::max<LONG>(0,out.left);
out.top=std::max<LONG>(0,out.top);
out.right=std::min<LONG>(static_cast<LONG>(g_vw),out.right);
out.bottom=std::min<LONG>(static_cast<LONG>(g_vh),out.bottom);
    return out;
}

static std::unique_ptr<Bitmap> BitmapFromHBitmap(HBITMAP hb) {
    if(!hb) return nullptr;
    Bitmap temp(hb,nullptr); if(temp.GetLastStatus()!=Ok) return nullptr;
    auto* copy=temp.Clone(0,0,temp.GetWidth(),temp.GetHeight(),PixelFormat32bppARGB);
    if(!copy) return nullptr; return std::unique_ptr<Bitmap>(copy);
}
std::vector<BYTE> CaptureRectPng(const RECT& r) {
    std::vector<BYTE> out; int w=r.right-r.left,h=r.bottom-r.top; if(w<=0||h<=0) return out;
    HDC screen=GetDC(nullptr); HDC mem=CreateCompatibleDC(screen); HBITMAP hb=CreateCompatibleBitmap(screen,w,h); HGDIOBJ old=SelectObject(mem,hb);
    if(BitBlt(mem,0,0,w,h,screen,r.left,r.top,SRCCOPY|CAPTUREBLT)) { auto b=BitmapFromHBitmap(hb); if(b) BitmapToPng(b.get(),out); }
    SelectObject(mem,old); DeleteObject(hb); DeleteDC(mem); ReleaseDC(nullptr,screen); return out;
}
// 从启动选区时保存的桌面快照裁剪，而不是在选区窗口显示后重新截取屏幕。
// 这样主面板/自动隐藏前的窗口内容会和用户看到的选区底图保持一致。
static std::vector<BYTE> SnapshotRectPng(const RECT& r) {
    std::vector<BYTE> out;
    if(!g_desktopShot) return out;
    const int x=r.left-g_vx, y=r.top-g_vy;
    const int w=r.right-r.left, h=r.bottom-r.top;
    if(x<0||y<0||w<=0||h<=0||x+w>g_vw||y+h>g_vh) return out;
    auto desktop=BitmapFromHBitmap(g_desktopShot);
    if(!desktop) return out;
    std::unique_ptr<Bitmap> crop(desktop->Clone(x,y,w,h,PixelFormat32bppARGB));
    if(crop && crop->GetLastStatus()==Ok) BitmapToPng(crop.get(),out);
    return out;
}
static void DrawOverlay(HDC dc) {
    HDC mem=CreateCompatibleDC(dc); HGDIOBJ old=SelectObject(mem,g_desktopShot);
    BitBlt(dc,0,0,g_vw,g_vh,mem,0,0,SRCCOPY);
    HDC blackDc=CreateCompatibleDC(dc); HBITMAP blackBmp=CreateCompatibleBitmap(dc,1,1); HGDIOBJ oldBlack=SelectObject(blackDc,blackBmp);
    HBRUSH blackBrush=CreateSolidBrush(RGB(0,0,0)); RECT one{0,0,1,1}; FillRect(blackDc,&one,blackBrush);
    BLENDFUNCTION bf{AC_SRC_OVER,0,116,0}; AlphaBlend(dc,0,0,g_vw,g_vh,blackDc,0,0,1,1,bf);
    DeleteObject(blackBrush); SelectObject(blackDc,oldBlack); DeleteObject(blackBmp); DeleteDC(blackDc);
    if(g_drag && g_select.right>g_select.left && g_select.bottom>g_select.top) {
        int x=g_select.left-g_vx,y=g_select.top-g_vy,w=g_select.right-g_select.left,h=g_select.bottom-g_select.top;
        BitBlt(dc,x,y,w,h,mem,x,y,SRCCOPY);
        HPEN p=CreatePen(PS_SOLID,2,RGB(22,132,255)); HGDIOBJ oldp=SelectObject(dc,p); HGDIOBJ oldb=SelectObject(dc,GetStockObject(HOLLOW_BRUSH));
        Rectangle(dc,x,y,x+w,y+h);
        HPEN cornerPen=CreatePen(PS_SOLID,3,RGB(255,255,255));HGDIOBJ oldCorner=SelectObject(dc,cornerPen);const int c=12;
        MoveToEx(dc,x,y+c,nullptr);LineTo(dc,x,y);LineTo(dc,x+c,y);
        MoveToEx(dc,x+w-c,y,nullptr);LineTo(dc,x+w,y);LineTo(dc,x+w,y+c);
        MoveToEx(dc,x,y+h-c,nullptr);LineTo(dc,x,y+h);LineTo(dc,x+c,y+h);
        MoveToEx(dc,x+w-c,y+h,nullptr);LineTo(dc,x+w,y+h);LineTo(dc,x+w,y+h-c);
        SelectObject(dc,oldCorner);DeleteObject(cornerPen);
        SelectObject(dc,oldp); SelectObject(dc,oldb); DeleteObject(p);
        wchar_t label[96]; swprintf(label,96,L"%d × %d px",w,h);
        RECT lr{x,std::max(4,y-28),x+150,std::max(28,y-4)}; HBRUSH blue=CreateSolidBrush(RGB(22,132,255)); FillRect(dc,&lr,blue); DeleteObject(blue);
        SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(255,255,255)); DrawTextW(dc,label,-1,&lr,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    }
    RECT tip{0,18,g_vw,58}; SetBkMode(dc,TRANSPARENT); SetTextColor(dc,RGB(255,255,255));
    DrawTextW(dc,L"按住鼠标左键拖动框选    ·    松开进入标注    ·    Esc 取消",-1,&tip,DT_CENTER|DT_VCENTER|DT_SINGLELINE);
    SelectObject(mem,old); DeleteDC(mem);
}
static LRESULT CALLBACK OverlayProc(HWND h,UINT m,WPARAM wp,LPARAM lp) {
    switch(m) {
    case WM_PAINT: {
        PAINTSTRUCT ps; HDC target=BeginPaint(h,&ps);
        if(EnsureOverlayBackBuffer(target)){
            // 只重绘 Windows 标记为脏的区域；双缓冲完成后一次性提交到屏幕。
            int saved=SaveDC(g_overlayBackDC);
            IntersectClipRect(g_overlayBackDC,ps.rcPaint.left,ps.rcPaint.top,ps.rcPaint.right,ps.rcPaint.bottom);
            DrawOverlay(g_overlayBackDC);
            RestoreDC(g_overlayBackDC,saved);
            BitBlt(target,ps.rcPaint.left,ps.rcPaint.top,
                   ps.rcPaint.right-ps.rcPaint.left,ps.rcPaint.bottom-ps.rcPaint.top,
                   g_overlayBackDC,ps.rcPaint.left,ps.rcPaint.top,SRCCOPY);
        }else DrawOverlay(target);
        EndPaint(h,&ps); return 0;
    }
    case WM_LBUTTONDOWN:
        g_drag=true; g_start={GET_X_LPARAM(lp)+g_vx,GET_Y_LPARAM(lp)+g_vy};
        g_select={g_start.x,g_start.y,g_start.x,g_start.y}; SetCapture(h);
        return 0;
    case WM_MOUSEMOVE: if(g_drag){
        RECT oldRect=SelectionPaintRect(g_select);
        POINT p{GET_X_LPARAM(lp)+g_vx,GET_Y_LPARAM(lp)+g_vy};
        g_select={std::min(g_start.x,p.x),std::min(g_start.y,p.y),std::max(g_start.x,p.x),std::max(g_start.y,p.y)};
        RECT newRect=SelectionPaintRect(g_select);
        InvalidateRect(h,&oldRect,FALSE); InvalidateRect(h,&newRect,FALSE);
    } return 0;
    case WM_LBUTTONUP: if(g_drag){ReleaseCapture();g_drag=false;RECT r=g_select;DestroyWindow(h);g_overlay=nullptr;
        if(r.right-r.left>20 && r.bottom-r.top>20){
            auto* result=new CaptureResult();
            result->rect=r; result->hasRect=true;
            // 必须从显示给用户的那一帧快照裁剪。若重新从屏幕抓取，主窗口已隐藏，
            // 就会出现“选区里看得到窗口，最终截图却没有窗口”的问题。
            result->png=SnapshotRectPng(r);
            PostMessageW(g_owner,WM_CAPTURE_READY,0,(LPARAM)result);
        }else PostMessageW(g_owner,WM_APP+25,0,0);
        if(g_desktopShot){DeleteObject(g_desktopShot);g_desktopShot=nullptr;}
        ReleaseOverlayBackBuffer(); return 0;} return 0;
    case WM_KEYDOWN: if(wp==VK_ESCAPE){DestroyWindow(h);g_overlay=nullptr;if(g_desktopShot){DeleteObject(g_desktopShot);g_desktopShot=nullptr;}ReleaseOverlayBackBuffer();PostMessageW(g_owner,WM_APP+25,0,0);return 0;} break;
    case WM_ERASEBKGND: return 1;
    case WM_DESTROY: ReleaseOverlayBackBuffer(); return 0;
    }
    return DefWindowProcW(h,m,wp,lp);
}
void StartRegionPicker(HWND owner) {
    g_owner=owner;
    // 先截取桌面，再隐藏触发截图的面板。快照中因此保留面板、弹出窗口等内容；
    // 后续选区背景和最终 PNG 都使用同一份快照，不受自动隐藏/鼠标移动影响。
    g_vx=GetSystemMetrics(SM_XVIRTUALSCREEN);g_vy=GetSystemMetrics(SM_YVIRTUALSCREEN);g_vw=GetSystemMetrics(SM_CXVIRTUALSCREEN);g_vh=GetSystemMetrics(SM_CYVIRTUALSCREEN);
    HDC screen=GetDC(nullptr);
    HDC mem=screen?CreateCompatibleDC(screen):nullptr;
    if(!screen||!mem||g_vw<=0||g_vh<=0){
        if(mem) DeleteDC(mem);
        if(screen) ReleaseDC(nullptr,screen);
        ShowWindow(owner,SW_SHOW); SetForegroundWindow(owner); return;
    }
    g_desktopShot=CreateCompatibleBitmap(screen,g_vw,g_vh);
    if(!g_desktopShot){DeleteDC(mem);ReleaseDC(nullptr,screen);ShowWindow(owner,SW_SHOW);SetForegroundWindow(owner);return;}
    HGDIOBJ old=SelectObject(mem,g_desktopShot);
    BOOL copied=BitBlt(mem,0,0,g_vw,g_vh,screen,g_vx,g_vy,SRCCOPY|CAPTUREBLT);
    GdiFlush();
    SelectObject(mem,old); DeleteDC(mem); ReleaseDC(nullptr,screen);
    if(!copied){DeleteObject(g_desktopShot);g_desktopShot=nullptr;ShowWindow(owner,SW_SHOW);SetForegroundWindow(owner);return;}
    ShowWindow(owner,SW_HIDE);
    WNDCLASSEXW wc{sizeof(wc)}; wc.lpfnWndProc=OverlayProc;wc.hInstance=GetModuleHandleW(nullptr);wc.hCursor=LoadCursor(nullptr,IDC_CROSS);wc.hbrBackground=(HBRUSH)GetStockObject(BLACK_BRUSH);wc.lpszClassName=OVERLAY_CLASS;RegisterClassExW(&wc);
    g_drag=false;g_select={};g_overlay=CreateWindowExW(WS_EX_TOPMOST|WS_EX_TOOLWINDOW,OVERLAY_CLASS,L"截图选区",WS_POPUP,g_vx,g_vy,g_vw,g_vh,nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
    ShowWindow(g_overlay,SW_SHOW);UpdateWindow(g_overlay);SetForegroundWindow(g_overlay);SetFocus(g_overlay);
}

static bool IsFrameUnchanged(Bitmap* prev,Bitmap* cur) {
    if(!prev||!cur||prev->GetWidth()!=cur->GetWidth()||prev->GetHeight()!=cur->GetHeight())return false;
    const UINT w=prev->GetWidth(),h=prev->GetHeight();
    Rect full(0,0,(INT)w,(INT)h);BitmapData a{},b{};
    if(prev->LockBits(&full,ImageLockModeRead,PixelFormat32bppARGB,&a)!=Ok)return false;
    if(cur->LockBits(&full,ImageLockModeRead,PixelFormat32bppARGB,&b)!=Ok){prev->UnlockBits(&a);return false;}
    const UINT stepX=std::max(1u,w/120),stepY=std::max(1u,h/100);
    double difference=0.0;size_t samples=0;
    // 参考版使用两帧差异判断滚动是否已经到达底部；这里对红色通道抽样，
    // 阈值与参考版接近，避免静止画面被当成新内容反复拼接。
    for(UINT y=0;y<h;y+=stepY)for(UINT x=0;x<w;x+=stepX){
        const BYTE* pa=(const BYTE*)a.Scan0+(INT)y*a.Stride+(size_t)x*4;
        const BYTE* pb=(const BYTE*)b.Scan0+(INT)y*b.Stride+(size_t)x*4;
        difference+=std::abs((int)pa[2]-(int)pb[2]);samples++;
    }
    cur->UnlockBits(&b);prev->UnlockBits(&a);
    return samples>0&&(difference/(double)samples)<0.45;
}

static bool FindOverlap(Bitmap* prev,Bitmap* cur,int& bestOut) {
    UINT w=prev->GetWidth(),h=prev->GetHeight(); if(cur->GetWidth()!=w||cur->GetHeight()!=h)return false;
    Rect full(0,0,(INT)w,(INT)h); BitmapData a{},b{};
    if(prev->LockBits(&full,ImageLockModeRead,PixelFormat32bppARGB,&a)!=Ok)return false;
    if(cur->LockBits(&full,ImageLockModeRead,PixelFormat32bppARGB,&b)!=Ok){prev->UnlockBits(&a);return false;}
    double best=1e9;int bestY=-1; int minY=std::max(30,(int)(h*.10)),maxY=(int)(h*.90);
    const int stepY=std::max(2,(int)h/180);const UINT stepX=std::max(2u,w/90);
    for(int overlap=maxY;overlap>=minY;overlap-=std::max(3,(int)h/220)) {
        double sum=0;int count=0;
        for(UINT x=0;x<w;x+=stepX) for(int y=0;y<overlap;y+=stepY) {
            const BYTE* pa=(const BYTE*)a.Scan0+(INT)(h-overlap+y)*a.Stride+(size_t)x*4;
            const BYTE* pb=(const BYTE*)b.Scan0+(INT)y*b.Stride+(size_t)x*4;
            sum+=std::abs((int)pa[0]-(int)pb[0])+std::abs((int)pa[1]-(int)pb[1])+std::abs((int)pa[2]-(int)pb[2]);count+=3;
        }
        double score=count?sum/count:999;if(score<best){best=score;bestY=overlap;}
    }
    cur->UnlockBits(&b);prev->UnlockBits(&a);
    if(bestY<0||best>38)return false;bestOut=bestY;return true;
}
bool StartLongCapture(HWND owner,RECT rect) {
    if(g_running.exchange(true))return false;
    if(g_worker.joinable())g_worker.join();
    g_stop=false;
    try { g_worker=std::thread([owner,rect]() {
        CoInitializeEx(nullptr,COINIT_MULTITHREADED);
        auto finish=[&](std::vector<BYTE> data,std::wstring err=L""){auto* r=new CaptureResult();r->png=std::move(data);r->error=std::move(err);r->hasRect=false;if(!PostMessageW(owner,WM_LONG_CAPTURE_DONE,0,(LPARAM)r))delete r;g_running=false;CoUninitialize();};
        try {
            int cx=(rect.left+rect.right)/2,cy=(rect.top+rect.bottom)/2; SetCursorPos(cx,cy);Sleep(350);
            // 无论用户是否在启动阶段按键，都先保留首屏；按键只负责阻止后续滚动。
            auto firstBytes=CaptureRectPng(rect);auto stitched=BitmapFromPng(firstBytes);if(!stitched){finish({},L"无法读取首屏图像");return;}
            std::unique_ptr<Bitmap> previous(BitmapFromPng(firstBytes));int added=0;
            for(int i=0;i<35&&!g_stop;i++) {
                SetCursorPos(cx,cy);mouse_event(MOUSEEVENTF_WHEEL,0,0,(DWORD)-360,0);for(int wait=0;wait<850&&!g_stop;wait+=20)Sleep(20);if(g_stop)break;
                auto bytes=CaptureRectPng(rect);auto current=BitmapFromPng(bytes);if(!current)break;
                // 页面到达底部或滚动没有生效时立即结束，不把同一屏重复拼到长图末尾。
                if(IsFrameUnchanged(previous.get(),current.get()))break;
                int overlap=0;if(!FindOverlap(previous.get(),current.get(),overlap))break;
                int pieceH=(int)current->GetHeight()-overlap;if(pieceH<=2)break;
                Bitmap combined(stitched->GetWidth(),stitched->GetHeight()+pieceH,PixelFormat32bppARGB);
                Graphics gr(&combined);
                gr.DrawImage(stitched.get(),0,0);
                // 将当前帧中重叠区域之后的部分，裁剪后绘制到拼接图底部。
                // 使用 GDI+ 的完整重载，兼容 MinGW-w64 的 GDI+ 头文件。
                const Rect destRect(0,(INT)stitched->GetHeight(),(INT)current->GetWidth(),pieceH);
                gr.DrawImage(current.get(),destRect,0,overlap,(INT)current->GetWidth(),pieceH,UnitPixel,nullptr,nullptr,nullptr);
                auto* clone=combined.Clone(0,0,combined.GetWidth(),combined.GetHeight(),PixelFormat32bppARGB);if(!clone)break;stitched.reset(clone);previous=std::move(current);added++;
            }
            if(added==0&&!g_stop){finish({},L"没有识别到可靠的滚动重叠区域。请确认框选的是可滚动内容区域。");return;}
            std::vector<BYTE> out;BitmapToPng(stitched.get(),out);finish(std::move(out));
        } catch(...) {finish({},L"长截图发生异常");}
    }); } catch(...) { g_running=false; return false; }
    return true;
}
void StopLongCapture(){g_stop=true;}
void WaitLongCapture(){g_stop=true;if(g_worker.joinable())g_worker.join();}
bool IsLongCaptureRunning(){return g_running.load();}
bool RegisterLongCaptureKeyboard(HWND owner){
    RAWINPUTDEVICE rid{};rid.usUsagePage=0x01;rid.usUsage=0x06;rid.dwFlags=RIDEV_INPUTSINK;rid.hwndTarget=owner;
    g_keyboardInputRegistered=RegisterRawInputDevices(&rid,1,sizeof(rid))!=FALSE;return g_keyboardInputRegistered;
}
void UnregisterLongCaptureKeyboard(){
    if(!g_keyboardInputRegistered)return;RAWINPUTDEVICE rid{};rid.usUsagePage=0x01;rid.usUsage=0x06;rid.dwFlags=RIDEV_REMOVE;rid.hwndTarget=nullptr;RegisterRawInputDevices(&rid,1,sizeof(rid));g_keyboardInputRegistered=false;
}
bool HandleLongCaptureRawInput(HRAWINPUT input){
    if(!g_keyboardInputRegistered||!g_running.load())return false;UINT size=0;
    if(GetRawInputData(input,RID_INPUT,nullptr,&size,sizeof(RAWINPUTHEADER))!=0||size==0)return false;
    std::vector<BYTE> data(size);if(GetRawInputData(input,RID_INPUT,data.data(),&size,sizeof(RAWINPUTHEADER))!=size)return false;
    RAWINPUT* raw=reinterpret_cast<RAWINPUT*>(data.data());
    if(raw->header.dwType!=RIM_TYPEKEYBOARD)return false;
    if(raw->data.keyboard.Flags&RI_KEY_BREAK)return false;
    StopLongCapture();return true;
}
