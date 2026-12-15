#ifndef CX_ORDINARY_UI_H
#define CX_ORDINARY_UI_H

#include <windows.h>

/* Native controls keep their normal names, focus, default action, keyboard
   navigation and accessibility. Only the presentation of push buttons changes. */
#define CX_UI_TEXT      RGB(38, 49, 58)
#define CX_UI_MUTED     RGB(85, 105, 116)
#define CX_UI_ACCENT    RGB(171, 61, 119)
#define CX_UI_ERROR     RGB(175, 34, 50)
#define CX_UI_LINE      RGB(212, 224, 229)
#define CX_UI_SOFT      RGB(247, 250, 251)
#define CX_UI_TINT      RGB(255, 242, 248)
#define CX_UI_SUCCESS   RGB(20, 113, 93)

enum { CX_UI_PRIMARY = 1, CX_UI_SECONDARY, CX_UI_DANGER, CX_UI_QUIET, CX_UI_SELECTED };

static BOOL cx_ui_contrast(void) {
    HIGHCONTRASTW contrast = { sizeof(contrast), 0, NULL };
    return SystemParametersInfoW(SPI_GETHIGHCONTRAST, sizeof(contrast), &contrast, 0)
        && (contrast.dwFlags & HCF_HIGHCONTRASTON);
}

