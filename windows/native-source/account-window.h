#ifndef CX_ACCOUNT_WINDOW_H
#define CX_ACCOUNT_WINDOW_H
#include "home.h"

/* Save the address with an optional process-local token, or forget the token.
   A blank token preserves the old one only for the same service. */
BOOL cx_account_window(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere);

/* The window passes only the saved home page to the opener on explicit request. */
BOOL cx_ordinary_open_website(HWND owner, const WCHAR *homePage);
/* Include a stable system error only. No account, URL or handler details. */
static __inline void cx_website_failure(WCHAR text[128], DWORD code) {
    if (code == ERROR_NO_ASSOCIATION || code == (DWORD)HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION))
        lstrcpyW(text, L"无法打开网站，请在 Windows 中设置默认浏览器。");
    else if (code == ERROR_CANCELLED || code == (DWORD)HRESULT_FROM_WIN32(ERROR_CANCELLED))
        lstrcpyW(text, L"已取消打开网站。");
    else if (code == ERROR_ACCESS_DENIED || code == (DWORD)E_ACCESSDENIED)
        lstrcpyW(text, L"Windows 拒绝打开网站，请检查系统权限。");
    else if (code & 0x80000000UL)
        wsprintfW(text, L"无法通过 Windows 桌面打开网站（0x%08lX）。", code);
    else
        wsprintfW(text, L"无法打开网站，请检查默认浏览器设置（Windows 错误 %lu）。", code ? code : ERROR_GEN_FAILURE);
}
typedef BOOL (*CX_ACCOUNT_SITE_OPENER)(HWND owner, const WCHAR *homePage);
BOOL cx_account_window_with_opener(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere, CX_ACCOUNT_SITE_OPENER openSite);
#endif
