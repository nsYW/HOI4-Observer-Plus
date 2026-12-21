#include "overlay_ui.h"
#include "hoi4_hooks.h"
#include "hook_engine.h"
#include "config.h"
#include "eldritch_icon_data.h"
#include <d3d11.h>
#include <dxgi.h>
#include <d3dcompiler.h>
#include <windowsx.h>
#include <string>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>

namespace ObsPlus {

// ============================================================================
// Native DirectX 11 In-Game Embedded Overlay (v1.0)
// - Minimalist card (356x204): 4 smart toggles + Pure Watch Mode + FOW + HumanAI
// - Pure Watch Mode hides all HUD + eyeball + RenderTop tooltips while KEEPING map unit counters (兵牌)
// - Pure Watch top bar: Date + Casualties + expandable Top-16 2-col board + 兵牌 scale + Exit (ESC)
// - Clickable Player <-> Observer badge + EN/中文 toggle; ESC or top bar exits Pure Watch Mode
// ============================================================================

using PresentFn       = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwap, UINT SyncInterval, UINT Flags);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwap, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);
using D3D11CreateDeviceAndSwapChainFn = HRESULT(WINAPI*)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using D3DCompileFn = HRESULT(WINAPI*)(
    LPCVOID, SIZE_T, LPCSTR, const D3D_SHADER_MACRO*, ID3DInclude*, LPCSTR, LPCSTR, UINT, UINT, ID3DBlob**, ID3DBlob**);

static constexpr int kPanelW    = 356;
static constexpr int kPanelH    = 204;
static constexpr int kWatchBarW = 804;
static constexpr int kWatchBarH = 36;
static constexpr int kWatchMaxH = 264;

struct QuadVertex {
    float x, y;
    float u, v;
};