static HFONT cx_ui_font(UINT dpi, int pixels, BOOL bold) {
    return CreateFontW(-MulDiv(pixels, (int)dpi, 96), 0, 0, 0, bold ? FW_BOLD : FW_NORMAL,
        FALSE, FALSE, FALSE, DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
        CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Microsoft YaHei UI");
}

static HBRUSH cx_ui_window_text(HDC dc, COLORREF color, int backgroundMode) {
    SetTextColor(dc, cx_ui_contrast() ? GetSysColor(COLOR_WINDOWTEXT) : color);
    SetBkColor(dc, GetSysColor(COLOR_WINDOW));
    SetBkMode(dc, backgroundMode);
    return GetSysColorBrush(COLOR_WINDOW);
}

static HBRUSH cx_ui_static(HDC dc, COLORREF color) {
    return cx_ui_window_text(dc, color, TRANSPARENT);
}

static void cx_ui_fill(HDC dc, const RECT *bounds, COLORREF color) {
    COLORREF old = SetDCBrushColor(dc, color);
    FillRect(dc, bounds, (HBRUSH)GetStockObject(DC_BRUSH));
    SetDCBrushColor(dc, old);
}

static void cx_ui_round(HDC dc, const RECT *bounds, COLORREF background, COLORREF border, int radius) {
    HGDIOBJ pen = SelectObject(dc, GetStockObject(DC_PEN));
    HGDIOBJ brush = SelectObject(dc, GetStockObject(DC_BRUSH));
    COLORREF oldPen = SetDCPenColor(dc, border), oldBrush = SetDCBrushColor(dc, background);
    RoundRect(dc, bounds->left, bounds->top, bounds->right, bounds->bottom, radius * 2, radius * 2);
    SetDCPenColor(dc, oldPen); SetDCBrushColor(dc, oldBrush);
    SelectObject(dc, pen); SelectObject(dc, brush);
}

#define CX_UI_ORIGINAL L"CXPlus.Ordinary.ButtonProc"
#define CX_UI_ROLE L"CXPlus.Ordinary.ButtonRole"
#define CX_UI_HOVER L"CXPlus.Ordinary.ButtonHover"

static void cx_ui_paint_button(HWND hwnd, HDC dc) {
    WCHAR caption[128];
    RECT rect;
    int saved = SaveDC(dc), radius;
    int role = (int)(INT_PTR)GetPropW(hwnd, CX_UI_ROLE);
    BOOL hot = GetPropW(hwnd, CX_UI_HOVER) != NULL;
    BOOL down = (SendMessageW(hwnd, BM_GETSTATE, 0, 0) & BST_PUSHED) != 0;
    COLORREF text = CX_UI_TEXT, fill = GetSysColor(COLOR_WINDOW), border = CX_UI_LINE;
    HFONT font = (HFONT)SendMessageW(hwnd, WM_GETFONT, 0, 0);
    GetClientRect(hwnd, &rect);
    radius = max(3, rect.bottom / 6);
    if (!IsWindowEnabled(hwnd)) {
        text = RGB(119, 132, 142); fill = RGB(243, 246, 247); border = fill;
    } else if (role == CX_UI_PRIMARY) {
        text = RGB(255, 255, 255);
        fill = down ? RGB(132, 42, 86) : hot ? RGB(150, 51, 102) : CX_UI_ACCENT;
        border = fill;
    } else if (role == CX_UI_SELECTED) {
        text = CX_UI_ACCENT; border = RGB(218, 158, 188); fill = CX_UI_TINT;
    } else {
        if (role == CX_UI_DANGER) text = CX_UI_ERROR;
        if (role == CX_UI_QUIET) text = CX_UI_MUTED;
        if (hot || down) {
            fill = down ? RGB(250, 226, 239) : CX_UI_TINT;
            if (role != CX_UI_DANGER) text = CX_UI_ACCENT;
            border = RGB(217, 152, 188);
        }
        if (role == CX_UI_QUIET) border = fill;
    }
    FillRect(dc, &rect, GetSysColorBrush(COLOR_WINDOW));
    cx_ui_round(dc, &rect, fill, border, radius);
    if (font) SelectObject(dc, font);
    SetTextColor(dc, text);
    SetBkMode(dc, TRANSPARENT);
    GetWindowTextW(hwnd, caption, ARRAYSIZE(caption));
    DrawTextW(dc, caption, -1, &rect, DT_CENTER | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
    if (GetFocus() == hwnd && !(SendMessageW(hwnd, WM_QUERYUISTATE, 0, 0) & UISF_HIDEFOCUS)) {
        InflateRect(&rect, -max(2, radius / 2), -max(2, radius / 2));
        DrawFocusRect(dc, &rect);
    }
    if (saved) RestoreDC(dc, saved);
}

static LRESULT CALLBACK cx_ui_button_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC original = (WNDPROC)GetPropW(hwnd, CX_UI_ORIGINAL);
    LRESULT result;
    if (!original) return DefWindowProcW(hwnd, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        RemovePropW(hwnd, CX_UI_ORIGINAL);
        RemovePropW(hwnd, CX_UI_ROLE);
        RemovePropW(hwnd, CX_UI_HOVER);
        return CallWindowProcW(original, hwnd, msg, wp, lp);
    }
    if ((msg == WM_PAINT || msg == WM_PRINTCLIENT || msg == WM_ERASEBKGND) && !cx_ui_contrast()) {
        PAINTSTRUCT paint;
        HDC dc;
        if (msg == WM_ERASEBKGND) return 1;
        dc = wp ? (HDC)wp : BeginPaint(hwnd, &paint);
        if (dc) cx_ui_paint_button(hwnd, dc);
        if (!wp) EndPaint(hwnd, &paint);
        return 0;
    }
    if (msg == WM_MOUSEMOVE && !GetPropW(hwnd, CX_UI_HOVER)) {
        TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE, hwnd, 0 };
        if (TrackMouseEvent(&track)) {
            SetPropW(hwnd, CX_UI_HOVER, (HANDLE)(INT_PTR)1);
            InvalidateRect(hwnd, NULL, FALSE);
        }
    }
    if (msg == WM_MOUSELEAVE || (msg == WM_ENABLE && !wp)) RemovePropW(hwnd, CX_UI_HOVER);
    result = CallWindowProcW(original, hwnd, msg, wp, lp);
    switch (msg) {
    case WM_MOUSELEAVE: case WM_ENABLE: case WM_SETTEXT: case WM_SETFONT:
    case WM_SETFOCUS: case WM_KILLFOCUS: case WM_UPDATEUISTATE: case WM_SYSCOLORCHANGE:
    case BM_SETSTYLE: case BM_SETSTATE:
        InvalidateRect(hwnd, NULL, FALSE);
    }
    return result;
}

static void cx_ui_button(HWND button, int role) {
    if (!button || (int)(INT_PTR)GetPropW(button, CX_UI_ROLE) == role) return;
    if (!GetPropW(button, CX_UI_ORIGINAL)) {
        WNDPROC original = (WNDPROC)GetWindowLongPtrW(button, GWLP_WNDPROC);
        if (!original || !SetPropW(button, CX_UI_ORIGINAL, (HANDLE)original)) return;
        if (!SetWindowLongPtrW(button, GWLP_WNDPROC, (LONG_PTR)cx_ui_button_proc)) {
            RemovePropW(button, CX_UI_ORIGINAL);
            return;
        }
    }
    SetPropW(button, CX_UI_ROLE, (HANDLE)(INT_PTR)role);
    InvalidateRect(button, NULL, FALSE);
}

#endif
