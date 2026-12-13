#pragma once

#include "xr_3da/resource.h"

#ifdef XR_PLATFORM_WINDOWS
#   include <SDL_syswm.h>
#endif

inline SDL_Surface* XRSDL_SurfaceVerticalFlip(SDL_Surface*& source)
{
    ZoneScoped;
    const size_t pitch = source->pitch;
    const size_t height = source->h;

    // Flip the surface in-place without allocation
    u8* pixels = static_cast<u8*>(source->pixels);
    for (size_t row = 0; row < height / 2; ++row)
    {
        u8* top_row = pixels + row * pitch;
        u8* bottom_row = pixels + (height - row - 1) * pitch;

        // Swap the rows without temporary allocation
        for (size_t col = 0; col < pitch; ++col)
        {
            std::swap(top_row[col], bottom_row[col]);
        }
    }

    return source;
}

#ifdef XR_PLATFORM_WINDOWS
inline HANDLE ExtractImage(int idx, UINT type)
{
    ZoneScoped;
    return LoadImage(GetModuleHandle(nullptr), MAKEINTRESOURCE(idx),
        type, 0, 0, LR_CREATEDIBSECTION);
}

inline SDL_Surface* CreateSurfaceFromBitmap(HBITMAP bitmapHandle)
{
    ZoneScoped;
    BITMAP bitmap;
    const int bitmapSize = GetObject(bitmapHandle, sizeof(BITMAP), &bitmap);

    if (0 == bitmapSize)
    {
        DeleteObject(bitmapHandle);
        return nullptr;
    }

    constexpr Uint32 alpha = 0xFF000000;
    constexpr Uint32 red = 0x00FF0000;
    constexpr Uint32 green = 0x0000FF00;
    constexpr Uint32 blue = 0x000000FF;

    SDL_Surface* surface = SDL_CreateRGBSurfaceFrom(
        bitmap.bmBits, bitmap.bmWidth, bitmap.bmHeight,
        bitmap.bmBitsPixel, bitmap.bmWidthBytes,
        red, green, blue, alpha);

    if (!surface)
        return nullptr;

    if (!surface->pixels)
    {
        SDL_FreeSurface(surface);
        return nullptr;
    }

    return XRSDL_SurfaceVerticalFlip(surface);
}

inline SDL_Surface* ExtractBitmap(int idx)
{
    const HBITMAP bitmap = (HBITMAP)ExtractImage(idx, IMAGE_BITMAP);

    return CreateSurfaceFromBitmap(bitmap);
}

inline SDL_Surface* ExtractSplashScreen()
{
    ZoneScoped;
    return ExtractBitmap(IDB_SPLASH);
}

inline void ExtractAndSetWindowIcon(SDL_Window* wnd, int iconIdx)
{
    ZoneScoped;

    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    R_ASSERT2(SDL_GetWindowWMInfo(wnd, &info), SDL_GetError());

    const HWND hwnd = info.info.win.window;
    // Load native-size frames instead of stretching one small icon on the taskbar.
    // Resolve the DPI helpers dynamically to retain support for older Windows.
    using DpiForWindow = UINT(WINAPI*)(HWND);
    using MetricsForDpi = int(WINAPI*)(int, UINT);
    using SystemMetrics = int(WINAPI*)(int);
    const HMODULE user32 = GetModuleHandleW(L"user32.dll");
    const auto dpiForWindow = reinterpret_cast<DpiForWindow>(GetProcAddress(user32, "GetDpiForWindow"));
    const auto metricsForDpi = reinterpret_cast<MetricsForDpi>(GetProcAddress(user32, "GetSystemMetricsForDpi"));
    const auto systemMetrics = reinterpret_cast<SystemMetrics>(GetProcAddress(user32, "GetSystemMetrics"));
    const UINT dpi = dpiForWindow ? dpiForWindow(hwnd) : 0;
    // xrCore excludes NOSYSMETRICS declarations; these are the stable WinUser metric IDs.
    constexpr int iconWidth = 11, iconHeight = 12, smallIconWidth = 49, smallIconHeight = 50;
    const auto metric = [=](int index, int fallback)
    {
        const int value = dpi && metricsForDpi ? metricsForDpi(index, dpi) :
            systemMetrics ? systemMetrics(index) : fallback;
        return value > 0 ? value : fallback;
    };
    // Shared resource icons stay valid for the complete window lifetime.
    // NB: names must not be "small"/"big" - the Windows SDK defines 'small' as a macro (rpcndr.h).
    const HICON smallIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(iconIdx),
        IMAGE_ICON, metric(smallIconWidth, 16), metric(smallIconHeight, 16), LR_DEFAULTCOLOR | LR_SHARED));
    const HICON bigIcon = static_cast<HICON>(LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(iconIdx),
        IMAGE_ICON, metric(iconWidth, 32), metric(iconHeight, 32), LR_DEFAULTCOLOR | LR_SHARED));
    if (smallIcon || bigIcon)
    {
        SendMessage(hwnd, WM_SETICON, ICON_SMALL, reinterpret_cast<LPARAM>(smallIcon ? smallIcon : bigIcon));
        SendMessage(hwnd, WM_SETICON, ICON_BIG, reinterpret_cast<LPARAM>(bigIcon ? bigIcon : smallIcon));
    }
}
#else
inline SDL_Surface* ExtractSplashScreen()
{
    ZoneScoped;

    // You need to place logo.bmp beside fsgame.ltx
    return SDL_LoadBMP("logo.bmp");
}

inline void ExtractAndSetWindowIcon(SDL_Window* wnd, int iconIdx)
{
    ZoneScoped;
    SDL_Surface* surface = nullptr;
    switch (iconIdx)
    {
    case IDI_ICON_COP:
        surface = SDL_LoadBMP("icon_cop.bmp");
        break;
    case IDI_ICON_CS:
        surface = SDL_LoadBMP("icon_cs.bmp");
        break;
    case IDI_ICON_SOC:
        surface = SDL_LoadBMP("icon_soc.bmp");
        break;
    }
    if (surface)
        SDL_SetWindowIcon(wnd, surface);
}
#endif // XR_PLATFORM_WINDOWS
