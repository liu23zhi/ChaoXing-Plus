#ifndef CX_ACCOUNT_WINDOW_H
#define CX_ACCOUNT_WINDOW_H
#include "home.h"

/* Save the address with an optional process-local token, or forget the token.
   A blank token preserves the old one only for the same service. */
BOOL cx_account_window(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere);

/* The window passes only the saved home page to the opener on explicit request. */
BOOL cx_ordinary_open_website(HWND owner, const WCHAR *homePage);
typedef BOOL (*CX_ACCOUNT_SITE_OPENER)(HWND owner, const WCHAR *homePage);
BOOL cx_account_window_with_opener(HWND parent, CX_HOME_CONFIG *config, BOOL signedHere, CX_ACCOUNT_SITE_OPENER openSite);
#endif
