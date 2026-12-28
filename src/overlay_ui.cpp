#include "overlay_ui.h"
#include "overlay_shaders.h"
#include "hoi4_hooks.h"
#include "hook_engine.h"
#include "hook_util.h"
#include "config.h"
#include "eldritch_icon_data.h"
#include <d3d11.h>
#include <dxgi.h>
#include <windowsx.h>
#include <string>
#include <vector>
#include <mutex>
#include <atomic>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <cmath>

namespace ObsPlus {
using PresentFn       = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwap, UINT SyncInterval, UINT Flags);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain* pSwap, UINT BufferCount, UINT Width, UINT Height, DXGI_FORMAT NewFormat, UINT SwapChainFlags);
using D3D11CreateDeviceAndSwapChainFn = HRESULT(WINAPI*)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*, ID3D11DeviceContext**);
using GetDpiForWindowFn = UINT(WINAPI*)(HWND);

static constexpr int kPanelW    = 360;
static constexpr int kPanelH    = 224;
static constexpr int kWatchBarW = 936;
static constexpr int kWatchBarH = 36;
static constexpr int kWatchMaxH = 292;
static constexpr int kWatchTopY = 10;

struct QuadVertex {
    float x, y;
    float u, v;
};

struct UiRect {
    int x = 0, y = 0, w = 0, h = 0;
    bool Contains(int px, int py) const noexcept {
        return px >= x && px < x + w && py >= y && py < y + h;
    }
};

static HookEngine::Detour g_DetourPresent;
static HookEngine::Detour g_DetourResizeBuffers;
static std::atomic<bool>  g_StopRequested{ false };
static std::atomic<bool>  g_DxInitialized{ false };
static std::mutex         g_DxMutex;
static int                g_DxInitFailCount = 0;
static uint64_t           g_LastDxInitFailMs = 0;

static IDXGISwapChain*           g_pSwapChain   = nullptr;
static ID3D11Device*             g_pDevice      = nullptr;
static ID3D11DeviceContext*      g_pContext     = nullptr;
static ID3D11RenderTargetView*   g_pRTV         = nullptr;
static ID3D11VertexShader*       g_pVS          = nullptr;
static ID3D11PixelShader*        g_pPSSdr       = nullptr;
static ID3D11PixelShader*        g_pPSHdr       = nullptr;
static ID3D11InputLayout*        g_pInputLayout = nullptr;
static ID3D11Buffer*             g_pVB          = nullptr;
static ID3D11BlendState*         g_pBlendState  = nullptr;
static ID3D11DepthStencilState*  g_pDepthState  = nullptr;
static ID3D11RasterizerState*    g_pRastState   = nullptr;
static ID3D11SamplerState*       g_pSamplerLin  = nullptr;
static ID3D11SamplerState*       g_pSamplerPt   = nullptr;
static bool                      g_IsHdrScrgb   = false;

static ID3D11Texture2D*          g_pBtnTex      = nullptr;
static ID3D11ShaderResourceView* g_pBtnSRV      = nullptr;
static ID3D11Texture2D*          g_pPanelTex    = nullptr;
static ID3D11ShaderResourceView* g_pPanelSRV    = nullptr;
static ID3D11Texture2D*          g_pWatchTex    = nullptr;
static ID3D11ShaderResourceView* g_pWatchSRV    = nullptr;
static int                       g_TexDibScale  = 1;

static HDC      g_hPanelDC      = nullptr;
static HBITMAP  g_hPanelBmp     = nullptr;
static HGDIOBJ  g_hOldBmp       = nullptr;
static uint32_t*g_pPanelBits    = nullptr;

static HDC      g_hWatchDC      = nullptr;
static HBITMAP  g_hWatchBmp     = nullptr;
static HGDIOBJ  g_hOldWatchBmp  = nullptr;
static uint32_t*g_pWatchBits    = nullptr;
static int      g_CurDibScale   = 0;

static HFONT    g_hFontZh       = nullptr;
static HFONT    g_hFontZhBold   = nullptr;
static HFONT    g_hFontZhSmall  = nullptr;
static HFONT    g_hFontEn       = nullptr;
static HFONT    g_hFontEnBold   = nullptr;
static HFONT    g_hFontEnSmall  = nullptr;

static uint32_t g_BakedLogo24[24 * 24] = {};
static uint32_t g_BakedLogo48[48 * 48] = {};
static bool     g_LogoBaked = false;

static HMODULE          g_hSelfMod    = nullptr;
static HWND             g_hGameWnd    = nullptr;
static HHOOK            g_hGetMsgHook = nullptr;
static std::atomic<int> g_VpW{ 1920 };
static std::atomic<int> g_VpH{ 1080 };
static std::atomic<float> g_UiScale{ 1.0f };

static std::mutex g_UiMutex;
static bool g_PanelOpen        = false;
static bool g_PanelPosInited   = false;
static int  g_PanelX           = 60;
static int  g_PanelY           = 80;
static bool g_DraggingPanel    = false;
static int  g_DragOffX         = 0, g_DragOffY = 0;

struct EyeHighlight {
    static constexpr int durationMs = 120;
    int progressMs = 0;
    int targetMs = 0;
    uint64_t lastMs = 0;

    void SetHovered(bool hovered) {
        const int target = hovered ? durationMs : 0;
        if (target == targetMs) return;
        targetMs = target;
        lastMs = GetTickCount64();
    }

    bool Moving() const { return progressMs != targetMs; }

    bool Advance(uint64_t now) {
        if (!Moving() || now <= lastMs) return false;
        const int step = static_cast<int>(std::min<uint64_t>(now - lastMs, durationMs));
        lastMs = now;
        progressMs = std::clamp(progressMs + (targetMs ? step : -step), 0, durationMs);
        return true;
    }

    float Strength() const {
        const float t = static_cast<float>(progressMs) / durationMs;
        return t * t * (3.f - 2.f * t);
    }
};
static EyeHighlight g_EyeHighlight;
static bool g_BtnPressed       = false;
static bool g_DraggingBtn      = false;
static bool g_BtnDraggedMoved  = false;
static int  g_BtnDragStartX    = 0, g_BtnDragStartY = 0;
static int  g_BtnStartPosX     = 0, g_BtnStartPosY  = 0;
static int  g_BtnCurX          = -1, g_BtnCurY      = -1;

static bool g_OverlayOwnsLBtn  = false;
static bool g_OverlayOwnsRBtn  = false;
static bool g_EatNextEscUp     = false;

static int  g_MouseX           = -1, g_MouseY = -1;
static int  g_LastPanelHoverId = 0;
static int  g_LastWatchHoverId = 0;
static int  g_LastBoardRowHov  = -1;
static bool g_WatchPeekRevealed = false;

static bool     g_BtnDirty           = true;
static bool     g_PanelDirty         = true;
static bool     g_WatchBarDirty      = true;
static bool     g_WatchListExpanded  = false;
static bool     g_WatchHasWars       = false;
static bool     g_LastWatchPaused    = false;
static int      g_LastWatchSpeed     = 3;
static uint32_t g_LastWatchGen       = 0;
static WatchDate g_LastWatchDate;
static std::wstring g_WatchLossText;
static int      g_WatchActiveH       = kWatchBarH;
static std::vector<int32_t> g_LastBoardTags;

static RuntimeStatus g_CachedStatus;
static WatchNotice g_PanelNotice = WatchNotice::None;
static bool g_HasTnoAction = false;

static void SyncNotices(bool inMatch, bool watching) {
    auto notice = inMatch && !watching ? TakeWatchNotice() : WatchNotice::None;
    if (!inMatch) {
        g_PanelNotice = WatchNotice::None;
    } else if (notice != WatchNotice::None) {
        g_PanelNotice = notice;
        g_PanelOpen = true;
        g_PanelDirty = true;
    }
    if (!watching && g_WatchListExpanded) {
        g_WatchListExpanded = false;
        g_LastBoardTags.clear();
        g_WatchBarDirty = true;
    }
    const bool pending = inMatch && HasPendingTnoEvent();
    if (g_HasTnoAction != pending) {
        g_HasTnoAction = pending;
        g_BtnDirty = g_PanelDirty = true;
    }
}

static constexpr UiRect g_RcTitleBar  = { 0,   0, 162, 36 };
static constexpr UiRect g_RcModeBadge = { 164, 7, 108, 22 };
static constexpr UiRect g_RcLangBtn   = { 278, 7, 42,  22 };
static constexpr UiRect g_RcCloseBtn  = { 326, 6, 26,  24 };

static constexpr UiRect g_RcChk[4] = {
    { 14, 44,  kPanelW - 28, 24 },
    { 14, 70,  kPanelW - 28, 24 },
    { 14, 96,  kPanelW - 28, 24 },
    { 14, 122, kPanelW - 28, 24 },
};
static constexpr UiRect g_RcFooter    = { 14, 195, kPanelW - 28, 22 };
static constexpr UiRect g_RcPureWatch = { 14,  158, 146, 32 };
static constexpr UiRect g_RcQuickFow  = { 166, 158, 84,  32 };
static constexpr UiRect g_RcQuickHai  = { 256, 158, 90,  32 };

static constexpr UiRect kWatchRcText   = { 12,  0, 362, kWatchBarH };
static constexpr UiRect kWatchRcPause  = { 378, 6, 54,  24 };
static constexpr int    kWatchSpdX0    = 436;
static constexpr int    kWatchSpdStep  = 21;
static constexpr int    kWatchSpdW     = 19;
static constexpr UiRect kWatchRcAuto   = { 544, 6, 26,  24 };
static constexpr UiRect kWatchRcBoard  = { 574, 6, 74,  24 };
static constexpr UiRect kWatchRcScale  = { 652, 6, 82,  24 };
static constexpr UiRect kWatchRcView   = { 738, 6, 64,  24 };
static constexpr UiRect kWatchRcHide   = { 806, 6, 40,  24 };
static constexpr UiRect kWatchRcExit   = { 850, 6, 78,  24 };
static constexpr UiRect kWatchRcCumul  = { 12,  kWatchBarH + 4, 152, 18 };

static constexpr UiRect WatchBoardRow(int index) {
    constexpr int width = (kWatchBarW - 2 * 12 - 8) / 2;
    return { 12 + (index % 2) * (width + 8), kWatchBarH + 26 + (index / 2) * 24, width, 20 };
}

static bool IsEnglishUi() {
    int lang = g_Config.language.load(std::memory_order_relaxed);
    if (lang == 1) return true;
    if (lang == 0) return false;
    return PRIMARYLANGID(GetUserDefaultUILanguage()) != LANG_CHINESE;
}

static inline uint8_t ClampByte(int v) {
    return static_cast<uint8_t>(v < 0 ? 0 : (v > 255 ? 255 : v));
}