struct UiRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool Contains(int px, int py) const {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

static HookEngine::Detour g_DetourPresent;
static HookEngine::Detour g_DetourResizeBuffers;
static void*              g_OrigPresentFn = nullptr;
static void*              g_OrigResizeFn  = nullptr;
static std::atomic<bool>  g_StopRequested{ false };
static std::atomic<bool>  g_DxInitialized{ false };
static std::mutex         g_DxMutex;
static int                g_DxInitFailCount = 0;
static uint64_t           g_LastDxInitFailMs = 0;

// DX11 device & resources
static IDXGISwapChain*           g_pSwapChain   = nullptr;
static ID3D11Device*             g_pDevice      = nullptr;
static ID3D11DeviceContext*      g_pContext     = nullptr;
static ID3D11RenderTargetView*   g_pRTV         = nullptr;
static ID3D11VertexShader*       g_pVS          = nullptr;
static ID3D11PixelShader*        g_pPS          = nullptr;
static ID3D11InputLayout*        g_pInputLayout = nullptr;
static ID3D11Buffer*             g_pVB          = nullptr;
static ID3D11BlendState*         g_pBlendState  = nullptr;
static ID3D11DepthStencilState*  g_pDepthState  = nullptr;
static ID3D11RasterizerState*    g_pRastState   = nullptr;
static ID3D11SamplerState*       g_pSampler     = nullptr;

static ID3D11Texture2D*          g_pBtnTex      = nullptr;
static ID3D11ShaderResourceView* g_pBtnSRV      = nullptr;
static ID3D11Texture2D*          g_pPanelTex    = nullptr;
static ID3D11ShaderResourceView* g_pPanelSRV    = nullptr;
static ID3D11Texture2D*          g_pWatchTex    = nullptr;
static ID3D11ShaderResourceView* g_pWatchSRV    = nullptr;

// Offscreen GDI DIB surfaces
static HDC      g_hPanelDC     = nullptr;
static HBITMAP  g_hPanelBmp    = nullptr;
static HGDIOBJ  g_hOldBmp      = nullptr;
static uint32_t*g_pPanelBits   = nullptr;

static HDC      g_hWatchDC     = nullptr;
static HBITMAP  g_hWatchBmp    = nullptr;
static HGDIOBJ  g_hOldWatchBmp = nullptr;
static uint32_t*g_pWatchBits   = nullptr;

static HFONT    g_hFont        = nullptr;
static HFONT    g_hFontBold    = nullptr;
static HFONT    g_hFontSmall   = nullptr;

// Game window & WH_GETMESSAGE hook
static HMODULE          g_hSelfMod    = nullptr;
static HWND             g_hGameWnd    = nullptr;
static HHOOK            g_hGetMsgHook = nullptr;
static std::atomic<int> g_VpW{ 1920 };
static std::atomic<int> g_VpH{ 1080 };

// UI interactive state (protected by g_UiMutex)
static std::mutex g_UiMutex;
static bool g_PanelOpen      = false;
static bool g_PanelPosInited = false;
static int  g_PanelX         = 60;
static int  g_PanelY         = 80;
static bool g_DraggingPanel  = false;
static int  g_DragOffX       = 0, g_DragOffY = 0;

static bool g_BtnHovered      = false;
static bool g_BtnPressed      = false;
static bool g_DraggingBtn     = false;
static bool g_BtnDraggedMoved = false;
static int  g_BtnDragStartX   = 0, g_BtnDragStartY = 0;
static int  g_BtnStartPosX    = 0, g_BtnStartPosY  = 0;
static int  g_BtnCurX         = -1, g_BtnCurY      = -1;

static int  g_MouseX          = -1, g_MouseY = -1;
static int  g_LastPanelHoverId = 0;
static int  g_LastWatchHoverId = 0;

static bool     g_BtnDirty           = true;
static bool     g_PanelDirty         = true;
static bool     g_WatchBarDirty      = true;
static bool     g_WatchListExpanded  = false;
static bool     g_WatchHasWars       = false;
static bool     g_LastWatchPaused    = false;
static int      g_LastWatchSpeed     = 3;
static int      g_WatchActiveH       = kWatchBarH;
static uint64_t g_LastPanelRefreshMs = 0;
static uint64_t g_LastWatchRefreshMs = 0;

static RuntimeStatus g_CachedStatus;

// Hitboxes in panel-local coordinates (kPanelW = 356, kPanelH = 204)
static UiRect g_RcTitleBar  = { 0,   0, 162, 36 };
static UiRect g_RcModeBadge = { 164, 7, 106, 22 }; // Clickable Player <-> Observer switcher
static UiRect g_RcLangBtn   = { 276, 7, 42,  22 }; // EN / 中文
static UiRect g_RcCloseBtn  = { 324, 6, 26,  24 };

static UiRect g_RcChk[4] = {
    { 14, 44,  kPanelW - 28, 24 }, // 0: Observer Unlock + is_ai bypass
    { 14, 70,  kPanelW - 28, 24 }, // 1: Block Misc Popups (keep HUD)
    { 14, 96,  kPanelW - 28, 24 }, // 2: Block Super Events
    { 14, 122, kPanelW - 28, 24 }, // 3: Block Independent Panels (allow manual clicks)
};
static UiRect g_RcPureWatch = { 14,  156, 144, 32 }; // ★ Pure Watch Mode
static UiRect g_RcQuickFow  = { 164, 156, 82,  32 }; // FOW
static UiRect g_RcQuickHai  = { 252, 156, 90,  32 }; // HumanAI

static bool IsEnglishUi() {
    int lang = g_Config.language.load(std::memory_order_relaxed);
    if (lang == 1) return true;
    if (lang == 0) return false;
    return PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_CHINESE;
}

static inline uint8_t ClampByte(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::wstring FormatCasualties(int64_t cas) {
    wchar_t buf[32];
    if (cas >= 1000000LL) {
        swprintf_s(buf, L"%.2fM", (double)cas / 1000000.0);
    } else if (cas >= 1000LL) {
        swprintf_s(buf, L"%.1fK", (double)cas / 1000.0);
    } else {
        swprintf_s(buf, L"%lld", (long long)cas);
    }
    return buf;
}

static int ClampBtnX(int x) {
    int vpW = g_VpW.load(std::memory_order_relaxed);
    if (x < 4) return 4;
    if (x > vpW - kEldritchBtnSize - 4) return std::max(4, vpW - kEldritchBtnSize - 4);
    return x;
}

static int ClampBtnY(int y) {
    int vpH = g_VpH.load(std::memory_order_relaxed);
    if (y < 4) return 4;
    if (y > vpH - kEldritchBtnSize - 4) return std::max(4, vpH - kEldritchBtnSize - 4);
    return y;
}

static void GetButtonRect(int& outX, int& outY) {
    int x = g_Config.floatBtnX.load(std::memory_order_relaxed);
    int y = g_Config.floatBtnY.load(std::memory_order_relaxed);
    if (g_DraggingBtn && g_BtnCurX >= 0 && g_BtnCurY >= 0) {
        x = g_BtnCurX;
        y = g_BtnCurY;
    } else if (x < 0 || y < 0) {
        x = g_VpW.load(std::memory_order_relaxed) - kEldritchBtnSize - 94;
        y = g_VpH.load(std::memory_order_relaxed) - kEldritchBtnSize - 46;
    }
    outX = ClampBtnX(x);
    outY = ClampBtnY(y);
}

static void ClampPanelPos() {
    int vpW = g_VpW.load(std::memory_order_relaxed);
    int vpH = g_VpH.load(std::memory_order_relaxed);
    if (!g_PanelPosInited) {
        int bx = 0, by = 0;
        GetButtonRect(bx, by);
        g_PanelX = (bx >= kPanelW + 20) ? (bx - kPanelW - 12) : (bx + kEldritchBtnSize + 12);
        g_PanelY = by + kEldritchBtnSize - kPanelH;
        g_PanelPosInited = true;
    }
    if (g_PanelX < 8) g_PanelX = 8;
    if (g_PanelY < 8) g_PanelY = 8;
    if (g_PanelX > vpW - kPanelW - 8) g_PanelX = std::max(8, vpW - kPanelW - 8);
    if (g_PanelY > vpH - kPanelH - 8) g_PanelY = std::max(8, vpH - kPanelH - 8);
}

static int ComputePanelHoverId(int lx, int ly) {
    if (g_RcModeBadge.Contains(lx, ly)) return 1;
    if (g_RcLangBtn.Contains(lx, ly))   return 2;
    if (g_RcCloseBtn.Contains(lx, ly))  return 3;
    for (int i = 0; i < 4; ++i) {
        if (g_RcChk[i].Contains(lx, ly)) return 4 + i;
    }
    if (g_RcPureWatch.Contains(lx, ly)) return 8;
    if (g_RcQuickFow.Contains(lx, ly))  return 9;
    if (g_RcQuickHai.Contains(lx, ly))  return 10;
    return 0;
}

// ============================================================================
// GDI ClearType Helpers & Premultiplied Alpha Texture Baking
// ============================================================================
static void InitGdiSurfaces() {
    if (!g_hFont) {
        g_hFont = CreateFontW(-14, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        g_hFontBold = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
        g_hFontSmall = CreateFontW(-12, 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY,
            DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    }

    auto makeDib = [](int w, int h, HDC& dc, HBITMAP& bmp, HGDIOBJ& oldBmp, uint32_t*& bits) {
        if (dc) return;
        HDC hScr = GetDC(nullptr);
        dc = CreateCompatibleDC(hScr);
        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = w;
        bmi.bmiHeader.biHeight = -h;
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(hScr, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
        oldBmp = SelectObject(dc, bmp);
        ReleaseDC(nullptr, hScr);
    };

    makeDib(kPanelW, kPanelH, g_hPanelDC, g_hPanelBmp, g_hOldBmp, g_pPanelBits);
    makeDib(kWatchBarW, kWatchMaxH, g_hWatchDC, g_hWatchBmp, g_hOldWatchBmp, g_pWatchBits);
}

static void DrawBox(HDC hdc, const UiRect& r, COLORREF fill, COLORREF border) {
    HBRUSH br = CreateSolidBrush(fill);
    HPEN pen = CreatePen(PS_SOLID, 1, border);
    HGDIOBJ ob = SelectObject(hdc, br);
    HGDIOBJ op = SelectObject(hdc, pen);
    Rectangle(hdc, r.x, r.y, r.x + r.w, r.y + r.h);
    SelectObject(hdc, ob);
    SelectObject(hdc, op);
    DeleteObject(br);
    DeleteObject(pen);
}

static void DrawTextRect(HDC hdc, const UiRect& r, const wchar_t* txt, COLORREF col, HFONT font, UINT fmt) {
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, col);
    HGDIOBJ of = SelectObject(hdc, font);
    RECT rc = { r.x, r.y, r.x + r.w, r.y + r.h };
    DrawTextW(hdc, txt, -1, &rc, fmt);
    SelectObject(hdc, of);
}

static void ApplyRoundedPremultAlpha(uint32_t* bits, int w, int h, float rad, int baseAlpha) {
    const float halfW = w * 0.5f;
    const float halfH = h * 0.5f;
    const float inW = halfW - rad - 0.5f;
    const float inH = halfH - rad - 0.5f;

    for (int y = 0; y < h; ++y) {
        float dy = std::fabs((y + 0.5f) - halfH) - inH;
        uint32_t* row = bits + static_cast<size_t>(y) * w;
        for (int x = 0; x < w; ++x) {
            float dx = std::fabs((x + 0.5f) - halfW) - inW;
            int a = baseAlpha;
            if (dx > 0.0f || dy > 0.0f) {
                float sdf = (dx > 0.0f && dy > 0.0f)
                    ? (std::sqrt(dx * dx + dy * dy) - rad)
                    : ((dx > dy ? dx : dy) - rad);
                if (sdf > 0.5f) a = 0;
                else if (sdf > -0.8f) a = static_cast<int>(baseAlpha * ((0.5f - sdf) / 1.3f));
            }
            uint32_t px = row[x];
            uint32_t r = ((px >> 16) & 0xFF) * a / 255;
            uint32_t g = ((px >> 8) & 0xFF) * a / 255;
            uint32_t b = (px & 0xFF) * a / 255;
            row[x] = (static_cast<uint32_t>(a) << 24) | (r << 16) | (g << 8) | b;
        }
    }
}

static void UploadEyeballTexture() {
    if (!g_pContext || !g_pBtnTex) return;

    const int w = kEldritchBtnSize;
    const int h = kEldritchBtnSize;
    uint32_t pxOut[kEldritchBtnSize * kEldritchBtnSize];

    bool hovered = g_BtnHovered;
    bool pressed = g_BtnPressed;
    int brightDelta = pressed ? -22 : (hovered ? 24 : 0);
    int yShift = pressed ? 1 : 0;
    const float cx = w * 0.5f;
    const float cy = h * 0.5f;
    const float rimRadius = (w * 0.5f) - 1.4f;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            int sy = y - yShift;
            if (sy < 0) sy = 0;
            uint32_t px = kEldritchBtnPixels[sy * w + x];
            int srcA = static_cast<int>((px >> 24) & 0xFF);
            int r = static_cast<int>((px >> 16) & 0xFF) + brightDelta;
            int g = static_cast<int>((px >> 8) & 0xFF) + brightDelta;
            int b = static_cast<int>(px & 0xFF) + brightDelta;

            int outA = srcA;
            if (hovered) {
                float dist = std::sqrt((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
                float ringDist = std::fabs(dist - rimRadius);
                if (ringDist < 1.8f) {
                    float ringAlpha = (1.8f - ringDist) / 1.8f;
                    float mix = ringAlpha * 0.68f;
                    if (srcA > 0) {
                        r = static_cast<int>(r * (1.0f - mix) + 145 * mix);
                        g = static_cast<int>(g * (1.0f - mix) + 215 * mix);
                        b = static_cast<int>(b * (1.0f - mix) + 255 * mix);
                    } else {
                        r = 145; g = 215; b = 255;
                    }
                    int boostedA = static_cast<int>(ringAlpha * 225.0f);
                    if (boostedA > outA) outA = boostedA;
                }
            }

            uint32_t fa = ClampByte(outA);
            uint32_t pr = (ClampByte(r) * fa) / 255;
            uint32_t pg = (ClampByte(g) * fa) / 255;
            uint32_t pb = (ClampByte(b) * fa) / 255;
            pxOut[y * w + x] = (fa << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }

    g_pContext->UpdateSubresource(g_pBtnTex, 0, nullptr, pxOut, w * 4, 0);
}

static void PaintAndUploadPanelTexture() {
    if (!g_pContext || !g_pPanelTex) return;
    InitGdiSurfaces();
    if (!g_hPanelDC || !g_pPanelBits) return;

    int localMx = g_MouseX - g_PanelX;
    int localMy = g_MouseY - g_PanelY;
    bool en = IsEnglishUi();

    HDC hdc = g_hPanelDC;

    // 1. Minimalist Card Background & Titlebar
    DrawBox(hdc, { 0, 0, kPanelW, kPanelH }, RGB(20, 24, 32), RGB(62, 118, 148));
    DrawBox(hdc, { 1, 1, kPanelW - 2, 36 }, RGB(27, 34, 46), RGB(44, 62, 82));

    DrawTextRect(hdc, { 36, 2, 126, 34 }, L"HOI4 Observer+", RGB(236, 244, 255), g_hFontBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    // Clickable Player <-> Observer badge (dimmed & no arrows when in Observer with no switch target)
    bool badgeHov = g_RcModeBadge.Contains(localMx, localMy);
    bool canSwitch = g_CachedStatus.inGame && g_CachedStatus.hasObserveSwitch &&
                     (!g_CachedStatus.isObserver || g_CachedStatus.canSwitchToPlayer);
    const wchar_t* badgeTxt = !g_CachedStatus.inGame ? (en ? L"Lobby" : L"大厅")
        : (g_CachedStatus.isObserver
            ? (canSwitch ? (en ? L"Observer ⇄" : L"观察者 ⇄") : (en ? L"Observer" : L"观察者"))
            : (canSwitch ? (en ? L"Player ⇄"   : L"玩家模式 ⇄") : (en ? L"Player" : L"玩家模式")));
    COLORREF badgeBg = !g_CachedStatus.inGame ? RGB(54, 58, 68)
        : (g_CachedStatus.isObserver
            ? (!canSwitch ? RGB(34, 50, 62) : (badgeHov ? RGB(38, 120, 148) : RGB(28, 92, 112)))
            : (!canSwitch ? RGB(40, 58, 46) : (badgeHov ? RGB(58, 112, 72)  : RGB(42, 84, 54))));
    COLORREF badgeBd = !canSwitch ? RGB(64, 82, 96) : (badgeHov ? RGB(130, 232, 255) : RGB(88, 152, 182));
    COLORREF badgeFg = canSwitch ? RGB(238, 250, 255) : RGB(154, 172, 188);
    DrawBox(hdc, g_RcModeBadge, badgeBg, badgeBd);
    DrawTextRect(hdc, g_RcModeBadge, badgeTxt, badgeFg, g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Language toggle (EN / 中文)
    bool langHov = g_RcLangBtn.Contains(localMx, localMy);
    DrawBox(hdc, g_RcLangBtn, langHov ? RGB(48, 68, 90) : RGB(34, 44, 58), langHov ? RGB(104, 198, 236) : RGB(68, 86, 108));
    DrawTextRect(hdc, g_RcLangBtn, en ? L"中文" : L"EN", RGB(224, 242, 255), g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Close [X]
    bool closeHov = g_RcCloseBtn.Contains(localMx, localMy);
    DrawBox(hdc, g_RcCloseBtn, closeHov ? RGB(176, 48, 56) : RGB(38, 44, 56), closeHov ? RGB(230, 86, 94) : RGB(68, 78, 94));
    DrawTextRect(hdc, g_RcCloseBtn, L"×", RGB(242, 246, 252), g_hFontBold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // 2. Four core toggles
    bool chkState[4] = {
        g_Config.unlockObserverCommands.load(std::memory_order_relaxed),
        g_Config.blockMiscPopups.load(std::memory_order_relaxed),
        g_Config.blockSuperEvents.load(std::memory_order_relaxed),
        g_Config.blockIndependentPanels.load(std::memory_order_relaxed)
    };
    const wchar_t* chkZh[4] = {
        L"观察者交互解锁 (可直接点国策/科技/决议/GUI)",
        L"拦截杂项弹窗 (欢迎/和平/核弹，保留顶栏)",
        L"拦截超级事件弹窗 (Super Events)",
        L"拦截独立机制窗 (南极/大选/欧盟，手点放行)"
    };
    const wchar_t* chkEn[4] = {
        L"Unlock Observer Clicks (Focus/Tech/GUI)",
        L"Block Misc Popups (Keep Topbar HUD)",
        L"Block Super Events (TNO / TFR / RF)",
        L"Block Side Panels (Allow Manual Clicks)"
    };
    const wchar_t** chkLbl = en ? chkEn : chkZh;

    for (int i = 0; i < 4; ++i) {
        bool hov = g_RcChk[i].Contains(localMx, localMy);
        if (hov) DrawBox(hdc, g_RcChk[i], RGB(30, 38, 50), RGB(54, 78, 98));
        UiRect box = { g_RcChk[i].x + 2, g_RcChk[i].y + 4, 15, 15 };
        DrawBox(hdc, box, chkState[i] ? RGB(52, 162, 206) : RGB(18, 22, 30),
            chkState[i] ? RGB(108, 212, 248) : RGB(84, 96, 116));
        if (chkState[i]) {
            DrawTextRect(hdc, box, L"✓", RGB(255, 255, 255), g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
        UiRect lbl = { g_RcChk[i].x + 22, g_RcChk[i].y, g_RcChk[i].w - 22, g_RcChk[i].h };
        DrawTextRect(hdc, lbl, chkLbl[i], RGB(226, 234, 244), (i == 0) ? g_hFontBold : g_hFont, DT_LEFT | DT_VCENTER | DT_SINGLELINE);
    }

    // 3. Bottom single action row: ★ Pure Watch Mode | FOW | HumanAI
    bool watchHov = g_RcPureWatch.Contains(localMx, localMy);
    DrawBox(hdc, g_RcPureWatch,
        watchHov ? RGB(42, 128, 158) : RGB(30, 96, 122),
        watchHov ? RGB(118, 232, 255) : RGB(78, 178, 212));
    DrawTextRect(hdc, g_RcPureWatch,
        en ? L"★ Pure Watch Mode" : L"★ 纯粹看海模式",
        RGB(240, 252, 255), g_hFontBold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    auto drawMiniBtn = [&](const UiRect& r, const wchar_t* txt, bool on, bool avail) {
        bool hov = r.Contains(localMx, localMy);
        COLORREF bg = !avail ? RGB(26, 28, 34)
            : (on ? (hov ? RGB(42, 108, 134) : RGB(32, 86, 108))
                  : (hov ? RGB(42, 48, 62)   : RGB(30, 35, 46)));
        COLORREF bd = on ? RGB(92, 194, 228) : (hov ? RGB(86, 106, 130) : RGB(56, 66, 84));
        DrawBox(hdc, r, bg, bd);
        DrawTextRect(hdc, r, txt, avail ? RGB(232, 242, 252) : RGB(118, 126, 140),
            g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    wchar_t fowBuf[32], haiBuf[32];
    if (!g_CachedStatus.hasFowFlag) swprintf_s(fowBuf, en ? L"FOW:--" : L"迷雾:--");
    else swprintf_s(fowBuf, en ? L"FOW:%s" : L"迷雾:%s", g_CachedStatus.fowEnabled ? (en ? L"ON" : L"开") : (en ? L"OFF" : L"关"));

    if (!g_CachedStatus.hasHumanAiFlag) swprintf_s(haiBuf, L"AI:--");
    else swprintf_s(haiBuf, L"HumanAI:%s", g_CachedStatus.humanAiEnabled ? (en ? L"ON" : L"开") : (en ? L"OFF" : L"关"));

    drawMiniBtn(g_RcQuickFow, fowBuf, g_CachedStatus.fowEnabled, g_CachedStatus.hasFowFlag);
    drawMiniBtn(g_RcQuickHai, haiBuf, g_CachedStatus.humanAiEnabled, g_CachedStatus.hasHumanAiFlag);

    GdiFlush();

    // Alpha-blend bilinear-downsampled 24x24 circular cosmic-eye logo over titlebar
    for (int y = 0; y < 24; ++y) {
        float fy = (y + 0.5f) * (static_cast<float>(kEldritchBtnSize) / 24.0f) - 0.5f;
        int y0 = std::max(0, std::min(kEldritchBtnSize - 1, static_cast<int>(std::floor(fy))));
        int y1 = std::min(kEldritchBtnSize - 1, y0 + 1);
        float wy = std::max(0.0f, fy - y0);
        for (int x = 0; x < 24; ++x) {
            float fx = (x + 0.5f) * (static_cast<float>(kEldritchBtnSize) / 24.0f) - 0.5f;
            int x0 = std::max(0, std::min(kEldritchBtnSize - 1, static_cast<int>(std::floor(fx))));
            int x1 = std::min(kEldritchBtnSize - 1, x0 + 1);
            float wx = std::max(0.0f, fx - x0);

            uint32_t c00 = kEldritchBtnPixels[y0 * kEldritchBtnSize + x0];
            uint32_t c10 = kEldritchBtnPixels[y0 * kEldritchBtnSize + x1];
            uint32_t c01 = kEldritchBtnPixels[y1 * kEldritchBtnSize + x0];
            uint32_t c11 = kEldritchBtnPixels[y1 * kEldritchBtnSize + x1];

            float a00 = ((c00 >> 24) & 0xFF) * (1.0f - wx) * (1.0f - wy);
            float a10 = ((c10 >> 24) & 0xFF) * wx * (1.0f - wy);
            float a01 = ((c01 >> 24) & 0xFF) * (1.0f - wx) * wy;
            float a11 = ((c11 >> 24) & 0xFF) * wx * wy;
            float sa = a00 + a10 + a01 + a11;
            if (sa < 1.0f) continue;

            float sr = (((c00 >> 16) & 0xFF) * a00 + ((c10 >> 16) & 0xFF) * a10 +
                        ((c01 >> 16) & 0xFF) * a01 + ((c11 >> 16) & 0xFF) * a11) / sa;
            float sg = (((c00 >> 8) & 0xFF) * a00 + ((c10 >> 8) & 0xFF) * a10 +
                        ((c01 >> 8) & 0xFF) * a01 + ((c11 >> 8) & 0xFF) * a11) / sa;
            float sb = ((c00 & 0xFF) * a00 + (c10 & 0xFF) * a10 +
                        (c01 & 0xFF) * a01 + (c11 & 0xFF) * a11) / sa;

            uint32_t& dst = g_pPanelBits[(6 + y) * kPanelW + (8 + x)];
            float dr = static_cast<float>((dst >> 16) & 0xFF);
            float dg = static_cast<float>((dst >> 8) & 0xFF);
            float db = static_cast<float>(dst & 0xFF);
            float alpha = sa / 255.0f;
            uint32_t outR = ClampByte(static_cast<int>(sr * alpha + dr * (1.0f - alpha) + 0.5f));
            uint32_t outG = ClampByte(static_cast<int>(sg * alpha + dg * (1.0f - alpha) + 0.5f));
            uint32_t outB = ClampByte(static_cast<int>(sb * alpha + db * (1.0f - alpha) + 0.5f));
            dst = (outR << 16) | (outG << 8) | outB;
        }
    }

    ApplyRoundedPremultAlpha(g_pPanelBits, kPanelW, kPanelH, 9.0f, 240);
    g_pContext->UpdateSubresource(g_pPanelTex, 0, nullptr, g_pPanelBits, kPanelW * 4, 0);
}

// ============================================================================
// Pure Watch Mode Cinema Top War & Casualties Ticker + Expandable Top-16 Board
// ============================================================================
static void PaintAndUploadWatchBarTexture() {
    if (!g_pContext || !g_pWatchTex) return;
    InitGdiSurfaces();
    if (!g_hWatchDC || !g_pWatchBits) return;

    auto ws = GetWarWatchSnapshot();
    bool en = IsEnglishUi();
    HDC hdc = g_hWatchDC;

    bool hasWars = (ws.warringNations > 0 && ws.totalCasualties > 0 && !ws.topNations.empty());
    g_WatchHasWars = hasWars;
    bool showBoard = g_WatchListExpanded && hasWars;
    int shownCount = showBoard ? std::min<int>((int)ws.topNations.size(), 16) : 0;
    int rows = (shownCount + 1) / 2;
    bool hasOverflow = showBoard && (ws.warringNations > shownCount);
    int activeH = showBoard ? (kWatchBarH + 10 + rows * 24 + (hasOverflow ? 22 : 4)) : kWatchBarH;
    if (activeH > kWatchMaxH) activeH = kWatchMaxH;
    g_WatchActiveH = activeH;

    std::memset(g_pWatchBits, 0, static_cast<size_t>(kWatchBarW) * kWatchMaxH * 4);

    // Outer frame (bar + optional expandable leaderboard)
    DrawBox(hdc, { 0, 0, kWatchBarW, activeH }, RGB(16, 20, 28), RGB(74, 146, 182));
    if (showBoard) {
        DrawBox(hdc, { 1, 1, kWatchBarW - 2, kWatchBarH - 1 }, RGB(22, 28, 38), RGB(44, 68, 88));
    }

    std::wstring text;
    if (ws.valid && ws.year >= 1800 && ws.year <= 2500) {
        wchar_t dateBuf[32];
        swprintf_s(dateBuf, L"%04d.%02d.%02d", ws.year, ws.month, ws.day);
        text += dateBuf;
        text += L"  |  ";
    }

    if (ws.warringNations > 0 && ws.totalCasualties > 0) {
        wchar_t casBuf[96];
        if (en) {
            swprintf_s(casBuf, L"World Casualties: %s (%d at War)",
                FormatCasualties(ws.totalCasualties).c_str(), ws.warringNations);
        } else {
            swprintf_s(casBuf, L"全球交战伤亡: %s (%d国参战)",
                FormatCasualties(ws.totalCasualties).c_str(), ws.warringNations);
        }
        text += casBuf;
    } else {
        text += en ? L"World at Peace  (Pure Map · Clean View)" : L"当前世界和平  (极净看海 · 无战事)";
    }

    DrawTextRect(hdc, { 12, 0, 342, kWatchBarH }, text.c_str(),
        RGB(234, 244, 255), g_hFontBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

    int wx = (g_VpW.load(std::memory_order_relaxed) - kWatchBarW) / 2;

    // Pause / Play + 1~5 Speed Controls
    bool hasTime = HasTimeControls();
    bool isPaused = hasTime ? IsGamePaused() : false;
    int  curSpeed = hasTime ? GetGameSpeed() : 3;
    g_LastWatchPaused = isPaused;
    g_LastWatchSpeed = curSpeed;

    UiRect rcPause = { 358, 6, 52, 24 };
    bool pauseHov = hasTime && UiRect{ wx + rcPause.x, 12 + rcPause.y, rcPause.w, rcPause.h }.Contains(g_MouseX, g_MouseY);
    COLORREF pauseBg = !hasTime ? RGB(24, 28, 36)
        : (isPaused ? (pauseHov ? RGB(158, 72, 42) : RGB(126, 52, 32))
                    : (pauseHov ? RGB(40, 108, 78) : RGB(28, 78, 56)));
    COLORREF pauseBd = !hasTime ? RGB(52, 60, 74)
        : (isPaused ? (pauseHov ? RGB(255, 194, 120) : RGB(224, 138, 76))
                    : (pauseHov ? RGB(124, 236, 178) : RGB(72, 168, 122)));
    DrawBox(hdc, rcPause, pauseBg, pauseBd);
    const wchar_t* pauseLbl = isPaused ? (en ? L"PAUSE" : L"已暂停") : (en ? L"▶ RUN" : L"▶ 运行");
    DrawTextRect(hdc, rcPause, pauseLbl,
        hasTime ? (isPaused ? RGB(255, 224, 176) : RGB(214, 252, 230)) : RGB(114, 124, 140),
        g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    for (int s = 1; s <= 5; ++s) {
        UiRect rcSpd = { 414 + (s - 1) * 22, 6, 20, 24 };
        bool spdHov = hasTime && UiRect{ wx + rcSpd.x, 12 + rcSpd.y, rcSpd.w, rcSpd.h }.Contains(g_MouseX, g_MouseY);
        bool filled = hasTime && (s <= curSpeed);
        bool exact  = hasTime && (s == curSpeed);
        COLORREF bg = !hasTime ? RGB(24, 28, 36)
            : (exact ? (isPaused ? RGB(86, 68, 42) : (spdHov ? RGB(54, 142, 178) : RGB(40, 114, 148)))
                     : (filled ? (isPaused ? RGB(52, 46, 38) : (spdHov ? RGB(42, 92, 118) : RGB(28, 66, 86)))
                               : (spdHov ? RGB(44, 54, 70) : RGB(26, 32, 44))));
        COLORREF bd = !hasTime ? RGB(52, 60, 74)
            : (exact ? (isPaused ? RGB(220, 164, 92) : RGB(126, 228, 255))
                     : (spdHov ? RGB(104, 186, 220) : (filled ? RGB(66, 134, 166) : RGB(52, 62, 78))));
        DrawBox(hdc, rcSpd, bg, bd);
        wchar_t numBuf[4] = { static_cast<wchar_t>(L'0' + s), 0 };
        DrawTextRect(hdc, rcSpd, numBuf,
            exact ? RGB(245, 252, 255) : (filled ? RGB(194, 228, 245) : RGB(132, 148, 168)),
            exact ? g_hFontBold : g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    // Button 1: Expand / Collapse War Casualties Leaderboard (highlight on text or button hover!)
    UiRect rcBoard = { 532, 6, 78, 24 };
    bool boardHov = hasWars && (UiRect{ wx + 12, 12, 342, kWatchBarH }.Contains(g_MouseX, g_MouseY) ||
                                UiRect{ wx + rcBoard.x, 12 + rcBoard.y, rcBoard.w, rcBoard.h }.Contains(g_MouseX, g_MouseY));
    DrawBox(hdc, rcBoard,
        !hasWars ? RGB(24, 28, 36) : (showBoard ? (boardHov ? RGB(74, 52, 60) : RGB(54, 42, 48)) : (boardHov ? RGB(46, 82, 108) : RGB(30, 44, 58))),
        !hasWars ? RGB(52, 60, 74) : (showBoard ? RGB(224, 118, 118) : (boardHov ? RGB(126, 224, 255) : RGB(78, 134, 168))));
    const wchar_t* boardLbl = showBoard ? (en ? L"Hide ▲" : L"收起 ▲") : (en ? L"List ▼" : L"伤亡榜 ▼");
    DrawTextRect(hdc, rcBoard, boardLbl,
        hasWars ? (showBoard ? RGB(255, 210, 210) : RGB(214, 240, 255)) : RGB(114, 124, 140),
        g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Button 2: Live Unit Counter (兵牌) Scale
    UiRect rcScale = { 616, 6, 88, 24 };
    bool scaleHov = UiRect{ wx + rcScale.x, 12 + rcScale.y, rcScale.w, rcScale.h }.Contains(g_MouseX, g_MouseY);
    int sp = GetEffectiveUnitCounterScalePct();
    wchar_t scaleTxt[32];
    if (sp % 10 == 0) swprintf_s(scaleTxt, en ? L"Cnt %.1fx" : L"兵牌 %.1fx", sp / 100.0);
    else swprintf_s(scaleTxt, en ? L"Cnt %.2fx" : L"兵牌 %.2fx", sp / 100.0);
    DrawBox(hdc, rcScale,
        scaleHov ? RGB(46, 98, 124) : (sp != 100 ? RGB(30, 74, 96) : RGB(30, 38, 50)),
        scaleHov ? RGB(126, 224, 255) : (sp != 100 ? RGB(88, 184, 220) : RGB(68, 86, 108)));
    DrawTextRect(hdc, rcScale, scaleTxt, RGB(214, 242, 255), g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Button 3: Exit Pure Watch Mode
    UiRect rcExit = { 710, 6, 84, 24 };
    bool exitHov = UiRect{ wx + rcExit.x, 12 + rcExit.y, rcExit.w, rcExit.h }.Contains(g_MouseX, g_MouseY);
    DrawBox(hdc, rcExit, exitHov ? RGB(48, 84, 108) : RGB(32, 50, 66), exitHov ? RGB(126, 224, 255) : RGB(84, 168, 204));
    DrawTextRect(hdc, rcExit, en ? L"Exit (ESC)" : L"退出 (ESC)", RGB(206, 240, 255), g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    // Expandable 2-Column Top-16 War Casualties Leaderboard
    if (showBoard) {
        int64_t maxCas = std::max<int64_t>(1, ws.topNations[0].casualties);
        const int colW = 386;
        const int colX[2] = { 12, 406 };
        for (int idx = 0; idx < shownCount; ++idx) {
            int col = idx % 2;
            int row = idx / 2;
            int rx = colX[col];
            int ry = kWatchBarH + 6 + row * 24;
            const auto& n = ws.topNations[idx];

            DrawBox(hdc, { rx, ry, colW, 20 }, RGB(22, 26, 36), RGB(40, 48, 62));

            int barW = static_cast<int>((double)(colW - 2) * (double)n.casualties / (double)maxCas);
            if (barW < 2) barW = 2;
            if (barW > colW - 2) barW = colW - 2;
            DrawBox(hdc, { rx + 1, ry + 1, barW, 18 }, RGB(76, 30, 36), RGB(98, 38, 46));

            wchar_t rankBuf[16];
            swprintf_s(rankBuf, L"#%d", idx + 1);
            DrawTextRect(hdc, { rx + 4, ry, 28, 20 }, rankBuf,
                (idx < 3) ? RGB(255, 204, 118) : RGB(156, 174, 196),
                g_hFontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            std::wstring wName = Utf8ToWide(n.name);
            DrawTextRect(hdc, { rx + 32, ry, colW - 98, 20 }, wName.c_str(),
                RGB(234, 242, 252), g_hFontSmall, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            std::wstring wCas = FormatCasualties(n.casualties);
            DrawTextRect(hdc, { rx + colW - 64, ry, 58, 20 }, wCas.c_str(),
                RGB(255, 168, 168), g_hFontSmall, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }

        if (hasOverflow) {
            int more = ws.warringNations - shownCount;
            wchar_t footBuf[96];
            if (en) swprintf_s(footBuf, L"... and %d more nations at war (%d total)", more, ws.warringNations);
            else swprintf_s(footBuf, L"… 及另外 %d 个参战国（全球共 %d 国交战）", more, ws.warringNations);
            DrawTextRect(hdc, { 12, activeH - 22, kWatchBarW - 24, 18 }, footBuf,
                RGB(154, 172, 194), g_hFontSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    GdiFlush();
    ApplyRoundedPremultAlpha(g_pWatchBits, kWatchBarW, activeH, 10.0f, 224);
    g_pContext->UpdateSubresource(g_pWatchTex, 0, nullptr, g_pWatchBits, kWatchBarW * 4, 0);
}

// ============================================================================
// WH_GETMESSAGE Input Hook (Pure Mouse UI + ESC to Exit Pure Watch Mode Only)
// ============================================================================
static void ScreenClientToViewport(HWND hwnd, LPARAM lp, int& outX, int& outY) {
    int cx = GET_X_LPARAM(lp);
    int cy = GET_Y_LPARAM(lp);
    RECT cr = {};
    if (GetClientRect(hwnd, &cr) && cr.right > 0 && cr.bottom > 0) {
        outX = cx * g_VpW.load(std::memory_order_relaxed) / cr.right;
        outY = cy * g_VpH.load(std::memory_order_relaxed) / cr.bottom;
    } else {
        outX = cx;
        outY = cy;
    }
}

static bool HandleOverlayMessage(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_StopRequested.load(std::memory_order_relaxed)) return false;

    // Only intercept non-repeat ESC during an active match while Pure Watch Mode is active
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE &&
        ((lParam & 0x40000000) == 0) &&
        IsInActualMatch() && IsPureWatchModeActive()) {
        RequestEngineFlagAction(EngineFlagAction::ExitPureWatchMode);
        std::lock_guard<std::mutex> lk(g_UiMutex);
        g_WatchListExpanded = false;
        g_LastWatchHoverId = 0;
        g_BtnDirty = true;
        g_PanelDirty = true;
        g_WatchBarDirty = true;
        return true;
    }

    bool isMouseMsg = (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP ||
                       msg == WM_LBUTTONDBLCLK || msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP ||
                       msg == WM_MOUSEWHEEL);
    if (!isMouseMsg) return false;

    int mx = 0, my = 0;
    if (msg == WM_MOUSEWHEEL) {
        POINT pt = { GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam) };
        ScreenToClient(hwnd, &pt);
        ScreenClientToViewport(hwnd, MAKELPARAM(pt.x, pt.y), mx, my);
    } else {
        ScreenClientToViewport(hwnd, lParam, mx, my);
    }

    std::lock_guard<std::mutex> lk(g_UiMutex);
    g_MouseX = mx;
    g_MouseY = my;

    bool inMatch = IsInActualMatch();
    if (!inMatch) {
        g_PanelOpen = false;
        g_WatchListExpanded = false;
        g_DraggingBtn = false;
        g_DraggingPanel = false;
        g_BtnPressed = false;
        g_BtnHovered = false;
        g_LastPanelHoverId = 0;
        g_LastWatchHoverId = 0;
        return false;
    }

    bool watchOn = IsPureWatchModeActive();
    bool btnVisible = !watchOn && g_Config.showFloatingButton.load(std::memory_order_relaxed);

    int bx = 0, by = 0;
    GetButtonRect(bx, by);
    int wx = (g_VpW.load(std::memory_order_relaxed) - kWatchBarW) / 2;
    UiRect rcBtn         = { bx, by, kEldritchBtnSize, kEldritchBtnSize };
    UiRect rcPanel       = { g_PanelX, g_PanelY, kPanelW, kPanelH };
    UiRect rcWatchFull   = { wx, 12, kWatchBarW, g_WatchActiveH };
    UiRect rcWatchText   = { wx + 12, 12, 342, kWatchBarH };
    UiRect rcWatchPause  = { wx + 358, 12 + 6, 52, 24 };
    UiRect rcWatchBoard  = { wx + 532, 12 + 6, 78, 24 };
    UiRect rcWatchScale  = { wx + 616, 12 + 6, 88, 24 };
    UiRect rcWatchExit   = { wx + 710, 12 + 6, 84, 24 };

    int hoverWatchSpeed = 0;
    if (watchOn && HasTimeControls()) {
        for (int s = 1; s <= 5; ++s) {
            if (UiRect{ wx + 414 + (s - 1) * 22, 12 + 6, 20, 24 }.Contains(mx, my)) {
                hoverWatchSpeed = s;
                break;
            }
        }
    }

    bool overPanel      = g_PanelOpen && !watchOn && rcPanel.Contains(mx, my);
    bool overBtn        = btnVisible && !overPanel && rcBtn.Contains(mx, my);
    bool overWatchPause = watchOn && HasTimeControls() && rcWatchPause.Contains(mx, my);
    bool overWatchBoard = watchOn && (rcWatchText.Contains(mx, my) || rcWatchBoard.Contains(mx, my));
    bool overWatchScale = watchOn && rcWatchScale.Contains(mx, my);
    bool overWatchExit  = watchOn && rcWatchExit.Contains(mx, my);
    bool overWatchAny   = watchOn && rcWatchFull.Contains(mx, my);

    if (msg == WM_MOUSEMOVE) {
        // Recover cleanly if LBUTTON was released outside window or during Alt-Tab
        if ((g_DraggingBtn || g_DraggingPanel) && ((wParam & MK_LBUTTON) == 0)) {
            if (g_DraggingPanel) {
                g_DraggingPanel = false;
            }
            if (g_DraggingBtn) {
                if (g_BtnDraggedMoved) {
                    g_Config.floatBtnX.store(ClampBtnX(g_BtnCurX));
                    g_Config.floatBtnY.store(ClampBtnY(g_BtnCurY));
                    SaveConfig();
                }
                g_DraggingBtn = false;
                g_BtnPressed = false;
                g_BtnCurX = -1;
                g_BtnCurY = -1;
                g_BtnDirty = true;
            }
        }

        if (g_DraggingPanel) {
            g_PanelX = mx - g_DragOffX;
            g_PanelY = my - g_DragOffY;
            ClampPanelPos();
            return true;
        }
        if (g_DraggingBtn) {
            int dx = mx - g_BtnDragStartX;
            int dy = my - g_BtnDragStartY;
            if (std::abs(dx) > 3 || std::abs(dy) > 3) g_BtnDraggedMoved = true;
            if (g_BtnDraggedMoved) {
                g_BtnCurX = ClampBtnX(g_BtnStartPosX + dx);
                g_BtnCurY = ClampBtnY(g_BtnStartPosY + dy);
            }
            return true;
        }
        if (overBtn != g_BtnHovered) {
            g_BtnHovered = overBtn;
            g_BtnDirty = true;
        }

        // Only repaint Watch bar / Panel when the hovered control ID actually changes
        int watchHoverId = 0;
        if (watchOn) {
            if (overWatchExit) watchHoverId = 3;
            else if (overWatchScale) watchHoverId = 2;
            else if (overWatchBoard && g_WatchHasWars) watchHoverId = 1;
            else if (overWatchPause) watchHoverId = 4;
            else if (hoverWatchSpeed > 0) watchHoverId = 10 + hoverWatchSpeed;
        }
        if (watchHoverId != g_LastWatchHoverId) {
            g_LastWatchHoverId = watchHoverId;
            g_WatchBarDirty = true;
        }

        int panelHoverId = overPanel ? ComputePanelHoverId(mx - g_PanelX, my - g_PanelY) : 0;
        if (panelHoverId != g_LastPanelHoverId) {
            g_LastPanelHoverId = panelHoverId;
            g_PanelDirty = true;
        }

        if (overPanel || overBtn || overWatchAny) return true;
    }
    else if (msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK) {
        if (overWatchPause) {
            RequestEngineFlagAction(EngineFlagAction::TogglePause);
            g_WatchBarDirty = true;
            return true;
        }
        if (hoverWatchSpeed > 0) {
            RequestSetGameSpeed(hoverWatchSpeed);
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchScale) {
            CycleUnitCounterScale();
            g_WatchBarDirty = true;
            g_PanelDirty = true;
            return true;
        }
        if (overWatchExit) {
            RequestEngineFlagAction(EngineFlagAction::ExitPureWatchMode);
            g_WatchListExpanded = false;
            g_LastWatchHoverId = 0;
            g_BtnDirty = true;
            g_PanelDirty = true;
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchBoard) {
            if (g_WatchHasWars) {
                g_WatchListExpanded = !g_WatchListExpanded;
                g_WatchBarDirty = true;
            }
            return true;
        }
        if (overWatchAny) {
            return true;
        }
        if (overPanel) {
            int lx = mx - g_PanelX;
            int ly = my - g_PanelY;

            if (g_RcCloseBtn.Contains(lx, ly)) {
                g_PanelOpen = false;
                g_LastPanelHoverId = 0;
            } else if (g_RcLangBtn.Contains(lx, ly)) {
                g_Config.language.store(IsEnglishUi() ? 0 : 1);
                SaveConfig();
                g_WatchBarDirty = true;
            } else if (g_RcModeBadge.Contains(lx, ly)) {
                if (g_CachedStatus.inGame && g_CachedStatus.hasObserveSwitch &&
                    (!g_CachedStatus.isObserver || g_CachedStatus.canSwitchToPlayer)) {
                    RequestEngineFlagAction(EngineFlagAction::ToggleObserverMode);
                }
            } else if (g_RcTitleBar.Contains(lx, ly)) {
                g_DraggingPanel = true;
                g_DragOffX = lx;
                g_DragOffY = ly;
            } else if (g_RcChk[0].Contains(lx, ly)) {
                bool v = !g_Config.unlockObserverCommands.load();
                g_Config.unlockObserverCommands.store(v);
                g_Config.spoofObservedAsHumanInUi.store(v);
                RequestForceRefreshAllWindows();
                SaveConfig();
            } else if (g_RcChk[1].Contains(lx, ly)) {
                g_Config.blockMiscPopups.store(!g_Config.blockMiscPopups.load());
                RequestForceRefreshAllWindows();
                SaveConfig();
            } else if (g_RcChk[2].Contains(lx, ly)) {
                g_Config.blockSuperEvents.store(!g_Config.blockSuperEvents.load());
                RequestForceRefreshAllWindows();
                SaveConfig();
            } else if (g_RcChk[3].Contains(lx, ly)) {
                g_Config.blockIndependentPanels.store(!g_Config.blockIndependentPanels.load());
                RequestForceRefreshAllWindows();
                SaveConfig();
            } else if (g_RcPureWatch.Contains(lx, ly)) {
                RequestEngineFlagAction(EngineFlagAction::EnterPureWatchMode);
                g_PanelOpen = false;
                g_LastPanelHoverId = 0;
                g_BtnDirty = true;
                g_WatchBarDirty = true;
            } else if (g_RcQuickFow.Contains(lx, ly)) {
                RequestEngineFlagAction(EngineFlagAction::ToggleFow);
            } else if (g_RcQuickHai.Contains(lx, ly)) {
                RequestEngineFlagAction(EngineFlagAction::ToggleHumanAi);
            }
            g_PanelDirty = true;
            return true;
        }
        if (overBtn) {
            g_DraggingBtn = true;
            g_BtnDraggedMoved = false;
            g_BtnPressed = true;
            g_BtnDragStartX = mx;
            g_BtnDragStartY = my;
            g_BtnStartPosX = bx;
            g_BtnStartPosY = by;
            g_BtnCurX = bx;
            g_BtnCurY = by;
            g_BtnDirty = true;
            return true;
        }
    }
    else if (msg == WM_LBUTTONUP) {
        if (g_DraggingPanel) {
            g_DraggingPanel = false;
            return true;
        }
        if (g_DraggingBtn) {
            int finalX = ClampBtnX(g_BtnCurX);
            int finalY = ClampBtnY(g_BtnCurY);
            bool didMove = g_BtnDraggedMoved;

            g_DraggingBtn = false;
            g_BtnPressed = false;
            g_BtnCurX = -1;
            g_BtnCurY = -1;
            g_BtnDirty = true;

            if (didMove) {
                g_Config.floatBtnX.store(finalX);
                g_Config.floatBtnY.store(finalY);
                SaveConfig();
            } else {
                g_PanelOpen = !g_PanelOpen;
                g_LastPanelHoverId = 0;
                if (g_PanelOpen) {
                    ClampPanelPos();
                    g_CachedStatus = GetRuntimeStatus();
                    g_PanelDirty = true;
                }
            }
            return true;
        }
        if (overPanel || overBtn || overWatchAny) return true;
    }
    else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_MOUSEWHEEL) {
        // Right-click on eyeball passes straight through to the game; eat on open panel & Watch bar/board
        if (overPanel || overWatchAny) return true;
    }

    return false;
}

static LRESULT CALLBACK Hook_GetMsgProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && wParam == PM_REMOVE && lParam != 0) {
        auto* m = reinterpret_cast<MSG*>(lParam);
        if (g_hGameWnd && (m->hwnd == g_hGameWnd || GetAncestor(m->hwnd, GA_ROOT) == g_hGameWnd)) {
            if (HandleOverlayMessage(g_hGameWnd, m->message, m->wParam, m->lParam)) {
                m->message = WM_NULL;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

// ============================================================================
// DX11 Resources & Per-Frame Rendering
// ============================================================================
static void ReleaseRTV() {
    if (g_pRTV) { g_pRTV->Release(); g_pRTV = nullptr; }
}

static void ReleaseAllDxResources() {
    ReleaseRTV();
    if (g_pWatchSRV)    { g_pWatchSRV->Release();    g_pWatchSRV = nullptr; }
    if (g_pWatchTex)    { g_pWatchTex->Release();    g_pWatchTex = nullptr; }
    if (g_pPanelSRV)    { g_pPanelSRV->Release();    g_pPanelSRV = nullptr; }
    if (g_pPanelTex)    { g_pPanelTex->Release();    g_pPanelTex = nullptr; }
    if (g_pBtnSRV)      { g_pBtnSRV->Release();      g_pBtnSRV = nullptr; }
    if (g_pBtnTex)      { g_pBtnTex->Release();      g_pBtnTex = nullptr; }
    if (g_pSampler)     { g_pSampler->Release();     g_pSampler = nullptr; }
    if (g_pRastState)   { g_pRastState->Release();   g_pRastState = nullptr; }
    if (g_pDepthState)  { g_pDepthState->Release();  g_pDepthState = nullptr; }
    if (g_pBlendState)  { g_pBlendState->Release();  g_pBlendState = nullptr; }
    if (g_pVB)          { g_pVB->Release();          g_pVB = nullptr; }
    if (g_pInputLayout) { g_pInputLayout->Release(); g_pInputLayout = nullptr; }
    if (g_pPS)          { g_pPS->Release();          g_pPS = nullptr; }
    if (g_pVS)          { g_pVS->Release();          g_pVS = nullptr; }
    if (g_pContext)     { g_pContext->Release();     g_pContext = nullptr; }
    if (g_pDevice)      { g_pDevice->Release();      g_pDevice = nullptr; }
    g_pSwapChain = nullptr;
    g_DxInitialized.store(false);
}

static bool EnsureRTV(IDXGISwapChain* pSwap) {
    if (g_pRTV) return true;
    ID3D11Texture2D* pBB = nullptr;
    if (FAILED(pSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pBB))) || !pBB) {
        return false;
    }
    D3D11_TEXTURE2D_DESC bbDesc = {};
    pBB->GetDesc(&bbDesc);
    g_VpW.store(static_cast<int>(bbDesc.Width), std::memory_order_relaxed);
    g_VpH.store(static_cast<int>(bbDesc.Height), std::memory_order_relaxed);

    HRESULT hr = g_pDevice->CreateRenderTargetView(pBB, nullptr, &g_pRTV);
    pBB->Release();
    return SUCCEEDED(hr) && g_pRTV != nullptr;
}

static bool InitDx11ForSwapChain(IDXGISwapChain* pSwap) {
    // Reject tiny dummy/helper swapchains before consuming init retry budget
    ID3D11Texture2D* pProbeBB = nullptr;
    if (FAILED(pSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pProbeBB))) || !pProbeBB) {
        return false;
    }
    D3D11_TEXTURE2D_DESC probeDesc = {};
    pProbeBB->GetDesc(&probeDesc);
    pProbeBB->Release();
    if (probeDesc.Width < 320 || probeDesc.Height < 240) {
        return false;
    }

    // Retry limit & cooldown guard against broken d3dcompiler / device states
    if (g_DxInitFailCount >= 5) return false;
    uint64_t nowMs = GetTickCount64();
    if (g_DxInitFailCount > 0 && (nowMs - g_LastDxInitFailMs) < 2000ULL) {
        return false;
    }

    auto recordFailure = [&](const char* reason) -> bool {
        ++g_DxInitFailCount;
        g_LastDxInitFailMs = nowMs;
        ReleaseAllDxResources();
        Log("[DX11] Init attempt %d/5 failed: %s", g_DxInitFailCount, reason);
        return false;
    };

    if (FAILED(pSwap->GetDevice(__uuidof(ID3D11Device), reinterpret_cast<void**>(&g_pDevice))) || !g_pDevice) {
        return recordFailure("GetDevice");
    }
    g_pDevice->GetImmediateContext(&g_pContext);
    if (!g_pContext) return recordFailure("GetImmediateContext");

    DXGI_SWAP_CHAIN_DESC sd = {};
    pSwap->GetDesc(&sd);
    g_hGameWnd = sd.OutputWindow;
    g_pSwapChain = pSwap;

    if (!EnsureRTV(pSwap)) return recordFailure("EnsureRTV");

    HMODULE hComp = LoadLibraryW(L"d3dcompiler_47.dll");
    auto pCompile = hComp ? reinterpret_cast<D3DCompileFn>(GetProcAddress(hComp, "D3DCompile")) : nullptr;
    if (!pCompile) {
        if (hComp) FreeLibrary(hComp);
        return recordFailure("d3dcompiler_47.dll");
    }

    static const char* kShaderSrc =
        "struct VSIn { float2 pos : POSITION; float2 uv : TEXCOORD0; };\n"
        "struct PSIn { float4 pos : SV_POSITION; float2 uv : TEXCOORD0; };\n"
        "PSIn VSMain(VSIn i) { PSIn o; o.pos = float4(i.pos, 0.0f, 1.0f); o.uv = i.uv; return o; }\n"
        "Texture2D tex0 : register(t0);\n"
        "SamplerState samp0 : register(s0);\n"
        "float4 PSMain(PSIn i) : SV_TARGET { return tex0.Sample(samp0, i.uv); }\n";

    ID3DBlob* vsBlob = nullptr;
    ID3DBlob* psBlob = nullptr;
    HRESULT hr1 = pCompile(kShaderSrc, std::strlen(kShaderSrc), nullptr, nullptr, nullptr, "VSMain", "vs_4_0", 0, 0, &vsBlob, nullptr);
    HRESULT hr2 = pCompile(kShaderSrc, std::strlen(kShaderSrc), nullptr, nullptr, nullptr, "PSMain", "ps_4_0", 0, 0, &psBlob, nullptr);
    if (FAILED(hr1) || FAILED(hr2) || !vsBlob || !psBlob) {
        if (vsBlob) vsBlob->Release();
        if (psBlob) psBlob->Release();
        FreeLibrary(hComp);
        return recordFailure("D3DCompile");
    }

    g_pDevice->CreateVertexShader(vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, &g_pVS);
    g_pDevice->CreatePixelShader(psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, &g_pPS);

    D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    g_pDevice->CreateInputLayout(layout, 2, vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), &g_pInputLayout);
    vsBlob->Release();
    psBlob->Release();
    FreeLibrary(hComp);

    D3D11_BUFFER_DESC vbd = {};
    vbd.ByteWidth = sizeof(QuadVertex) * 6;
    vbd.Usage = D3D11_USAGE_DYNAMIC;
    vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
    vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    g_pDevice->CreateBuffer(&vbd, nullptr, &g_pVB);

    D3D11_BLEND_DESC bd = {};
    bd.RenderTarget[0].BlendEnable = TRUE;
    bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
    bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
    bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    g_pDevice->CreateBlendState(&bd, &g_pBlendState);

    D3D11_DEPTH_STENCIL_DESC dsd = {};
    dsd.DepthEnable = FALSE;
    dsd.StencilEnable = FALSE;
    g_pDevice->CreateDepthStencilState(&dsd, &g_pDepthState);

    D3D11_RASTERIZER_DESC rd = {};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    rd.ScissorEnable = FALSE;
    rd.DepthClipEnable = TRUE;
    g_pDevice->CreateRasterizerState(&rd, &g_pRastState);

    D3D11_SAMPLER_DESC smp = {};
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    smp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    g_pDevice->CreateSamplerState(&smp, &g_pSampler);

    auto makeTex = [&](int tw, int th, ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSRV) -> bool {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = tw;
        td.Height = th;
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g_pDevice->CreateTexture2D(&td, nullptr, outTex))) return false;
        return SUCCEEDED(g_pDevice->CreateShaderResourceView(*outTex, nullptr, outSRV));
    };

    if (!g_pVS || !g_pPS || !g_pInputLayout || !g_pVB || !g_pBlendState ||
        !g_pDepthState || !g_pRastState || !g_pSampler ||
        !makeTex(kEldritchBtnSize, kEldritchBtnSize, &g_pBtnTex, &g_pBtnSRV) ||
        !makeTex(kPanelW, kPanelH, &g_pPanelTex, &g_pPanelSRV) ||
        !makeTex(kWatchBarW, kWatchMaxH, &g_pWatchTex, &g_pWatchSRV)) {
        return recordFailure("CreateResources");
    }

    if (g_hGameWnd && !g_hGetMsgHook) {
        DWORD uiTid = GetWindowThreadProcessId(g_hGameWnd, nullptr);
        if (uiTid != 0) {
            g_hGetMsgHook = SetWindowsHookExW(WH_GETMESSAGE, Hook_GetMsgProc, g_hSelfMod, uiTid);
        }
    }

    g_DxInitFailCount = 0;
    g_BtnDirty = true;
    g_PanelDirty = true;
    g_WatchBarDirty = true;
    g_DxInitialized.store(true);
    Log("[DX11] Native in-game overlay v1.0 initialized (%dx%d, hwnd=0x%llX).",
        g_VpW.load(std::memory_order_relaxed), g_VpH.load(std::memory_order_relaxed),
        (unsigned long long)g_hGameWnd);
    return true;
}

static void DrawQuad(ID3D11ShaderResourceView* srv, int vpW, int vpH, int x, int y, int w, int h, float vMax = 1.0f) {
    if (!srv || !g_pVB || vpW <= 0 || vpH <= 0) return;

    float x0 = (2.0f * x / vpW) - 1.0f;
    float y0 = 1.0f - (2.0f * y / vpH);
    float x1 = (2.0f * (x + w) / vpW) - 1.0f;
    float y1 = 1.0f - (2.0f * (y + h) / vpH);

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (SUCCEEDED(g_pContext->Map(g_pVB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        auto* v = reinterpret_cast<QuadVertex*>(mapped.pData);
        v[0] = { x0, y0, 0.0f, 0.0f };
        v[1] = { x1, y0, 1.0f, 0.0f };
        v[2] = { x0, y1, 0.0f, vMax };
        v[3] = { x1, y0, 1.0f, 0.0f };
        v[4] = { x1, y1, 1.0f, vMax };
        v[5] = { x0, y1, 0.0f, vMax };
        g_pContext->Unmap(g_pVB, 0);
    }

    g_pContext->PSSetShaderResources(0, 1, &srv);
    g_pContext->Draw(6, 0);
}

static HRESULT STDMETHODCALLTYPE Hook_DXGI_Present(IDXGISwapChain* pSwap, UINT SyncInterval, UINT Flags) {
    auto orig = reinterpret_cast<PresentFn>(g_OrigPresentFn);
    static thread_local bool t_InPresent = false;
    if (t_InPresent || g_StopRequested.load(std::memory_order_relaxed)) {
        return orig(pSwap, SyncInterval, Flags);
    }
    t_InPresent = true;

    {
        std::lock_guard<std::mutex> dxLk(g_DxMutex);
        if (!g_DxInitialized.load()) {
            InitDx11ForSwapChain(pSwap);
        }
        if (g_DxInitialized.load() && pSwap == g_pSwapChain && EnsureRTV(pSwap)) {
            int vpW = g_VpW.load(std::memory_order_relaxed);
            int vpH = g_VpH.load(std::memory_order_relaxed);
            bool inMatch = IsInActualMatch();
            bool drawWatchBar = inMatch && IsPureWatchModeActive();
            bool drawBtn = inMatch && !drawWatchBar && g_Config.showFloatingButton.load(std::memory_order_relaxed);
            bool drawPanel = false;
            int bx = 0, by = 0, px = 0, py = 0, watchH = kWatchBarH;

            {
                std::lock_guard<std::mutex> uiLk(g_UiMutex);
                if (!inMatch) {
                    g_PanelOpen = false;
                    g_WatchListExpanded = false;
                    g_DraggingBtn = false;
                    g_DraggingPanel = false;
                    g_BtnPressed = false;
                    g_BtnHovered = false;
                    g_LastPanelHoverId = 0;
                    g_LastWatchHoverId = 0;
                }
                drawPanel = inMatch && g_PanelOpen && !drawWatchBar;
                uint64_t now = GetTickCount64();

                if (drawBtn) {
                    GetButtonRect(bx, by);
                    if (g_BtnDirty) {
                        UploadEyeballTexture();
                        g_BtnDirty = false;
                    }
                }
                if (drawWatchBar) {
                    if (HasTimeControls()) {
                        bool pNow = IsGamePaused();
                        int sNow = GetGameSpeed();
                        if (pNow != g_LastWatchPaused || sNow != g_LastWatchSpeed) {
                            g_WatchBarDirty = true;
                        }
                    }
                    if (g_WatchBarDirty || (now - g_LastWatchRefreshMs) >= 1000) {
                        PaintAndUploadWatchBarTexture();
                        g_WatchBarDirty = false;
                        g_LastWatchRefreshMs = now;
                    }
                    watchH = g_WatchActiveH;
                }
                if (drawPanel) {
                    ClampPanelPos();
                    px = g_PanelX;
                    py = g_PanelY;
                    if (g_PanelDirty || (now - g_LastPanelRefreshMs) >= 400) {
                        g_CachedStatus = GetRuntimeStatus();
                        PaintAndUploadPanelTexture();
                        g_PanelDirty = false;
                        g_LastPanelRefreshMs = now;
                    }
                }
            }

            if (drawBtn || drawPanel || drawWatchBar) {
                ID3D11RenderTargetView* oldRTV = nullptr;
                ID3D11DepthStencilView* oldDSV = nullptr;
                g_pContext->OMGetRenderTargets(1, &oldRTV, &oldDSV);

                ID3D11BlendState* oldBlend = nullptr;
                FLOAT oldBlendFactor[4] = {};
                UINT oldSampleMask = 0;
                g_pContext->OMGetBlendState(&oldBlend, oldBlendFactor, &oldSampleMask);

                ID3D11DepthStencilState* oldDepth = nullptr;
                UINT oldStencilRef = 0;
                g_pContext->OMGetDepthStencilState(&oldDepth, &oldStencilRef);

                ID3D11RasterizerState* oldRast = nullptr;
                g_pContext->RSGetState(&oldRast);

                D3D11_VIEWPORT oldVps[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
                UINT oldNumVps = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
                g_pContext->RSGetViewports(&oldNumVps, oldVps);

                D3D11_RECT oldScissors[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};
                UINT oldNumScissors = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
                g_pContext->RSGetScissorRects(&oldNumScissors, oldScissors);

                ID3D11InputLayout* oldLayout = nullptr;
                g_pContext->IAGetInputLayout(&oldLayout);
                D3D11_PRIMITIVE_TOPOLOGY oldTopo = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
                g_pContext->IAGetPrimitiveTopology(&oldTopo);
                ID3D11Buffer* oldVB = nullptr;
                UINT oldStride = 0, oldOffset = 0;
                g_pContext->IAGetVertexBuffers(0, 1, &oldVB, &oldStride, &oldOffset);

                ID3D11VertexShader* oldVS = nullptr;
                ID3D11PixelShader* oldPS = nullptr;
                ID3D11GeometryShader* oldGS = nullptr;
                ID3D11HullShader* oldHS = nullptr;
                ID3D11DomainShader* oldDS = nullptr;
                g_pContext->VSGetShader(&oldVS, nullptr, nullptr);
                g_pContext->PSGetShader(&oldPS, nullptr, nullptr);
                g_pContext->GSGetShader(&oldGS, nullptr, nullptr);
                g_pContext->HSGetShader(&oldHS, nullptr, nullptr);
                g_pContext->DSGetShader(&oldDS, nullptr, nullptr);

                ID3D11ShaderResourceView* oldSRV = nullptr;
                ID3D11SamplerState* oldSampler = nullptr;
                g_pContext->PSGetShaderResources(0, 1, &oldSRV);
                g_pContext->PSGetSamplers(0, 1, &oldSampler);

                D3D11_VIEWPORT vp = { 0.0f, 0.0f, (float)vpW, (float)vpH, 0.0f, 1.0f };
                g_pContext->RSSetViewports(1, &vp);
                g_pContext->RSSetState(g_pRastState);
                g_pContext->OMSetRenderTargets(1, &g_pRTV, nullptr);
                FLOAT zeroFactor[4] = { 0, 0, 0, 0 };
                g_pContext->OMSetBlendState(g_pBlendState, zeroFactor, 0xFFFFFFFF);
                g_pContext->OMSetDepthStencilState(g_pDepthState, 0);

                UINT stride = sizeof(QuadVertex), offset = 0;
                g_pContext->IASetInputLayout(g_pInputLayout);
                g_pContext->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
                g_pContext->IASetVertexBuffers(0, 1, &g_pVB, &stride, &offset);
                g_pContext->VSSetShader(g_pVS, nullptr, 0);
                g_pContext->PSSetShader(g_pPS, nullptr, 0);
                g_pContext->GSSetShader(nullptr, nullptr, 0);
                g_pContext->HSSetShader(nullptr, nullptr, 0);
                g_pContext->DSSetShader(nullptr, nullptr, 0);
                g_pContext->PSSetSamplers(0, 1, &g_pSampler);

                if (drawWatchBar) {
                    DrawQuad(g_pWatchSRV, vpW, vpH, (vpW - kWatchBarW) / 2, 12, kWatchBarW, watchH,
                             static_cast<float>(watchH) / static_cast<float>(kWatchMaxH));
                }
                if (drawBtn)   DrawQuad(g_pBtnSRV,   vpW, vpH, bx, by, kEldritchBtnSize, kEldritchBtnSize);
                if (drawPanel) DrawQuad(g_pPanelSRV, vpW, vpH, px, py, kPanelW, kPanelH);

                g_pContext->PSSetShaderResources(0, 1, &oldSRV);
                g_pContext->PSSetSamplers(0, 1, &oldSampler);
                g_pContext->VSSetShader(oldVS, nullptr, 0);
                g_pContext->PSSetShader(oldPS, nullptr, 0);
                g_pContext->GSSetShader(oldGS, nullptr, 0);
                g_pContext->HSSetShader(oldHS, nullptr, 0);
                g_pContext->DSSetShader(oldDS, nullptr, 0);
                g_pContext->IASetVertexBuffers(0, 1, &oldVB, &oldStride, &oldOffset);
                g_pContext->IASetPrimitiveTopology(oldTopo);
                g_pContext->IASetInputLayout(oldLayout);
                g_pContext->RSSetViewports(oldNumVps, oldVps);
                g_pContext->RSSetScissorRects(oldNumScissors, oldScissors);
                g_pContext->RSSetState(oldRast);
                g_pContext->OMSetDepthStencilState(oldDepth, oldStencilRef);
                g_pContext->OMSetBlendState(oldBlend, oldBlendFactor, oldSampleMask);
                g_pContext->OMSetRenderTargets(1, &oldRTV, oldDSV);

                if (oldSRV) oldSRV->Release();
                if (oldSampler) oldSampler->Release();
                if (oldVS) oldVS->Release();
                if (oldPS) oldPS->Release();
                if (oldGS) oldGS->Release();
                if (oldHS) oldHS->Release();
                if (oldDS) oldDS->Release();
                if (oldVB) oldVB->Release();
                if (oldLayout) oldLayout->Release();
                if (oldRast) oldRast->Release();
                if (oldDepth) oldDepth->Release();
                if (oldBlend) oldBlend->Release();
                if (oldRTV) oldRTV->Release();
                if (oldDSV) oldDSV->Release();
            }
        }
    }

    HRESULT hr = orig(pSwap, SyncInterval, Flags);
    t_InPresent = false;
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_DXGI_ResizeBuffers(IDXGISwapChain* pSwap, UINT BufferCount, UINT Width, UINT Height,
                                                         DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    auto orig = reinterpret_cast<ResizeBuffersFn>(g_OrigResizeFn);
    static thread_local bool t_InResize = false;
    if (t_InResize) {
        return orig(pSwap, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    }
    t_InResize = true;
    {
        std::lock_guard<std::mutex> dxLk(g_DxMutex);
        if (pSwap == g_pSwapChain) {
            ReleaseRTV();
        }
    }
    HRESULT hr = orig(pSwap, BufferCount, Width, Height, NewFormat, SwapChainFlags);
    t_InResize = false;
    return hr;
}

static bool InstallDxgiHooks(HMODULE hMod) {
    HMODULE hD3D11 = GetModuleHandleW(L"d3d11.dll");
    if (!hD3D11) hD3D11 = LoadLibraryW(L"d3d11.dll");
    auto pCreate = hD3D11 ? reinterpret_cast<D3D11CreateDeviceAndSwapChainFn>(
        GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain")) : nullptr;
    if (!pCreate) return false;

    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = hMod;
    wc.lpszClassName = L"HOI4ObsPlusDummyDX11";
    RegisterClassExW(&wc);

    HWND hDummy = CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW,
        0, 0, 16, 16, nullptr, nullptr, hMod, nullptr);
    if (!hDummy) {
        UnregisterClassW(wc.lpszClassName, hMod);
        return false;
    }

    DXGI_SWAP_CHAIN_DESC sd = {};
    sd.BufferCount = 1;
    sd.BufferDesc.Width = 16;
    sd.BufferDesc.Height = 16;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hDummy;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* pSwap = nullptr;
    ID3D11Device* pDev = nullptr;
    ID3D11DeviceContext* pCtx = nullptr;
    D3D_FEATURE_LEVEL fl = D3D_FEATURE_LEVEL_11_0;

    HRESULT hr = pCreate(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
        D3D11_SDK_VERSION, &sd, &pSwap, &pDev, &fl, &pCtx);
    if (FAILED(hr)) {
        hr = pCreate(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
            D3D11_SDK_VERSION, &sd, &pSwap, &pDev, &fl, &pCtx);
    }

    bool ok = false;
    if (SUCCEEDED(hr) && pSwap) {
        void** vtbl = *reinterpret_cast<void***>(pSwap);
        if (vtbl) {
            bool h1 = HookEngine::InstallDetourAuto(g_DetourPresent, vtbl[8], &Hook_DXGI_Present, "DXGI::Present");
            if (h1) g_OrigPresentFn = g_DetourPresent.trampoline;

            bool h2 = HookEngine::InstallDetourAuto(g_DetourResizeBuffers, vtbl[13], &Hook_DXGI_ResizeBuffers, "DXGI::ResizeBuffers");
            if (h2) g_OrigResizeFn = g_DetourResizeBuffers.trampoline;

            const char* m1 = h1 ? (g_DetourPresent.isE9Chain ? "near5_e9_chain" : (g_DetourPresent.usedNear5 ? "near5" : "abs14")) : "none";
            const char* m2 = h2 ? (g_DetourResizeBuffers.isE9Chain ? "near5_e9_chain" : (g_DetourResizeBuffers.usedNear5 ? "near5" : "abs14")) : "none";

            ok = h1 && h2;
            Log("[DX11] DXGI hooks installed: Present=%d(%s) ResizeBuffers=%d(%s)", (int)h1, m1, (int)h2, m2);
            FlushLogs();
        }
    }

    if (pSwap) pSwap->Release();
    if (pCtx)  pCtx->Release();
    if (pDev)  pDev->Release();
    DestroyWindow(hDummy);
    UnregisterClassW(wc.lpszClassName, hMod);
    return ok;
}

void RunOverlayUiThread(HMODULE hMod) {
    g_hSelfMod = hMod;
    for (int i = 0; i < 200 && !g_StopRequested.load(); ++i) {
        if (GetModuleHandleW(L"d3d11.dll") != nullptr) break;
        Sleep(50);
    }
    if (g_StopRequested.load()) return;

    InstallDxgiHooks(hMod);

    while (!g_StopRequested.load()) {
        Sleep(100);
    }
}

void StopOverlayUiThread() {
    g_StopRequested.store(true);
    std::lock_guard<std::mutex> dxLk(g_DxMutex);
    if (g_hGetMsgHook) {
        UnhookWindowsHookEx(g_hGetMsgHook);
        g_hGetMsgHook = nullptr;
    }
    if (g_DetourPresent.installed) HookEngine::RemoveDetour(g_DetourPresent);
    if (g_DetourResizeBuffers.installed) HookEngine::RemoveDetour(g_DetourResizeBuffers);
    ReleaseAllDxResources();

    auto freeDib = [](HDC& dc, HBITMAP& bmp, HGDIOBJ& oldBmp, uint32_t*& bits) {
        if (dc) {
            if (oldBmp) SelectObject(dc, oldBmp);
            if (bmp) DeleteObject(bmp);
            DeleteDC(dc);
            dc = nullptr; bmp = nullptr; oldBmp = nullptr; bits = nullptr;
        }
    };
    freeDib(g_hPanelDC, g_hPanelBmp, g_hOldBmp, g_pPanelBits);
    freeDib(g_hWatchDC, g_hWatchBmp, g_hOldWatchBmp, g_pWatchBits);

    if (g_hFont)      { DeleteObject(g_hFont); g_hFont = nullptr; }
    if (g_hFontBold)  { DeleteObject(g_hFontBold); g_hFontBold = nullptr; }
    if (g_hFontSmall) { DeleteObject(g_hFontSmall); g_hFontSmall = nullptr; }
}

} // namespace ObsPlus
