#ifndef CX_ORDINARY_EDIT_H
#define CX_ORDINARY_EDIT_H

#include "ordinary-ui.h"

/* Keep the system EDIT responsible for text, password masking, clipboard,
   IME, selection and accessibility. Only its non-client frame is painted. */
#define CX_EDIT_ORIGINAL L"CXPlus.Ordinary.EditProc"
#define CX_EDIT_DPI      L"CXPlus.Ordinary.EditDpi"
#define CX_EDIT_INVALID  L"CXPlus.Ordinary.EditError"

static void cx_ui_edit_layout(HWND edit, int dpi) {
    int margin = MulDiv(8, dpi, 96);
    SendMessageW(edit, EM_SETMARGINS, EC_LEFTMARGIN | EC_RIGHTMARGIN, MAKELPARAM(margin, margin));
    SetWindowPos(edit, NULL, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
}

static BOOL cx_ui_edit_inset(HWND edit, RECT *area, int dpi) {
    TEXTMETRICW metrics;
    HDC dc = GetDC(edit);
    HFONT font = (HFONT)SendMessageW(edit, WM_GETFONT, 0, 0);
    HGDIOBJ old;
    int y, edge = max(1, MulDiv(2, dpi, 96));
    if (!dc) return FALSE;
    old = font ? SelectObject(dc, font) : NULL;
    y = GetTextMetricsW(dc, &metrics) ? (area->bottom - area->top - metrics.tmHeight) / 2 : 0;
    if (old) SelectObject(dc, old);
    ReleaseDC(edit, dc);
    if (y < 1 || area->right - area->left <= edge * 2) return FALSE;
    InflateRect(area, -edge, -y);
    return TRUE;
}

static BOOL cx_ui_edit_paint(HWND edit, int dpi) {
    RECT bounds, client;
    HDC dc;
    int saved;
    BOOL enabled = IsWindowEnabled(edit);
    BOOL invalid = enabled && GetPropW(edit, CX_EDIT_INVALID);
    BOOL focus = GetFocus() == edit && enabled;
    COLORREF fill = GetSysColor(enabled ? COLOR_WINDOW : COLOR_BTNFACE);
    COLORREF border = invalid ? CX_UI_ERROR : focus ? CX_UI_ACCENT : CX_UI_LINE;
    if (!GetWindowRect(edit, &bounds) || !GetClientRect(edit, &client)) return FALSE;
    MapWindowPoints(edit, NULL, (POINT *)&client, 2);
    OffsetRect(&client, -bounds.left, -bounds.top);
    OffsetRect(&bounds, -bounds.left, -bounds.top);
    dc = GetWindowDC(edit);
    if (!dc) return FALSE;
    saved = SaveDC(dc);
    ExcludeClipRect(dc, client.left, client.top, client.right, client.bottom);
    FillRect(dc, &bounds, GetSysColorBrush(COLOR_WINDOW));
    cx_ui_round(dc, &bounds, fill, border, max(2, MulDiv(6, dpi, 96)));
    if (saved) RestoreDC(dc, saved);
    ReleaseDC(edit, dc);
    return TRUE;
}

static LRESULT CALLBACK cx_ui_edit_proc(HWND edit, UINT msg, WPARAM wp, LPARAM lp) {
    WNDPROC original = (WNDPROC)GetPropW(edit, CX_EDIT_ORIGINAL);
    int dpi = (int)(INT_PTR)GetPropW(edit, CX_EDIT_DPI);
    LRESULT result;
    if (!original) return DefWindowProcW(edit, msg, wp, lp);
    if (msg == WM_NCDESTROY) {
        RemovePropW(edit, CX_EDIT_INVALID);
        RemovePropW(edit, CX_EDIT_DPI);
        RemovePropW(edit, CX_EDIT_ORIGINAL);
        return CallWindowProcW(original, edit, msg, wp, lp);
    }
    if (msg == WM_NCCALCSIZE && !cx_ui_contrast()) {
        RECT *area = wp ? &((NCCALCSIZE_PARAMS *)lp)->rgrc[0] : (RECT *)lp;
        if (cx_ui_edit_inset(edit, area, dpi)) return 0;
    }
    if (msg == WM_NCPAINT && !cx_ui_contrast() && cx_ui_edit_paint(edit, dpi)) return 0;
    if (msg == WM_NCHITTEST && !cx_ui_contrast()) return HTCLIENT;
    if (msg == WM_CHAR && wp == 1) { /* Ctrl+A */
        SendMessageW(edit, EM_SETSEL, 0, -1);
        return 0;
    }
    result = CallWindowProcW(original, edit, msg, wp, lp);
    if (msg == WM_SETFONT || msg == WM_SETTINGCHANGE) cx_ui_edit_layout(edit, dpi);
    if (msg == WM_SETFOCUS || msg == WM_KILLFOCUS || msg == WM_ENABLE || msg == WM_SYSCOLORCHANGE)
        RedrawWindow(edit, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
    return result;
}

static void cx_ui_edit(HWND edit, UINT dpi) {
    WNDPROC original;
    if (!edit || !dpi || (GetWindowLongPtrW(edit, GWL_STYLE) & ES_MULTILINE)) return;
    if (!SetPropW(edit, CX_EDIT_DPI, (HANDLE)(INT_PTR)dpi)) return;
    if (!GetPropW(edit, CX_EDIT_ORIGINAL)) {
        original = (WNDPROC)GetWindowLongPtrW(edit, GWLP_WNDPROC);
        if (!original || !SetPropW(edit, CX_EDIT_ORIGINAL, (HANDLE)original)
            || !SetWindowLongPtrW(edit, GWLP_WNDPROC, (LONG_PTR)cx_ui_edit_proc)) {
            RemovePropW(edit, CX_EDIT_DPI);
            RemovePropW(edit, CX_EDIT_ORIGINAL);
            return;
        }
    }
    cx_ui_edit_layout(edit, (int)dpi);
}

static void cx_ui_edit_error(HWND edit, BOOL invalid) {
    if (!edit || !GetPropW(edit, CX_EDIT_ORIGINAL)
        || (GetPropW(edit, CX_EDIT_INVALID) != NULL) == invalid) return;
    if (invalid) SetPropW(edit, CX_EDIT_INVALID, (HANDLE)(INT_PTR)1);
    else RemovePropW(edit, CX_EDIT_INVALID);
    RedrawWindow(edit, NULL, NULL, RDW_INVALIDATE | RDW_FRAME);
}

#endif