static float ComputeAdaptiveUiScale(int vpW, int vpH, HWND hwnd) {
    float dpiScale = 1.0f;
    if (hwnd) {
        static auto pGetDpiForWindow = reinterpret_cast<GetDpiForWindowFn>(
            GetProcAddress(GetModuleHandleW(L"user32.dll"), "GetDpiForWindow"));
        if (pGetDpiForWindow) {
            UINT dpi = pGetDpiForWindow(hwnd);
            if (dpi >= 96 && dpi <= 288) dpiScale = static_cast<float>(dpi) / 96.0f;
        }
    }
    float resScale = static_cast<float>(vpH) / 1080.0f;
    float s = std::max(dpiScale, resScale);
    if (s < 0.85f) s = 0.85f;
    if (s > 1.85f) s = 1.85f;

    float maxFitW = static_cast<float>(std::max(320, vpW - 16)) / static_cast<float>(kWatchBarW);
    if (s > maxFitW) s = std::max(0.65f, maxFitW);
    return s;
}

static int LogicalVpW() {
    float s = g_UiScale.load(std::memory_order_relaxed);
    return std::max(320, static_cast<int>(std::lround(g_VpW.load(std::memory_order_relaxed) / s)));
}

static int LogicalVpH() {
    float s = g_UiScale.load(std::memory_order_relaxed);
    return std::max(240, static_cast<int>(std::lround(g_VpH.load(std::memory_order_relaxed) / s)));
}

static std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return L"";
    int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
    return w;
}

static std::wstring FormatCasualties(int64_t cas) {
    if (cas < 0) cas = 0;
    wchar_t buf[32];
    if (cas >= 1000000000LL) {
        swprintf_s(buf, L"%.2fB", (double)cas / 1000000000.0);
    } else if (cas >= 1000000LL) {
        swprintf_s(buf, L"%.2fM", (double)cas / 1000000.0);
    } else if (cas >= 1000LL) {
        swprintf_s(buf, L"%.1fK", (double)cas / 1000.0);
    } else {
        swprintf_s(buf, L"%lld", (long long)cas);
    }
    return buf;
}

// The eye uses back-buffer pixels for drawing, hit testing and dragging. Its
// source texture and the DPI-scaled panel have independent dimensions.
static UiRect GetButtonRect() {
    const int width = g_VpW.load(std::memory_order_relaxed);
    const int height = g_VpH.load(std::memory_order_relaxed);
    const float s = g_UiScale.load(std::memory_order_relaxed);
    const int size = std::clamp(static_cast<int>(std::lround(height * 30.f / 1080.f)), 24, 60);
    const int margin = static_cast<int>(std::lround(4 * s));
    const int spanX = width - size, spanY = height - size;
    int x = g_BtnCurX, y = g_BtnCurY;
    if (!g_DraggingBtn) {
        const float nx = g_Config.floatBtnNormX.load(std::memory_order_relaxed);
        const float ny = g_Config.floatBtnNormY.load(std::memory_order_relaxed);
        if (nx >= 0.f && nx <= 1.f && ny >= 0.f && ny <= 1.f) {
            x = static_cast<int>(std::lround(nx * spanX));
            y = static_cast<int>(std::lround(ny * spanY));
        } else {
            const int lx = g_Config.floatBtnX.load(std::memory_order_relaxed);
            const int ly = g_Config.floatBtnY.load(std::memory_order_relaxed);
            const bool saved = lx >= 0 && ly >= 0;
            x = saved ? std::lround(lx * s) : spanX - std::lround(94 * s);
            y = saved ? std::lround(ly * s) : spanY - std::lround(46 * s);
        }
    }
    return { std::clamp(x, margin, std::max(margin, spanX - margin)),
             std::clamp(y, margin, std::max(margin, spanY - margin)), size, size };
}

static void EndButtonDrag() {
    if (g_BtnDraggedMoved) {
        const auto rect = GetButtonRect();
        const float s = g_UiScale.load(std::memory_order_relaxed);
        const int spanX = std::max(1, g_VpW.load(std::memory_order_relaxed) - rect.w);
        const int spanY = std::max(1, g_VpH.load(std::memory_order_relaxed) - rect.h);
        g_Config.floatBtnNormX.store(static_cast<float>(rect.x) / spanX);
        g_Config.floatBtnNormY.store(static_cast<float>(rect.y) / spanY);
        // Keep the legacy INI coordinates in logical UI units.
        g_Config.floatBtnX.store(std::lround(rect.x / s));
        g_Config.floatBtnY.store(std::lround(rect.y / s));
        RequestSaveConfigAsync();
    }
    g_DraggingBtn = g_BtnPressed = false;
    g_BtnCurX = g_BtnCurY = -1;
    g_BtnDirty = true;
}

static void ClampPanelPos() {
    int lw = LogicalVpW();
    int lh = LogicalVpH();
    if (!g_PanelPosInited) {
        const auto rect = GetButtonRect();
        const float s = g_UiScale.load(std::memory_order_relaxed);
        const int left = std::lround(rect.x / s);
        g_PanelX = left >= kPanelW + 20 ? left - kPanelW - 12 : std::lround((rect.x + rect.w) / s) + 12;
        g_PanelY = std::lround((rect.y + rect.h) / s) - kPanelH;
        g_PanelPosInited = true;
    }
    if (g_PanelX < 8) g_PanelX = 8;
    if (g_PanelY < 8) g_PanelY = 8;
    if (g_PanelX > lw - kPanelW - 8) g_PanelX = std::max(8, lw - kPanelW - 8);
    if (g_PanelY > lh - kPanelH - 8) g_PanelY = std::max(8, lh - kPanelH - 8);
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
    if (g_HasTnoAction && g_RcFooter.Contains(lx, ly)) return 11;
    return 0;
}

static void BakeLogoBitmap(uint32_t* outPixels, int dstSize) {
    for (int y = 0; y < dstSize; ++y) {
        float fy = (y + 0.5f) * (static_cast<float>(kEldritchBtnSize) / static_cast<float>(dstSize)) - 0.5f;
        int y0 = std::max(0, std::min(kEldritchBtnSize - 1, static_cast<int>(std::floor(fy))));
        int y1 = std::min(kEldritchBtnSize - 1, y0 + 1);
        float wy = std::max(0.0f, fy - y0);
        for (int x = 0; x < dstSize; ++x) {
            float fx = (x + 0.5f) * (static_cast<float>(kEldritchBtnSize) / static_cast<float>(dstSize)) - 0.5f;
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
            if (sa < 1.0f) { outPixels[y * dstSize + x] = 0; continue; }

            uint32_t sr = ClampByte(static_cast<int>((((c00 >> 16) & 0xFF) * a00 + ((c10 >> 16) & 0xFF) * a10 +
                                                      ((c01 >> 16) & 0xFF) * a01 + ((c11 >> 16) & 0xFF) * a11) / sa + 0.5f));
            uint32_t sg = ClampByte(static_cast<int>((((c00 >> 8) & 0xFF) * a00 + ((c10 >> 8) & 0xFF) * a10 +
                                                      ((c01 >> 8) & 0xFF) * a01 + ((c11 >> 8) & 0xFF) * a11) / sa + 0.5f));
            uint32_t sb = ClampByte(static_cast<int>(((c00 & 0xFF) * a00 + (c10 & 0xFF) * a10 +
                                                      (c01 & 0xFF) * a01 + (c11 & 0xFF) * a11) / sa + 0.5f));
            outPixels[y * dstSize + x] = (ClampByte(static_cast<int>(sa + 0.5f)) << 24) | (sr << 16) | (sg << 8) | sb;
        }
    }
}

static void FreeGdiDibs() {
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
    g_CurDibScale = 0;
}

static void InitGdiSurfaces(int dibScale) {
    if (!g_LogoBaked) {
        BakeLogoBitmap(g_BakedLogo24, 24);
        BakeLogoBitmap(g_BakedLogo48, 48);
        g_LogoBaked = true;
    }

    if (!g_hFontZh) {
        auto mkFont = [](int h, int weight, const wchar_t* face) {
            return CreateFontW(h, 0, 0, 0, weight, FALSE, FALSE, FALSE,
                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, ANTIALIASED_QUALITY,
                DEFAULT_PITCH | FF_DONTCARE, face);
        };
        g_hFontZh      = mkFont(-14, FW_NORMAL,   L"Microsoft YaHei UI");
        g_hFontZhBold  = mkFont(-14, FW_SEMIBOLD, L"Microsoft YaHei UI");
        g_hFontZhSmall = mkFont(-12, FW_NORMAL,   L"Microsoft YaHei UI");
        g_hFontEn      = mkFont(-14, FW_NORMAL,   L"Segoe UI");
        g_hFontEnBold  = mkFont(-14, FW_SEMIBOLD, L"Segoe UI");
        g_hFontEnSmall = mkFont(-12, FW_NORMAL,   L"Segoe UI");
    }

    if (g_CurDibScale == dibScale && g_hPanelDC && g_hWatchDC) return;
    FreeGdiDibs();

    auto makeDib = [dibScale](int logW, int logH, HDC& dc, HBITMAP& bmp, HGDIOBJ& oldBmp, uint32_t*& bits) {
        HDC hScr = GetDC(nullptr);
        dc = CreateCompatibleDC(hScr);
        BITMAPINFO bmi = {};
        bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bmi.bmiHeader.biWidth = logW * dibScale;
        bmi.bmiHeader.biHeight = -(logH * dibScale);
        bmi.bmiHeader.biPlanes = 1;
        bmi.bmiHeader.biBitCount = 32;
        bmi.bmiHeader.biCompression = BI_RGB;
        bmp = CreateDIBSection(hScr, &bmi, DIB_RGB_COLORS, reinterpret_cast<void**>(&bits), nullptr, 0);
        oldBmp = SelectObject(dc, bmp);
        ReleaseDC(nullptr, hScr);

        SelectObject(dc, GetStockObject(DC_BRUSH));
        SelectObject(dc, GetStockObject(DC_PEN));
        if (dibScale > 1) {
            SetGraphicsMode(dc, GM_ADVANCED);
            XFORM xf = { static_cast<FLOAT>(dibScale), 0.0f, 0.0f, static_cast<FLOAT>(dibScale), 0.0f, 0.0f };
            SetWorldTransform(dc, &xf);
        }
    };

    makeDib(kPanelW, kPanelH, g_hPanelDC, g_hPanelBmp, g_hOldBmp, g_pPanelBits);
    makeDib(kWatchBarW, kWatchMaxH, g_hWatchDC, g_hWatchBmp, g_hOldWatchBmp, g_pWatchBits);
    g_CurDibScale = dibScale;
}

static void DrawBox(HDC hdc, const UiRect& r, COLORREF fill, COLORREF border) {
    SetDCBrushColor(hdc, fill);
    SetDCPenColor(hdc, border);
    Rectangle(hdc, r.x, r.y, r.x + r.w, r.y + r.h);
}

static void DrawTextRect(HDC hdc, const UiRect& r, const wchar_t* txt, COLORREF col, HFONT font, UINT fmt) {
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, col);
    HGDIOBJ of = SelectObject(hdc, font);
    RECT rc = { r.x, r.y, r.x + r.w, r.y + r.h };
    DrawTextW(hdc, txt, -1, &rc, fmt | DT_NOPREFIX);
    SelectObject(hdc, of);
}

