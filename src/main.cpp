#include "ui.h"

#include <dwmapi.h>
#include <windows.h>
#include <windowsx.h>

namespace {

constexpr wchar_t CLASS_NAME[] = L"QuiddreFlashWindow";
constexpr int TIMER_ID = 1;
constexpr UINT TIMER_MS = 1500;
constexpr int ICON_ID = 101;

bool g_tracking = false;

void UseDarkTitleBar(HWND hwnd) {
    BOOL dark = TRUE;
    // 20 = DWMWA_USE_IMMERSIVE_DARK_MODE (Win10 1809+)
    DwmSetWindowAttribute(hwnd, 20, &dark, sizeof(dark));
}

void EnablePerMonitorDpi() {
    using Fn = BOOL(WINAPI*)(DPI_AWARENESS_CONTEXT);
    HMODULE user32 = GetModuleHandleW(L"user32.dll");
    if (!user32) return;
    Fn setCtx = (Fn)GetProcAddress(user32, "SetProcessDpiAwarenessContext");
    if (setCtx) setCtx(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
    case WM_CREATE: {
        UseDarkTitleBar(hwnd);
        if (!ui::Create(hwnd)) return -1;
        SetTimer(hwnd, TIMER_ID, TIMER_MS, nullptr);
        ui::Refresh(hwnd, true);
        return 0;
    }

    case WM_ERASEBKGND:
        return TRUE;

    case WM_PAINT: {
        PAINTSTRUCT ps{};
        BeginPaint(hwnd, &ps);
        ui::Paint(hwnd);
        EndPaint(hwnd, &ps);
        return 0;
    }

    case WM_SIZE:
        ui::Resize();
        ui::RebuildTarget(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;

    case WM_DPICHANGED: {
        RECT* suggested = (RECT*)lParam;
        SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                     suggested->right - suggested->left, suggested->bottom - suggested->top,
                     SWP_NOZORDER | SWP_NOACTIVATE);
        ui::Resize();
        ui::RebuildTarget(hwnd);
        InvalidateRect(hwnd, nullptr, FALSE);
        return 0;
    }

    case WM_TIMER:
        if (wParam == TIMER_ID) ui::Refresh(hwnd, false);
        return 0;

    case WM_MOUSEMOVE: {
        if (!g_tracking) {
            TRACKMOUSEEVENT tme{};
            tme.cbSize = sizeof(tme);
            tme.dwFlags = TME_LEAVE;
            tme.hwndTrack = hwnd;
            TrackMouseEvent(&tme);
            g_tracking = true;
        }
        ui::MouseMove(hwnd, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;
    }

    case WM_MOUSELEAVE:
        g_tracking = false;
        ui::MouseLeave(hwnd);
        return 0;

    case WM_LBUTTONDOWN:
        ui::LeftDown(hwnd, GET_X_LPARAM(lParam), GET_Y_LPARAM(lParam));
        return 0;

    case WM_MOUSEWHEEL:
        ui::Wheel(hwnd, GET_WHEEL_DELTA_WPARAM(wParam));
        return 0;

    case WM_DESTROY:
        KillTimer(hwnd, TIMER_ID);
        ui::Destroy();
        PostQuitMessage(0);
        return 0;

    default:
        return DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}

}  // namespace

int APIENTRY wWinMain(HINSTANCE instance, HINSTANCE, LPWSTR, int show) {
    EnablePerMonitorDpi();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = instance;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(0x0F, 0x0C, 0x1B));
    wc.lpszClassName = CLASS_NAME;
    wc.hIcon = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(ICON_ID), IMAGE_ICON,
                                 0, 0, LR_DEFAULTSIZE);
    wc.hIconSm = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(ICON_ID), IMAGE_ICON,
                                   16, 16, 0);

    if (!RegisterClassExW(&wc)) return 1;

    DWORD style = WS_OVERLAPPEDWINDOW;
    RECT rc{0, 0, 1180, 820};
    UINT dpi = GetDpiForSystem();
    AdjustWindowRectExForDpi(&rc, style, FALSE, 0, dpi);

    HWND hwnd = CreateWindowExW(0, CLASS_NAME, L"Quiddre Flash", style,
                                CW_USEDEFAULT, CW_USEDEFAULT,
                                rc.right - rc.left, rc.bottom - rc.top,
                                nullptr, nullptr, instance, nullptr);
    if (!hwnd) return 1;

    ShowWindow(hwnd, show);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return 0;
}