static void ApplyRoundedBorderPremultAlpha(uint32_t* bits, int w, int h, float rad, int baseAlpha,
                                           uint8_t brR, uint8_t brG, uint8_t brB, float borderPx,
                                           UiRect area = {}) {
    if (!area.w) area = { 0, 0, w, h };
    const float halfW = w * 0.5f;
    const float halfH = h * 0.5f;
    const float inW = halfW - rad - 0.5f;
    const float inH = halfH - rad - 0.5f;

    for (int y = area.y; y < area.y + area.h; ++y) {
        float dy = std::fabs((y + 0.5f) - halfH) - inH;
        uint32_t* row = bits + static_cast<size_t>(y) * w;
        for (int x = area.x; x < area.x + area.w; ++x) {
            float dx = std::fabs((x + 0.5f) - halfW) - inW;
            float sdf = (dx > 0.0f && dy > 0.0f)
                ? (std::sqrt(dx * dx + dy * dy) - rad)
                : ((dx > dy ? dx : dy) - rad);

            if (sdf > 0.7f) {
                row[x] = 0;
                continue;
            }

            int a = baseAlpha;
            if (sdf > -0.7f) {
                float cov = std::clamp((0.7f - sdf) / 1.4f, 0.0f, 1.0f);
                a = static_cast<int>(baseAlpha * cov);
            }

            uint32_t px = row[x];
            int r = static_cast<int>((px >> 16) & 0xFF);
            int g = static_cast<int>((px >> 8) & 0xFF);
            int b = static_cast<int>(px & 0xFF);

            if (sdf > -(borderPx + 0.6f) && sdf <= 0.6f) {
                float edgeBlend = 1.0f;
                if (sdf < -borderPx) {
                    edgeBlend = std::clamp((sdf + borderPx + 0.6f) / 0.6f, 0.0f, 1.0f);
                }
                r = static_cast<int>(r * (1.0f - edgeBlend) + brR * edgeBlend);
                g = static_cast<int>(g * (1.0f - edgeBlend) + brG * edgeBlend);
                b = static_cast<int>(b * (1.0f - edgeBlend) + brB * edgeBlend);
                if (a < 245 && sdf <= 0.0f) a = std::max(a, 245);
            }

            uint32_t pr = static_cast<uint32_t>(r * a / 255);
            uint32_t pg = static_cast<uint32_t>(g * a / 255);
            uint32_t pb = static_cast<uint32_t>(b * a / 255);
            row[x] = (static_cast<uint32_t>(a) << 24) | (pr << 16) | (pg << 8) | pb;
        }
    }
}

static void UploadEyeballTexture() {
    if (!g_pContext || !g_pBtnTex) return;

    const int w = kEldritchBtnSize;
    const int h = kEldritchBtnSize;
    uint32_t pxOut[kEldritchBtnSize * kEldritchBtnSize];

    const float highlight = g_EyeHighlight.Strength();
    bool pressed = g_BtnPressed;
    int brightDelta = pressed ? -22 : std::lround(24 * highlight);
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
            if (highlight > 0.f) {
                float dist = std::sqrt((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
                float ringDist = std::fabs(dist - rimRadius);
                if (ringDist < 1.8f) {
                    float ringAlpha = highlight * (1.8f - ringDist) / 1.8f;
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

    if (g_HasTnoAction) {
        for (int y = 0; y < 12; ++y) {
            for (int x = 0; x < 12; ++x) {
                const int r2 = (x - 6) * (x - 6) + (y - 6) * (y - 6);
                if (r2 <= 34) pxOut[y * w + w - 12 + x] = r2 <= 20 ? 0xFFFFB846 : 0xFF141820;
            }
        }
    }
    g_pContext->UpdateSubresource(g_pBtnTex, 0, nullptr, pxOut, w * 4, 0);
}

static void PaintAndUploadPanelTexture() {
    if (!g_pContext || !g_pPanelTex) return;
    const int ds = g_TexDibScale;
    InitGdiSurfaces(ds);
    if (!g_hPanelDC || !g_pPanelBits) return;

    int localMx = g_MouseX - g_PanelX;
    int localMy = g_MouseY - g_PanelY;
    bool en = IsEnglishUi();
    HFONT fReg  = en ? g_hFontEn      : g_hFontZh;
    HFONT fBold = en ? g_hFontEnBold  : g_hFontZhBold;
    HFONT fSm   = en ? g_hFontEnSmall : g_hFontZhSmall;

    HDC hdc = g_hPanelDC;

    DrawBox(hdc, { 0, 0, kPanelW, kPanelH }, RGB(20, 24, 32), RGB(20, 24, 32));
    DrawBox(hdc, { 1, 1, kPanelW - 2, 36 }, RGB(27, 34, 46), RGB(44, 62, 82));

    DrawTextRect(hdc, { 36, 2, 126, 34 }, L"HOI4 Observer+", RGB(236, 244, 255), fBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    bool badgeHov = g_RcModeBadge.Contains(localMx, localMy);
    bool canSwitch = g_CachedStatus.inGame && g_CachedStatus.hasObserveSwitch &&
                     (!g_CachedStatus.isObserver || g_CachedStatus.canSwitchToPlayer);
    const wchar_t* badgeTxt = !g_CachedStatus.inGame ? (en ? L"Lobby" : L"大厅")
        : (g_CachedStatus.isObserver
            ? (canSwitch ? (en ? L"Observer ⇄" : L"观察者 ⇄")
                         : (badgeHov ? (en ? L"Pick Nation" : L"先点选国家") : (en ? L"Observer" : L"观察者")))
            : (canSwitch ? (en ? L"Player ⇄" : L"玩家模式 ⇄") : (en ? L"Player" : L"玩家模式")));
    COLORREF badgeBg = !g_CachedStatus.inGame ? RGB(54, 58, 68)
        : (g_CachedStatus.isObserver
            ? (!canSwitch ? RGB(34, 50, 62) : (badgeHov ? RGB(38, 120, 148) : RGB(28, 92, 112)))
            : (!canSwitch ? RGB(40, 58, 46) : (badgeHov ? RGB(58, 112, 72)  : RGB(42, 84, 54))));
    COLORREF badgeBd = !canSwitch ? RGB(64, 82, 96) : (badgeHov ? RGB(130, 232, 255) : RGB(88, 152, 182));
    COLORREF badgeFg = canSwitch ? RGB(238, 250, 255) : RGB(154, 172, 188);
    DrawBox(hdc, g_RcModeBadge, badgeBg, badgeBd);
    DrawTextRect(hdc, g_RcModeBadge, badgeTxt, badgeFg, fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool langHov = g_RcLangBtn.Contains(localMx, localMy);
    DrawBox(hdc, g_RcLangBtn, langHov ? RGB(48, 68, 90) : RGB(34, 44, 58), langHov ? RGB(104, 198, 236) : RGB(68, 86, 108));
    DrawTextRect(hdc, g_RcLangBtn, en ? L"中文" : L"EN", RGB(224, 242, 255), g_hFontZhSmall, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool closeHov = g_RcCloseBtn.Contains(localMx, localMy);
    DrawBox(hdc, g_RcCloseBtn, closeHov ? RGB(176, 48, 56) : RGB(38, 44, 56), closeHov ? RGB(230, 86, 94) : RGB(68, 78, 94));
    DrawTextRect(hdc, g_RcCloseBtn, L"×", RGB(242, 246, 252), fBold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool chkState[4] = {
        g_Config.unlockObserverCommands.load(std::memory_order_relaxed),
        g_Config.blockMiscPopups.load(std::memory_order_relaxed),
        g_Config.blockSuperEvents.load(std::memory_order_relaxed),
        g_Config.blockIndependentPanels.load(std::memory_order_relaxed)
    };
    const wchar_t* chkZh[4] = {
        L"观察者交互解锁 (国策/科技/外交/事件/GUI)",
        L"拦截杂项弹窗 (欢迎/和平/核弹，保留顶栏)",
        g_Config.muteBlockedSuperEvents.load() ? L"拦截超级事件并静音 (Super Events)" : L"拦截超级事件 (保留声音)",
        L"拦截独立机制窗 (南极/大选/欧盟，手点放行)"
    };
    const wchar_t* chkEn[4] = {
        L"Unlock Observer (Focus/Tech/Dip/GUI)",
        L"Block Misc Popups (Keep Topbar HUD)",
        g_Config.muteBlockedSuperEvents.load() ? L"Block & Mute Super Events (TNO/TFR/RF)" : L"Block Super Events (Keep Audio)",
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
            SetDCPenColor(hdc, RGB(255, 255, 255));
            MoveToEx(hdc, box.x + 3, box.y + 7, nullptr);
            LineTo(hdc, box.x + 6, box.y + 11);
            LineTo(hdc, box.x + 12, box.y + 4);
            MoveToEx(hdc, box.x + 3, box.y + 8, nullptr);
            LineTo(hdc, box.x + 6, box.y + 12);
            LineTo(hdc, box.x + 12, box.y + 5);
        }
        UiRect lbl = { g_RcChk[i].x + 22, g_RcChk[i].y, g_RcChk[i].w - 22, g_RcChk[i].h };
        DrawTextRect(hdc, lbl, chkLbl[i], RGB(226, 234, 244), (i == 0) ? fBold : fReg,
            DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    }

    bool watchHov = g_RcPureWatch.Contains(localMx, localMy);
    DrawBox(hdc, g_RcPureWatch,
        watchHov ? RGB(42, 128, 158) : RGB(30, 96, 122),
        watchHov ? RGB(118, 232, 255) : RGB(78, 178, 212));
    DrawTextRect(hdc, g_RcPureWatch,
        en ? L"★ Pure Watch" : L"★ 纯粹看海模式",
        RGB(240, 252, 255), fBold, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    auto drawMiniBtn = [&](const UiRect& r, const wchar_t* txt, bool on, bool avail) {
        bool hov = r.Contains(localMx, localMy);
        COLORREF bg = !avail ? RGB(26, 28, 34)
            : (on ? (hov ? RGB(42, 108, 134) : RGB(32, 86, 108))
                  : (hov ? RGB(42, 48, 62)   : RGB(30, 35, 46)));
        COLORREF bd = on ? RGB(92, 194, 228) : (hov ? RGB(86, 106, 130) : RGB(56, 66, 84));
        DrawBox(hdc, r, bg, bd);
        DrawTextRect(hdc, r, txt, avail ? RGB(232, 242, 252) : RGB(118, 126, 140),
            fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    };

    wchar_t fowBuf[32], haiBuf[32];
    if (!g_CachedStatus.hasFowFlag) swprintf_s(fowBuf, en ? L"FOW:--" : L"迷雾:--");
    else swprintf_s(fowBuf, en ? L"FOW:%s" : L"迷雾:%s", g_CachedStatus.fowEnabled ? (en ? L"ON" : L"开") : (en ? L"OFF" : L"关"));

    if (!g_CachedStatus.hasHumanAiFlag) swprintf_s(haiBuf, L"AI:--");
    else swprintf_s(haiBuf, L"HumanAI:%s", g_CachedStatus.humanAiEnabled ? (en ? L"ON" : L"开") : (en ? L"OFF" : L"关"));

    drawMiniBtn(g_RcQuickFow, fowBuf, g_CachedStatus.fowEnabled, g_CachedStatus.hasFowFlag);
    drawMiniBtn(g_RcQuickHai, haiBuf, g_CachedStatus.humanAiEnabled, g_CachedStatus.hasHumanAiFlag);

    const wchar_t* footer = nullptr;
    if (g_PanelNotice == WatchNotice::EntryFailed)
        footer = en ? L"Observer switch failed. Check game state." : L"切换失败，未进入观察者。请确认当前对局状态";
    else if (g_PanelNotice == WatchNotice::RestoreFailed)
        footer = en ? L"Control not restored. Click Observer to retry." : L"未能接管原国家，点上方「观察者」重试";
    else if (g_PanelNotice == WatchNotice::FocusFailed)
        footer = en ? L"Could not restore the observed nation." : L"未能恢复原观察目标，请重新选择国家";
    else if (g_PanelNotice == WatchNotice::LostObserver)
        footer = en ? L"Observer mode ended. Pure Watch stopped." : L"观察者状态已改变，已停止看海";
    else if (g_HasTnoAction) {
        const bool hover = g_RcFooter.Contains(localMx, localMy);
        DrawBox(hdc, g_RcFooter, hover ? RGB(96, 72, 40) : RGB(58, 44, 30), RGB(166, 126, 64));
        footer = en ? L"Open pending TNO event to choose its option" : L"有待处理的 TNO 事件，点击打开原事件";
    }
    if (footer) {
        DrawTextRect(hdc, g_RcFooter, footer, RGB(255, 202, 128), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    } else {
        DrawTextRect(hdc, g_RcFooter, en ? L"ESC closes this panel or exits Pure Watch" : L"按 ESC 关闭面板或退出纯粹看海",
            RGB(144, 160, 180), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    GdiFlush();

    const int logoSz = 24 * ds;
    const uint32_t* logoSrc = (ds >= 2) ? g_BakedLogo48 : g_BakedLogo24;
    const int texW = kPanelW * ds;
    const int texH = kPanelH * ds;
    const int offX = 8 * ds;
    const int offY = 6 * ds;
    for (int y = 0; y < logoSz; ++y) {
        for (int x = 0; x < logoSz; ++x) {
            uint32_t c = logoSrc[y * logoSz + x];
            uint32_t sa = (c >> 24) & 0xFF;
            if (sa == 0) continue;
            uint32_t& dst = g_pPanelBits[(offY + y) * texW + (offX + x)];
            uint32_t sr = (c >> 16) & 0xFF, sg = (c >> 8) & 0xFF, sb = c & 0xFF;
            uint32_t dr = (dst >> 16) & 0xFF, dg = (dst >> 8) & 0xFF, db = dst & 0xFF;
            uint32_t inv = 255 - sa;
            dst = (((sr * sa + dr * inv) / 255) << 16) | (((sg * sa + dg * inv) / 255) << 8) | ((sb * sa + db * inv) / 255);
        }
    }

    ApplyRoundedBorderPremultAlpha(g_pPanelBits, texW, texH, 9.0f * ds, 240, 68, 134, 168, 1.25f * ds);
    g_pContext->UpdateSubresource(g_pPanelTex, 0, nullptr, g_pPanelBits, texW * 4, 0);
}

static constexpr UiRect kWatchCaption = { kWatchRcText.x, 4, kWatchRcText.w, kWatchBarH - 8 };

static void DrawWatchCaption(WatchDate date) {
    wchar_t text[160];
    if (date.year) {
        swprintf_s(text, L"%04d.%02d.%02d | %s", date.year, date.month, date.day, g_WatchLossText.c_str());
    } else {
        wcscpy_s(text, g_WatchLossText.c_str());
    }
    DrawTextRect(g_hWatchDC, kWatchCaption, text, RGB(234, 244, 255),
        IsEnglishUi() ? g_hFontEnBold : g_hFontZhBold, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    g_LastWatchDate = date;
}

static void UploadWatchRegion(UiRect rect) {
    const int ds = g_TexDibScale;
    const int pitch = kWatchBarW * ds;
    const UiRect area{rect.x * ds, rect.y * ds, rect.w * ds, rect.h * ds};
    GdiFlush();
    ApplyRoundedBorderPremultAlpha(g_pWatchBits, pitch, g_WatchActiveH * ds, 10.0f * ds,
                                   228, 76, 152, 190, 1.25f * ds, area);
    D3D11_BOX box{static_cast<UINT>(area.x), static_cast<UINT>(area.y), 0,
                  static_cast<UINT>(area.x + area.w), static_cast<UINT>(area.y + area.h), 1};
    g_pContext->UpdateSubresource(g_pWatchTex, 0, &box, g_pWatchBits + area.y * pitch + area.x, pitch * 4, 0);
}

static void PaintAndUploadWatchBarTexture(WatchDate date) {
    if (!g_pContext || !g_pWatchTex) return;
    const int ds = g_TexDibScale;
    InitGdiSurfaces(ds);
    if (!g_hWatchDC || !g_pWatchBits) return;

    auto ws = GetWarWatchSnapshot();
    g_LastWatchGen = ws.generation;
    bool en = IsEnglishUi();
    HFONT fBold = en ? g_hFontEnBold  : g_hFontZhBold;
    HFONT fSm   = en ? g_hFontEnSmall : g_hFontZhSmall;
    HDC hdc = g_hWatchDC;

    bool hasWars = ws.valid && (ws.warringNations > 0 && ws.totalCasualties > 0 && !ws.topNations.empty());
    g_WatchHasWars = hasWars;
    if (!hasWars) g_WatchListExpanded = false;
    bool showBoard = g_WatchListExpanded && hasWars;
    int shownCount = showBoard ? std::min<int>((int)ws.topNations.size(), 16) : 0;
    int rows = (shownCount + 1) / 2;
    bool hasOverflow = showBoard && (ws.warringNations > shownCount);
    int activeH = showBoard ? (kWatchBarH + 26 + rows * 24 + (hasOverflow ? 22 : 4)) : kWatchBarH;
    if (activeH > kWatchMaxH) activeH = kWatchMaxH;
    g_WatchActiveH = activeH;

    g_LastBoardTags.clear();
    for (int i = 0; i < shownCount; ++i)
        g_LastBoardTags.push_back(ws.topNations[i].present ? ws.topNations[i].tag : 0);

    const int texW = kWatchBarW * ds;
    const int activeTexH = activeH * ds;
    std::memset(g_pWatchBits, 0, static_cast<size_t>(texW) * activeTexH * 4);

    DrawBox(hdc, { 0, 0, kWatchBarW, activeH }, RGB(16, 20, 28), RGB(16, 20, 28));
    if (showBoard) {
        DrawBox(hdc, { 1, 1, kWatchBarW - 2, kWatchBarH - 1 }, RGB(22, 28, 38), RGB(44, 68, 88));
    }

    if (!ws.valid) {
        g_WatchLossText = en ? L"Casualty data unavailable" : L"伤亡数据暂不可用";
    } else if (hasWars) {
        wchar_t casBuf[96];
        if (en) {
            swprintf_s(casBuf, L"%s: %s (%d)",
                ws.isCumulative ? L"Total Loss" : L"War Loss",
                FormatCasualties(ws.totalCasualties).c_str(), ws.warringNations);
        } else {
            swprintf_s(casBuf, L"%s: %s (%d国)",
                ws.isCumulative ? L"本局累计伤亡" : L"全球交战伤亡",
                FormatCasualties(ws.totalCasualties).c_str(), ws.warringNations);
        }
        g_WatchLossText = casBuf;
    } else {
        g_WatchLossText = en ? L"No recorded losses" : L"暂无伤亡记录";
    }
    DrawWatchCaption(date);

    int wx = (LogicalVpW() - kWatchBarW) / 2;
    int lx = g_MouseX - wx;
    int ly = g_MouseY - kWatchTopY;

    bool hasTime  = HasTimeControls();
    bool isPaused = hasTime ? IsGamePaused() : false;
    int  curSpeed = hasTime ? GetGameSpeed() : 3;
    g_LastWatchPaused = isPaused;
    g_LastWatchSpeed  = curSpeed;

    bool pauseHov = hasTime && kWatchRcPause.Contains(lx, ly);
    COLORREF pauseBg = !hasTime ? RGB(24, 28, 36)
        : (isPaused ? (pauseHov ? RGB(158, 72, 42) : RGB(126, 52, 32))
                    : (pauseHov ? RGB(40, 108, 78) : RGB(28, 78, 56)));
    COLORREF pauseBd = !hasTime ? RGB(52, 60, 74)
        : (isPaused ? (pauseHov ? RGB(255, 194, 120) : RGB(224, 138, 76))
                    : (pauseHov ? RGB(124, 236, 178) : RGB(72, 168, 122)));
    DrawBox(hdc, kWatchRcPause, pauseBg, pauseBd);
    const wchar_t* pauseLbl = isPaused ? (en ? L"PAUSE" : L"已暂停") : (en ? L"▶ RUN" : L"▶ 运行");
    DrawTextRect(hdc, kWatchRcPause, pauseLbl,
        hasTime ? (isPaused ? RGB(255, 224, 176) : RGB(214, 252, 230)) : RGB(114, 124, 140),
        fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    for (int s = 1; s <= 5; ++s) {
        UiRect rcSpd = { kWatchSpdX0 + (s - 1) * kWatchSpdStep, 6, kWatchSpdW, 24 };
        bool spdHov = hasTime && rcSpd.Contains(lx, ly);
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
            exact ? fBold : fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
    }

    bool autoOn  = g_Config.autoUnpausePureWatch.load(std::memory_order_relaxed);
    bool autoHov = hasTime && kWatchRcAuto.Contains(lx, ly);
    DrawBox(hdc, kWatchRcAuto,
        !hasTime ? RGB(24, 28, 36) : (autoOn ? (autoHov ? RGB(48, 134, 102) : RGB(34, 98, 74)) : (autoHov ? RGB(44, 54, 70) : RGB(26, 32, 44))),
        !hasTime ? RGB(52, 60, 74) : (autoOn ? RGB(114, 232, 176) : (autoHov ? RGB(104, 186, 220) : RGB(56, 68, 86))));
    DrawTextRect(hdc, kWatchRcAuto, en ? L"AFK" : L"续",
        autoOn ? RGB(224, 255, 236) : RGB(144, 160, 180), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool boardHov = hasWars && (kWatchRcText.Contains(lx, ly) || kWatchRcBoard.Contains(lx, ly));
    DrawBox(hdc, kWatchRcBoard,
        !hasWars ? RGB(24, 28, 36) : (showBoard ? (boardHov ? RGB(74, 52, 60) : RGB(54, 42, 48)) : (boardHov ? RGB(46, 82, 108) : RGB(30, 44, 58))),
        !hasWars ? RGB(52, 60, 74) : (showBoard ? RGB(224, 118, 118) : (boardHov ? RGB(126, 224, 255) : RGB(78, 134, 168))));
    const wchar_t* boardLbl = showBoard ? (en ? L"Hide ▲" : L"收起 ▲") : (en ? L"List ▼" : L"伤亡榜 ▼");
    DrawTextRect(hdc, kWatchRcBoard, boardLbl,
        hasWars ? (showBoard ? RGB(255, 210, 210) : RGB(214, 240, 255)) : RGB(114, 124, 140),
        fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const bool hasViews = HasWatchCounterViews();
    const auto view = g_Config.watchCounterView.load(std::memory_order_relaxed);
    const bool battlesOnly = hasViews && view == WatchCounterView::Battles;
    const bool viewHov = hasViews && kWatchRcView.Contains(lx, ly);
    const wchar_t* viewLabel = !hasViews ? (en ? L"Default" : L"默认") :
        battlesOnly ? (en ? L"Battles" : L"仅战斗") :
        view == WatchCounterView::Detailed ? (en ? L"Detailed" : L"详细显示") :
                                             (en ? L"Grouped" : L"自动聚合");
    DrawBox(hdc, kWatchRcView, viewHov ? RGB(46, 98, 124) : RGB(30, 44, 58),
            viewHov ? RGB(126, 224, 255) : RGB(78, 134, 168));
    DrawTextRect(hdc, kWatchRcView, viewLabel, hasViews ? RGB(214, 242, 255) : RGB(114, 124, 140),
                 fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    const bool canScale = CanScaleUnitCounters();
    bool scaleHov = canScale && kWatchRcScale.Contains(lx, ly);
    int sp = GetEffectiveUnitCounterScalePct();
    wchar_t scaleTxt[32];
    if (!canScale) wcscpy_s(scaleTxt, en ? L"Cnt Off" : L"兵牌已关");
    else if (sp % 10 == 0) swprintf_s(scaleTxt, en ? L"Cnt %.1fx" : L"兵牌 %.1fx", sp / 100.0);
    else swprintf_s(scaleTxt, en ? L"Cnt %.2fx" : L"兵牌 %.2fx", sp / 100.0);
    DrawBox(hdc, kWatchRcScale,
        scaleHov ? RGB(46, 98, 124) : (sp != 100 ? RGB(30, 74, 96) : RGB(30, 38, 50)),
        scaleHov ? RGB(126, 224, 255) : (sp != 100 ? RGB(88, 184, 220) : RGB(68, 86, 108)));
    DrawTextRect(hdc, kWatchRcScale, scaleTxt, canScale ? RGB(214, 242, 255) : RGB(114, 124, 140),
                 fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool hideOn  = g_Config.watchBarAutoHide.load(std::memory_order_relaxed);
    bool hideHov = kWatchRcHide.Contains(lx, ly);
    DrawBox(hdc, kWatchRcHide,
        hideOn ? (hideHov ? RGB(54, 118, 148) : RGB(36, 84, 108)) : (hideHov ? RGB(44, 58, 76) : RGB(28, 36, 48)),
        hideOn ? RGB(120, 224, 255) : (hideHov ? RGB(100, 174, 212) : RGB(60, 74, 94)));
    DrawTextRect(hdc, kWatchRcHide, en ? (hideOn ? L"Auto" : L"Pin") : (hideOn ? L"隐栏" : L"常驻"),
        hideOn ? RGB(224, 248, 255) : RGB(178, 198, 218), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    bool exitHov = kWatchRcExit.Contains(lx, ly);
    DrawBox(hdc, kWatchRcExit, exitHov ? RGB(48, 84, 108) : RGB(32, 50, 66), exitHov ? RGB(126, 224, 255) : RGB(84, 168, 204));
    DrawTextRect(hdc, kWatchRcExit, en ? L"Exit(ESC)" : L"退出(ESC)", RGB(206, 240, 255), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

    if (showBoard) {
        bool cumHov = kWatchRcCumul.Contains(lx, ly);
        DrawBox(hdc, kWatchRcCumul,
            cumHov ? RGB(46, 72, 96) : RGB(26, 36, 48),
            cumHov ? RGB(120, 218, 252) : RGB(62, 88, 114));
        const wchar_t* modeLbl = ws.isCumulative
            ? (en ? L"Session total ⇄" : L"本局累计 ⇄")
            : (en ? L"Mode: Active Wars ⇄"    : L"模式: 当前战事 ⇄");
        DrawTextRect(hdc, kWatchRcCumul, modeLbl, RGB(196, 232, 255), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);

        DrawTextRect(hdc, { 172, kWatchBarH + 4, kWatchBarW - 184, 18 },
            en ? L"Click an active nation to observe it" : L"点击仍在场的国家可切换观察目标",
            RGB(134, 156, 178), fSm, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);

        int64_t maxCas = std::max<int64_t>(1, ws.topNations[0].casualties);
        for (int idx = 0; idx < shownCount; ++idx) {
            const auto row = WatchBoardRow(idx);
            const int rx = row.x, ry = row.y, colW = row.w;
            const auto& n = ws.topNations[idx];
            bool rowHov = (idx == g_LastBoardRowHov);

            DrawBox(hdc, row,
                rowHov ? RGB(34, 44, 60) : RGB(22, 26, 36),
                rowHov ? RGB(108, 196, 232) : RGB(40, 48, 62));

            int barW = static_cast<int>((double)(colW - 2) * (double)n.casualties / (double)maxCas);
            if (barW < 2) barW = 2;
            if (barW > colW - 2) barW = colW - 2;
            DrawBox(hdc, { rx + 1, ry + 1, barW, 18 },
                rowHov ? RGB(98, 40, 48) : RGB(76, 30, 36),
                rowHov ? RGB(134, 56, 68) : RGB(98, 38, 46));

            wchar_t rankBuf[16];
            swprintf_s(rankBuf, L"#%d", idx + 1);
            DrawTextRect(hdc, { rx + 4, ry, 28, 20 }, rankBuf,
                (idx < 3) ? RGB(255, 204, 118) : RGB(156, 174, 196),
                fSm, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

            std::wstring wName = Utf8ToWide(n.name);
            if (!n.present) wName += en ? L" (Inactive)" : L"（已退场）";
            DrawTextRect(hdc, { rx + 32, ry, colW - 102, 20 }, wName.c_str(),
                !n.present ? RGB(170, 170, 180) : (rowHov ? RGB(255, 255, 255) : RGB(234, 242, 252)),
                fSm, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

            std::wstring wCas = FormatCasualties(n.casualties);
            DrawTextRect(hdc, { rx + colW - 68, ry, 62, 20 }, wCas.c_str(),
                RGB(255, 168, 168), fSm, DT_RIGHT | DT_VCENTER | DT_SINGLELINE);
        }

        if (hasOverflow) {
            int more = ws.warringNations - shownCount;
            wchar_t footBuf[96];
            if (en) swprintf_s(footBuf, L"... and %d more nations (%d total)", more, ws.warringNations);
            else swprintf_s(footBuf, L"… 及另外 %d 个国家（共 %d 国有伤亡记录）", more, ws.warringNations);
            DrawTextRect(hdc, { 12, activeH - 22, kWatchBarW - 24, 18 }, footBuf,
                RGB(154, 172, 194), fSm, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
        }
    }

    UploadWatchRegion({ 0, 0, kWatchBarW, activeH });
    g_WatchBarDirty = false;
}

static void UpdateWatchBarTexture() {
    const auto date = GetWatchDate();
    const bool timeChanged = HasTimeControls() &&
        (IsGamePaused() != g_LastWatchPaused || GetGameSpeed() != g_LastWatchSpeed);
    if (g_WatchBarDirty || timeChanged || GetWarWatchGeneration() != g_LastWatchGen) {
        PaintAndUploadWatchBarTexture(date);
    } else if (date != g_LastWatchDate && g_pContext && g_pWatchTex && g_hWatchDC && g_pWatchBits) {
        // Only the caption changed. Preserve the premultiplied board and button pixels.
        const COLORREF bg = g_WatchActiveH > kWatchBarH ? RGB(22, 28, 38) : RGB(16, 20, 28);
        DrawBox(g_hWatchDC, kWatchCaption, bg, bg);
        DrawWatchCaption(date);
        UploadWatchRegion(kWatchCaption);
    }
}

static POINT MouseViewportPosition(HWND msgHwnd, HWND gameHwnd, LPARAM lp, bool isScreenCoords) {
    POINT pt = { GET_X_LPARAM(lp), GET_Y_LPARAM(lp) };
    if (isScreenCoords) {
        ScreenToClient(gameHwnd, &pt);
    } else if (msgHwnd && msgHwnd != gameHwnd) {
        ClientToScreen(msgHwnd, &pt);
        ScreenToClient(gameHwnd, &pt);
    }
    RECT cr = {};
    int vx = pt.x, vy = pt.y;
    if (GetClientRect(gameHwnd, &cr) && cr.right > 0 && cr.bottom > 0) {
        vx = pt.x * g_VpW.load(std::memory_order_relaxed) / cr.right;
        vy = pt.y * g_VpH.load(std::memory_order_relaxed) / cr.bottom;
    }
    return { vx, vy };
}

static void ClearTransientHoverAndDrag() {
    if (g_DraggingBtn) EndButtonDrag();
    g_DraggingPanel = false;
    g_OverlayOwnsLBtn = false;
    g_OverlayOwnsRBtn = false;
    g_EyeHighlight.SetHovered(false);
    if (g_LastPanelHoverId != 0) { g_LastPanelHoverId = 0; g_PanelDirty = true; }
    if (g_LastWatchHoverId != 0 || g_LastBoardRowHov != -1) {
        g_LastWatchHoverId = 0;
        g_LastBoardRowHov = -1;
        g_WatchBarDirty = true;
    }
    g_WatchPeekRevealed = false;
}

static bool HandleOverlayMessage(HWND msgHwnd, HWND gameHwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (g_StopRequested.load(std::memory_order_relaxed)) return false;

    if (msg == WM_KILLFOCUS || msg == WM_CANCELMODE || msg == WM_CAPTURECHANGED ||
        msg == WM_MOUSELEAVE || (msg == WM_ACTIVATE && LOWORD(wParam) == WA_INACTIVE)) {
        std::lock_guard<std::mutex> lk(g_UiMutex);
        ClearTransientHoverAndDrag();
        return false;
    }

    if (msg == WM_KEYDOWN && wParam == VK_SPACE && !(lParam & 0x40000000) &&
        IsPureWatchModeActive() && !IsGamePaused()) {
        NoteNativePauseKey();
    }
    if (msg == WM_KEYUP && wParam == VK_ESCAPE && g_EatNextEscUp) {
        g_EatNextEscUp = false;
        return true;
    }
    if (msg == WM_KEYDOWN && wParam == VK_ESCAPE) {
        const bool isRepeat = (lParam & 0x40000000) != 0;
        if (g_EatNextEscUp && isRepeat) {
            return true;
        }
        if (!isRepeat && IsInActualMatch()) {
            if (IsPureWatchModeActive()) {
                g_EatNextEscUp = true;
                RequestEngineFlagAction(EngineFlagAction::ExitPureWatchMode);
                std::lock_guard<std::mutex> lk(g_UiMutex);
                g_WatchListExpanded = false;
                g_LastWatchHoverId = 0;
                g_LastBoardRowHov = -1;
                g_BtnDirty = true;
                g_PanelDirty = true;
                g_WatchBarDirty = true;
                return true;
            }
            std::lock_guard<std::mutex> lk(g_UiMutex);
            if (g_PanelOpen) {
                g_EatNextEscUp = true;
                g_PanelOpen = false;
                g_PanelNotice = WatchNotice::None;
                g_LastPanelHoverId = 0;
                g_PanelDirty = true;
                return true;
            }
        }
    }

    const bool isMouseMsg =
        (msg == WM_MOUSEMOVE || msg == WM_LBUTTONDOWN || msg == WM_LBUTTONUP || msg == WM_LBUTTONDBLCLK ||
         msg == WM_RBUTTONDOWN || msg == WM_RBUTTONUP || msg == WM_RBUTTONDBLCLK ||
         msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MBUTTONDBLCLK ||
         msg == WM_XBUTTONDOWN || msg == WM_XBUTTONUP ||
         msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL);
    if (!isMouseMsg) return false;

    const bool isScreenCoords = (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL);
    const POINT mouse = MouseViewportPosition(msgHwnd, gameHwnd, lParam, isScreenCoords);
    const float uiScale = g_UiScale.load(std::memory_order_relaxed);
    const int mx = std::lround(mouse.x / uiScale);
    const int my = std::lround(mouse.y / uiScale);

    std::lock_guard<std::mutex> lk(g_UiMutex);
    g_MouseX = mx;
    g_MouseY = my;

    bool inMatch = IsInActualMatch();
    if (!inMatch) {
        g_PanelOpen = false;
        g_WatchListExpanded = false;
        ClearTransientHoverAndDrag();
        return false;
    }

    bool watchOn = IsPureWatchModeActive();
    bool btnVisible = !watchOn && g_Config.showFloatingButton.load(std::memory_order_relaxed);
    bool autoHide = watchOn && g_Config.watchBarAutoHide.load(std::memory_order_relaxed);

    int wx = (LogicalVpW() - kWatchBarW) / 2;

    if (autoHide) {
        if (my <= 14 || g_WatchListExpanded || (g_WatchPeekRevealed && my <= kWatchTopY + g_WatchActiveH + 8)) {
            g_WatchPeekRevealed = true;
        } else {
            g_WatchPeekRevealed = false;
        }
    } else {
        g_WatchPeekRevealed = true;
    }

    bool watchVisible = watchOn && (!autoHide || g_WatchPeekRevealed);

    const UiRect rcBtn = btnVisible ? GetButtonRect() : UiRect{};
    UiRect rcPanel     = { g_PanelX, g_PanelY, kPanelW, kPanelH };
    UiRect rcWatchFull = { wx, kWatchTopY, kWatchBarW, g_WatchActiveH };

    int lxW = mx - wx;
    int lyW = my - kWatchTopY;

    int hoverWatchSpeed = 0;
    if (watchVisible && HasTimeControls()) {
        for (int s = 1; s <= 5; ++s) {
            if (UiRect{ kWatchSpdX0 + (s - 1) * kWatchSpdStep, 6, kWatchSpdW, 24 }.Contains(lxW, lyW)) {
                hoverWatchSpeed = s;
                break;
            }
        }
    }

    int hoverBoardRow = -1;
    if (watchVisible && g_WatchListExpanded && g_WatchHasWars && !g_LastBoardTags.empty()) {
        for (int idx = 0; idx < static_cast<int>(g_LastBoardTags.size()); ++idx) {
            const auto rRow = WatchBoardRow(idx);
            if (g_LastBoardTags[idx] > 0 && rRow.Contains(lxW, lyW)) { hoverBoardRow = idx; break; }
        }
    }

    bool overPanel      = g_PanelOpen && !watchOn && rcPanel.Contains(mx, my);
    bool overBtn        = btnVisible && !overPanel && rcBtn.Contains(mouse.x, mouse.y);
    bool overWatchPause = watchVisible && HasTimeControls() && kWatchRcPause.Contains(lxW, lyW);
    bool overWatchAuto  = watchVisible && HasTimeControls() && kWatchRcAuto.Contains(lxW, lyW);
    bool overWatchBoard = watchVisible && (kWatchRcText.Contains(lxW, lyW) || kWatchRcBoard.Contains(lxW, lyW));
    bool overWatchView  = watchVisible && HasWatchCounterViews() && kWatchRcView.Contains(lxW, lyW);
    bool overWatchScale = watchVisible && kWatchRcScale.Contains(lxW, lyW) && CanScaleUnitCounters();
    bool overWatchHide  = watchVisible && kWatchRcHide.Contains(lxW, lyW);
    bool overWatchExit  = watchVisible && kWatchRcExit.Contains(lxW, lyW);
    bool overWatchCumul = watchVisible && g_WatchListExpanded && g_WatchHasWars && kWatchRcCumul.Contains(lxW, lyW);
    bool overWatchAny   = watchVisible && rcWatchFull.Contains(mx, my);

    if (msg == WM_MOUSEMOVE) {
        if ((g_DraggingBtn || g_DraggingPanel) && ((wParam & MK_LBUTTON) == 0)) {
            if (g_DraggingPanel) g_DraggingPanel = false;
            if (g_DraggingBtn) EndButtonDrag();
            g_OverlayOwnsLBtn = false;
        }

        if (g_DraggingPanel) {
            g_PanelX = mx - g_DragOffX;
            g_PanelY = my - g_DragOffY;
            ClampPanelPos();
            return true;
        }
        if (g_DraggingBtn) {
            int dx = mouse.x - g_BtnDragStartX;
            int dy = mouse.y - g_BtnDragStartY;
            if (std::max(std::abs(dx), std::abs(dy)) > 3 * uiScale) g_BtnDraggedMoved = true;
            if (g_BtnDraggedMoved) {
                g_BtnCurX = g_BtnStartPosX + dx;
                g_BtnCurY = g_BtnStartPosY + dy;
            }
            return true;
        }
        g_EyeHighlight.SetHovered(overBtn);

        int watchHoverId = 0;
        if (watchVisible) {
            if (overWatchExit) watchHoverId = 3;
            else if (overWatchHide) watchHoverId = 6;
            else if (overWatchView) watchHoverId = 8;
            else if (overWatchScale) watchHoverId = 2;
            else if (overWatchBoard && g_WatchHasWars) watchHoverId = 1;
            else if (overWatchAuto) watchHoverId = 5;
            else if (overWatchPause) watchHoverId = 4;
            else if (overWatchCumul) watchHoverId = 7;
            else if (hoverWatchSpeed > 0) watchHoverId = 10 + hoverWatchSpeed;
        }
        if (watchHoverId != g_LastWatchHoverId || hoverBoardRow != g_LastBoardRowHov) {
            g_LastWatchHoverId = watchHoverId;
            g_LastBoardRowHov  = hoverBoardRow;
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
            g_OverlayOwnsLBtn = true;
            RequestEngineFlagAction(EngineFlagAction::TogglePause);
            g_WatchBarDirty = true;
            return true;
        }
        if (hoverWatchSpeed > 0) {
            g_OverlayOwnsLBtn = true;
            RequestSetGameSpeed(hoverWatchSpeed);
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchAuto) {
            g_OverlayOwnsLBtn = true;
            g_Config.autoUnpausePureWatch.store(!g_Config.autoUnpausePureWatch.load(std::memory_order_relaxed));
            RequestSaveConfigAsync();
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchView) {
            g_OverlayOwnsLBtn = true;
            const auto current = g_Config.watchCounterView.load();
            g_Config.watchCounterView.store(current == WatchCounterView::Grouped ? WatchCounterView::Battles :
                current == WatchCounterView::Battles ? WatchCounterView::Detailed : WatchCounterView::Grouped);
            RequestSaveConfigAsync();
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchScale) {
            g_OverlayOwnsLBtn = true;
            StepUnitCounterScale(+1);
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchHide) {
            g_OverlayOwnsLBtn = true;
            g_Config.watchBarAutoHide.store(!g_Config.watchBarAutoHide.load(std::memory_order_relaxed));
            RequestSaveConfigAsync();
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchExit) {
            g_OverlayOwnsLBtn = true;
            RequestEngineFlagAction(EngineFlagAction::ExitPureWatchMode);
            g_WatchListExpanded = false;
            g_LastWatchHoverId = 0;
            g_LastBoardRowHov = -1;
            g_BtnDirty = true;
            g_PanelDirty = true;
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchCumul) {
            g_OverlayOwnsLBtn = true;
            g_Config.cumulativeCasualties.store(!g_Config.cumulativeCasualties.load(std::memory_order_relaxed));
            RequestSaveConfigAsync();
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchBoard) {
            g_OverlayOwnsLBtn = true;
            if (g_WatchHasWars) {
                g_WatchListExpanded = !g_WatchListExpanded;
                g_WatchBarDirty = true;
            }
            return true;
        }
        if (hoverBoardRow >= 0 && hoverBoardRow < static_cast<int>(g_LastBoardTags.size())) {
            g_OverlayOwnsLBtn = true;
            RequestObserveCountry(g_LastBoardTags[hoverBoardRow]);
            return true;
        }
        if (overWatchAny) {
            g_OverlayOwnsLBtn = true;
            return true;
        }
        if (overPanel) {
            g_OverlayOwnsLBtn = true;
            int lx = mx - g_PanelX;
            int ly = my - g_PanelY;

            const bool openTno = g_PanelNotice == WatchNotice::None && g_HasTnoAction && g_RcFooter.Contains(lx, ly);
            if (!g_RcLangBtn.Contains(lx, ly)) g_PanelNotice = WatchNotice::None;
            if (openTno) {
                RequestShowTnoEvent();
                g_PanelOpen = false;
                g_LastPanelHoverId = 0;
            } else if (g_RcCloseBtn.Contains(lx, ly)) {
                g_PanelOpen = false;
                g_LastPanelHoverId = 0;
            } else if (g_RcLangBtn.Contains(lx, ly)) {
                g_Config.language.store(IsEnglishUi() ? 0 : 1);
                RequestSaveConfigAsync();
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
                RequestSaveConfigAsync();
            } else if (g_RcChk[1].Contains(lx, ly)) {
                g_Config.blockMiscPopups.store(!g_Config.blockMiscPopups.load());
                RequestForceRefreshAllWindows();
                RequestSaveConfigAsync();
            } else if (g_RcChk[2].Contains(lx, ly)) {
                g_Config.blockSuperEvents.store(!g_Config.blockSuperEvents.load());
                RequestForceRefreshAllWindows();
                RequestSaveConfigAsync();
            } else if (g_RcChk[3].Contains(lx, ly)) {
                g_Config.blockIndependentPanels.store(!g_Config.blockIndependentPanels.load());
                RequestForceRefreshAllWindows();
                RequestSaveConfigAsync();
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
            g_OverlayOwnsLBtn = true;
            g_EyeHighlight.SetHovered(true);
            g_DraggingBtn = true;
            g_BtnDraggedMoved = false;
            g_BtnPressed = true;
            g_BtnDragStartX = mouse.x;
            g_BtnDragStartY = mouse.y;
            g_BtnStartPosX = g_BtnCurX = rcBtn.x;
            g_BtnStartPosY = g_BtnCurY = rcBtn.y;
            g_BtnDirty = true;
            return true;
        }
    }
    else if (msg == WM_LBUTTONUP) {
        bool owned = g_OverlayOwnsLBtn;
        g_OverlayOwnsLBtn = false;
        if (g_DraggingPanel) {
            g_DraggingPanel = false;
            return true;
        }
        if (g_DraggingBtn) {
            EndButtonDrag();
            g_EyeHighlight.SetHovered(overBtn);
            if (!g_BtnDraggedMoved) {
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

        if (owned) return true;
    }
    else if (msg == WM_RBUTTONDOWN || msg == WM_RBUTTONDBLCLK) {
        if (overWatchScale) {
            g_OverlayOwnsRBtn = true;
            StepUnitCounterScale(-1);
            g_WatchBarDirty = true;
            return true;
        }
        if (overWatchBoard) {
            g_OverlayOwnsRBtn = true;
            g_Config.cumulativeCasualties.store(!g_Config.cumulativeCasualties.load(std::memory_order_relaxed));
            RequestSaveConfigAsync();
            g_WatchBarDirty = true;
            return true;
        }
        if (overPanel || overWatchAny) {
            g_OverlayOwnsRBtn = true;
            return true;
        }
    }
    else if (msg == WM_RBUTTONUP) {
        bool owned = g_OverlayOwnsRBtn;
        g_OverlayOwnsRBtn = false;
        if (owned) return true;
    }
    else if (msg == WM_MBUTTONDOWN || msg == WM_MBUTTONUP || msg == WM_MBUTTONDBLCLK ||
             msg == WM_XBUTTONDOWN || msg == WM_XBUTTONUP ||
             msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
        if (overPanel || overWatchAny) return true;
    }

    return false;
}

static LRESULT CALLBACK Hook_GetMsgProc(int code, WPARAM wParam, LPARAM lParam) {
    if (code == HC_ACTION && wParam == PM_REMOVE && lParam != 0) {
        auto* m = reinterpret_cast<MSG*>(lParam);
        if (g_hGameWnd && (m->hwnd == g_hGameWnd || GetAncestor(m->hwnd, GA_ROOT) == g_hGameWnd)) {
            if (HandleOverlayMessage(m->hwnd, g_hGameWnd, m->message, m->wParam, m->lParam)) {
                m->message = WM_NULL;
            }
        }
    }
    return CallNextHookEx(nullptr, code, wParam, lParam);
}

static void ReleaseRTV() {
    if (g_pRTV) { g_pRTV->Release(); g_pRTV = nullptr; }
}

static void ReleaseOverlayTextures() {
    if (g_pWatchSRV) { g_pWatchSRV->Release(); g_pWatchSRV = nullptr; }
    if (g_pWatchTex) { g_pWatchTex->Release(); g_pWatchTex = nullptr; }
    if (g_pPanelSRV) { g_pPanelSRV->Release(); g_pPanelSRV = nullptr; }
    if (g_pPanelTex) { g_pPanelTex->Release(); g_pPanelTex = nullptr; }
    if (g_pBtnSRV)   { g_pBtnSRV->Release();   g_pBtnSRV = nullptr; }
    if (g_pBtnTex)   { g_pBtnTex->Release();   g_pBtnTex = nullptr; }
}

static void ReleaseAllDxResources() {
    ReleaseRTV();
    ReleaseOverlayTextures();
    if (g_pSamplerPt)   { g_pSamplerPt->Release();   g_pSamplerPt = nullptr; }
    if (g_pSamplerLin)  { g_pSamplerLin->Release();  g_pSamplerLin = nullptr; }
    if (g_pRastState)   { g_pRastState->Release();   g_pRastState = nullptr; }
    if (g_pDepthState)  { g_pDepthState->Release();  g_pDepthState = nullptr; }
    if (g_pBlendState)  { g_pBlendState->Release();  g_pBlendState = nullptr; }
    if (g_pVB)          { g_pVB->Release();          g_pVB = nullptr; }
    if (g_pInputLayout) { g_pInputLayout->Release(); g_pInputLayout = nullptr; }
    if (g_pPSHdr)       { g_pPSHdr->Release();       g_pPSHdr = nullptr; }
    if (g_pPSSdr)       { g_pPSSdr->Release();       g_pPSSdr = nullptr; }
    if (g_pVS)          { g_pVS->Release();          g_pVS = nullptr; }
    if (g_pContext)     { g_pContext->Release();     g_pContext = nullptr; }
    if (g_pDevice)      { g_pDevice->Release();      g_pDevice = nullptr; }
    g_pSwapChain = nullptr;
    g_IsHdrScrgb = false;
    g_DxInitialized.store(false);
}

static bool CreateOverlayTextures(int dibScale) {
    ReleaseOverlayTextures();
    auto makeTex = [&](int tw, int th, ID3D11Texture2D** outTex, ID3D11ShaderResourceView** outSRV) -> bool {
        D3D11_TEXTURE2D_DESC td = {};
        td.Width = static_cast<UINT>(tw);
        td.Height = static_cast<UINT>(th);
        td.MipLevels = 1;
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        if (FAILED(g_pDevice->CreateTexture2D(&td, nullptr, outTex))) return false;
        return SUCCEEDED(g_pDevice->CreateShaderResourceView(*outTex, nullptr, outSRV));
    };
    if (!makeTex(kEldritchBtnSize, kEldritchBtnSize, &g_pBtnTex, &g_pBtnSRV) ||
        !makeTex(kPanelW * dibScale, kPanelH * dibScale, &g_pPanelTex, &g_pPanelSRV) ||
        !makeTex(kWatchBarW * dibScale, kWatchMaxH * dibScale, &g_pWatchTex, &g_pWatchSRV)) {
        ReleaseOverlayTextures();
        return false;
    }
    g_TexDibScale = dibScale;
    g_BtnDirty = true;
    g_PanelDirty = true;
    g_WatchBarDirty = true;
    return true;
}

static bool EnsureRTV(IDXGISwapChain* pSwap) {
    if (g_pRTV) return true;
    ID3D11Texture2D* pBB = nullptr;
    if (FAILED(pSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pBB))) || !pBB) {
        return false;
    }
    D3D11_TEXTURE2D_DESC bbDesc = {};
    pBB->GetDesc(&bbDesc);
    const int vpW = static_cast<int>(bbDesc.Width);
    const int vpH = static_cast<int>(bbDesc.Height);
    g_VpW.store(vpW, std::memory_order_relaxed);
    g_VpH.store(vpH, std::memory_order_relaxed);

    const float newScale = ComputeAdaptiveUiScale(vpW, vpH, g_hGameWnd);
    g_UiScale.store(newScale, std::memory_order_relaxed);
    const int wantDibScale = (newScale >= 1.35f) ? 2 : 1;
    if (g_pDevice && (!g_pPanelTex || g_TexDibScale != wantDibScale)) {
        CreateOverlayTextures(wantDibScale);
    }

    g_IsHdrScrgb = (bbDesc.Format == DXGI_FORMAT_R16G16B16A16_FLOAT || bbDesc.Format == DXGI_FORMAT_R16G16B16A16_TYPELESS);
    D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
    rtvDesc.ViewDimension = (bbDesc.SampleDesc.Count > 1) ? D3D11_RTV_DIMENSION_TEXTURE2DMS : D3D11_RTV_DIMENSION_TEXTURE2D;
    bool useExplicitDesc = false;
    switch (bbDesc.Format) {
        case DXGI_FORMAT_R8G8B8A8_TYPELESS:
        case DXGI_FORMAT_R8G8B8A8_UNORM_SRGB:
            rtvDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
            useExplicitDesc = true;
            break;
        case DXGI_FORMAT_B8G8R8A8_TYPELESS:
        case DXGI_FORMAT_B8G8R8A8_UNORM_SRGB:
            rtvDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            useExplicitDesc = true;
            break;
        case DXGI_FORMAT_R10G10B10A2_TYPELESS:
            rtvDesc.Format = DXGI_FORMAT_R10G10B10A2_UNORM;
            useExplicitDesc = true;
            break;
        case DXGI_FORMAT_R16G16B16A16_TYPELESS:
            rtvDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
            useExplicitDesc = true;
            break;
        default:
            break;
    }

    HRESULT hr = g_pDevice->CreateRenderTargetView(pBB, useExplicitDesc ? &rtvDesc : nullptr, &g_pRTV);
    if (FAILED(hr) && useExplicitDesc) {
        hr = g_pDevice->CreateRenderTargetView(pBB, nullptr, &g_pRTV);
    }
    pBB->Release();
    return SUCCEEDED(hr) && g_pRTV != nullptr;
}

static bool InitDx11ForSwapChain(IDXGISwapChain* pSwap) {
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

    g_pDevice->CreateVertexShader(kOverlayVSBytecode, sizeof(kOverlayVSBytecode), nullptr, &g_pVS);
    g_pDevice->CreatePixelShader(kOverlayPSSdrBytecode, sizeof(kOverlayPSSdrBytecode), nullptr, &g_pPSSdr);
    g_pDevice->CreatePixelShader(kOverlayPSHdrBytecode, sizeof(kOverlayPSHdrBytecode), nullptr, &g_pPSHdr);

    D3D11_INPUT_ELEMENT_DESC layout[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
    };
    g_pDevice->CreateInputLayout(layout, 2, kOverlayVSBytecode, sizeof(kOverlayVSBytecode), &g_pInputLayout);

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
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    smp.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
    smp.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    g_pDevice->CreateSamplerState(&smp, &g_pSamplerLin);
    smp.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
    g_pDevice->CreateSamplerState(&smp, &g_pSamplerPt);

    if (!EnsureRTV(pSwap)) return recordFailure("EnsureRTV");

    if (!g_pVS || !g_pPSSdr || !g_pPSHdr || !g_pInputLayout || !g_pVB || !g_pBlendState ||
        !g_pDepthState || !g_pRastState || !g_pSamplerLin || !g_pSamplerPt || !g_pPanelTex) {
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
    Log("[DX11] Overlay initialized (%dx%d, uiScale=%.2fx, dib=%dx, hdr=%d, hwnd=0x%llX).",
        g_VpW.load(std::memory_order_relaxed), g_VpH.load(std::memory_order_relaxed),
        g_UiScale.load(std::memory_order_relaxed), g_TexDibScale, (int)g_IsHdrScrgb,
        (unsigned long long)g_hGameWnd);
    FlushLogs();
    return true;
}

static void DrawQuad(ID3D11ShaderResourceView* srv, int vpW, int vpH, float x, float y, float w, float h, float vMax = 1.0f) {
    if (!srv || !g_pVB || vpW <= 0 || vpH <= 0) return;

    float x0 = (2.0f * x / vpW) - 1.0f;
    float y0 = 1.0f - (2.0f * y / vpH);
    float x1 = (2.0f * (x + w) / vpW) - 1.0f;
    float y1 = 1.0f - (2.0f * (y + h) / vpH);

    D3D11_MAPPED_SUBRESOURCE mapped = {};
    if (FAILED(g_pContext->Map(g_pVB, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
        return;
    }
    auto* v = reinterpret_cast<QuadVertex*>(mapped.pData);
    v[0] = { x0, y0, 0.0f, 0.0f };
    v[1] = { x1, y0, 1.0f, 0.0f };
    v[2] = { x0, y1, 0.0f, vMax };
    v[3] = { x1, y0, 1.0f, 0.0f };
    v[4] = { x1, y1, 1.0f, vMax };
    v[5] = { x0, y1, 0.0f, vMax };
    g_pContext->Unmap(g_pVB, 0);

    g_pContext->PSSetShaderResources(0, 1, &srv);
    g_pContext->Draw(6, 0);
}

static HRESULT STDMETHODCALLTYPE Hook_DXGI_Present(IDXGISwapChain* pSwap, UINT SyncInterval, UINT Flags) {
    auto orig = reinterpret_cast<PresentFn>(g_DetourPresent.trampoline);
    static thread_local bool t_InPresent = false;
    if (t_InPresent || g_StopRequested.load(std::memory_order_relaxed) || (Flags & DXGI_PRESENT_TEST) != 0) {
        return orig(pSwap, SyncInterval, Flags);
    }
    t_InPresent = true;

    {
        std::lock_guard<std::mutex> dxLk(g_DxMutex);

        if (g_DxInitialized.load() && pSwap != g_pSwapChain) {
            ID3D11Texture2D* pProbe = nullptr;
            if (SUCCEEDED(pSwap->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&pProbe))) && pProbe) {
                D3D11_TEXTURE2D_DESC pd = {};
                pProbe->GetDesc(&pd);
                pProbe->Release();
                if (pd.Width >= 320 && pd.Height >= 240) {
                    Log("[DX11] SwapChain changed (0x%llX -> 0x%llX), re-initializing overlay.",
                        (unsigned long long)g_pSwapChain, (unsigned long long)pSwap);
                    ReleaseAllDxResources();
                }
            }
        }
        if (!g_DxInitialized.load()) {
            InitDx11ForSwapChain(pSwap);
        }
        if (g_DxInitialized.load() && pSwap == g_pSwapChain && EnsureRTV(pSwap)) {
            int vpW = g_VpW.load(std::memory_order_relaxed);
            int vpH = g_VpH.load(std::memory_order_relaxed);
            float uiScale = g_UiScale.load(std::memory_order_relaxed);
            bool inMatch = IsInActualMatch();
            bool watchOn = inMatch && IsPureWatchModeActive();
            bool drawBtn = inMatch && !watchOn && g_Config.showFloatingButton.load(std::memory_order_relaxed);
            bool drawPanel = false;
            bool drawWatchBar = false;
            UiRect btn;
            int px = 0, py = 0, watchH = kWatchBarH;

            {
                std::lock_guard<std::mutex> uiLk(g_UiMutex);
                SyncNotices(inMatch, watchOn);
                if (!inMatch) {
                    g_PanelOpen = false;
                    g_WatchListExpanded = false;
                    ClearTransientHoverAndDrag();
                }
                drawPanel = inMatch && g_PanelOpen && !watchOn;
                bool autoHide = watchOn && g_Config.watchBarAutoHide.load(std::memory_order_relaxed);
                drawWatchBar = watchOn && (!autoHide || g_WatchPeekRevealed);

                if (drawBtn) {
                    btn = GetButtonRect();
                    if (g_EyeHighlight.Moving() && g_EyeHighlight.Advance(GetTickCount64())) g_BtnDirty = true;
                    if (g_BtnDirty) {
                        UploadEyeballTexture();
                        g_BtnDirty = false;
                    }
                }
                if (drawWatchBar) {
                    UpdateWatchBarTexture();
                    watchH = g_WatchActiveH;
                }
                if (drawPanel) {
                    ClampPanelPos();
                    px = g_PanelX;
                    py = g_PanelY;

                    RuntimeStatus liveSt = GetRuntimeStatus();
                    if (liveSt != g_CachedStatus) {
                        g_CachedStatus = liveSt;
                        g_PanelDirty = true;
                    }
                    if (g_PanelDirty) {
                        PaintAndUploadPanelTexture();
                        g_PanelDirty = false;
                    }
                }
            }

            if (drawBtn || drawPanel || drawWatchBar) {
                ID3D11RenderTargetView* oldRTVs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
                ID3D11DepthStencilView* oldDSV = nullptr;
                g_pContext->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oldRTVs, &oldDSV);

                ID3D11Predicate* oldPred = nullptr;
                BOOL oldPredVal = FALSE;
                g_pContext->GetPredication(&oldPred, &oldPredVal);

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

                g_pContext->SetPredication(nullptr, FALSE);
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
                g_pContext->PSSetShader(g_IsHdrScrgb ? g_pPSHdr : g_pPSSdr, nullptr, 0);
                g_pContext->GSSetShader(nullptr, nullptr, 0);
                g_pContext->HSSetShader(nullptr, nullptr, 0);
                g_pContext->DSSetShader(nullptr, nullptr, 0);

                const bool exact1to1 = (std::fabs(uiScale - static_cast<float>(g_TexDibScale)) < 0.02f);
                ID3D11SamplerState* smp = exact1to1 ? g_pSamplerPt : g_pSamplerLin;
                g_pContext->PSSetSamplers(0, 1, &smp);

                if (drawWatchBar) {
                    float wPx = kWatchBarW * uiScale;
                    float hPx = watchH * uiScale;
                    float xPx = std::floor((vpW - wPx) * 0.5f);
                    float yPx = std::floor(kWatchTopY * uiScale);
                    DrawQuad(g_pWatchSRV, vpW, vpH, xPx, yPx, wPx, hPx,
                             static_cast<float>(watchH) / static_cast<float>(kWatchMaxH));
                }
                if (drawBtn) {
                    g_pContext->PSSetSamplers(0, 1, &g_pSamplerLin);
                    DrawQuad(g_pBtnSRV, vpW, vpH, static_cast<float>(btn.x), static_cast<float>(btn.y),
                             static_cast<float>(btn.w), static_cast<float>(btn.h));
                    g_pContext->PSSetSamplers(0, 1, &smp);
                }
                if (drawPanel) {
                    DrawQuad(g_pPanelSRV, vpW, vpH, std::floor(px * uiScale), std::floor(py * uiScale),
                             std::floor(kPanelW * uiScale), std::floor(kPanelH * uiScale));
                }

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
                g_pContext->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, oldRTVs, oldDSV);
                g_pContext->SetPredication(oldPred, oldPredVal);

                if (oldPred)    oldPred->Release();
                if (oldSRV)     oldSRV->Release();
                if (oldSampler) oldSampler->Release();
                if (oldVS)      oldVS->Release();
                if (oldPS)      oldPS->Release();
                if (oldGS)      oldGS->Release();
                if (oldHS)      oldHS->Release();
                if (oldDS)      oldDS->Release();
                if (oldVB)      oldVB->Release();
                if (oldLayout)  oldLayout->Release();
                if (oldRast)    oldRast->Release();
                if (oldDepth)   oldDepth->Release();
                if (oldBlend)   oldBlend->Release();
                if (oldDSV)     oldDSV->Release();
                for (auto* rtv : oldRTVs) { if (rtv) rtv->Release(); }
            }
        }
    }

    HRESULT hr = orig(pSwap, SyncInterval, Flags);

    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) {
        std::lock_guard<std::mutex> dxLk(g_DxMutex);
        if (pSwap == g_pSwapChain) {
            Log("[DX11] Device lost (hr=0x%08X), releasing overlay resources for auto-recovery.", (unsigned)hr);
            ReleaseAllDxResources();
        }
    }
    t_InPresent = false;
    return hr;
}

static HRESULT STDMETHODCALLTYPE Hook_DXGI_ResizeBuffers(IDXGISwapChain* pSwap, UINT BufferCount, UINT Width, UINT Height,
                                                         DXGI_FORMAT NewFormat, UINT SwapChainFlags) {
    auto orig = reinterpret_cast<ResizeBuffersFn>(g_DetourResizeBuffers.trampoline);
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
    if (!hD3D11) {
        if (GetModuleHandleW(L"d3d9.dll") || GetModuleHandleW(L"opengl32.dll")) {
            Log("[DX11] WARNING: HOI4 is running in DX9/OpenGL mode (d3d11.dll not loaded); DX11 overlay disabled. Switch HOI4 renderer to DirectX 11 in launcher.");
            return false;
        }
        return false;
    }

    auto pCreate = reinterpret_cast<D3D11CreateDeviceAndSwapChainFn>(
        GetProcAddress(hD3D11, "D3D11CreateDeviceAndSwapChain"));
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
            HookEngine::ScopedCrossPluginHookLock crossLock(5000);
            perf_hook::PatchTransaction tx(true);
            bool h1 = HookEngine::InstallDetourAuto(g_DetourPresent, vtbl[8], &Hook_DXGI_Present, "DXGI::Present");
            bool h2 = HookEngine::InstallDetourAuto(g_DetourResizeBuffers, vtbl[13], &Hook_DXGI_ResizeBuffers, "DXGI::ResizeBuffers");
            ok = h1 && h2;
            if (ok) {
                tx.Commit();
            } else {
                tx.Rollback();
                g_DetourPresent.installed = false;
                g_DetourResizeBuffers.installed = false;
            }
            Log("[DX11] DXGI hooks %s: Present=%d(%s%s%s) ResizeBuffers=%d(%s%s%s)",
                ok ? "installed" : "ROLLED BACK",
                (int)h1, g_DetourPresent.ModeTag(), g_DetourPresent.foreignOwner[0] ? ":" : "", g_DetourPresent.foreignOwner,
                (int)h2, g_DetourResizeBuffers.ModeTag(), g_DetourResizeBuffers.foreignOwner[0] ? ":" : "", g_DetourResizeBuffers.foreignOwner);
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
        if (i >= 40 && (GetModuleHandleW(L"d3d9.dll") || GetModuleHandleW(L"opengl32.dll"))) break;
        Sleep(50);
    }
    if (g_StopRequested.load()) return;

    InstallDxgiHooks(hMod);

}

void StopOverlayUiThread() {
    g_StopRequested.store(true, std::memory_order_release);
    if (g_hGetMsgHook) {
        UnhookWindowsHookEx(g_hGetMsgHook);
        g_hGetMsgHook = nullptr;
    }
}

}
