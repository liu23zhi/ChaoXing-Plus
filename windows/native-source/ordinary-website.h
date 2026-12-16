#ifndef CX_ORDINARY_WEBSITE_H
#define CX_ORDINARY_WEBSITE_H

#include "ordinary-source.h"
#include <objbase.h>
#include <oleauto.h>
#include <shellapi.h>
/* IShellDispatch2::ShellExecute is a COM method, not the A/W macro. */
#ifdef ShellExecute
#undef ShellExecute
#endif
#include <exdisp.h>
#include <shlobj.h>
#include <shldisp.h>
#include <shlguid.h>

static BOOL cx_home_url_valid(const WCHAR *homePage) {
    WCHAR canonical[CX_HOME_ADAPTER_URL_CAP];
    if (cx_ordinary_home_page(homePage, canonical, ARRAYSIZE(canonical))
        && CompareStringOrdinal(homePage, -1, canonical, -1, FALSE) == CSTR_EQUAL) return TRUE;
    SetLastError(ERROR_INVALID_NAME);
    return FALSE;
}

/* Only a known non-elevated caller may delegate directly to the URL handler.
   Elevated callers and unknown tokens must use the existing desktop below. */
static BOOL cx_user_shell_context(void) {
    HANDLE token;
    TOKEN_ELEVATION elevation;
    DWORD size;
    BOOL ordinary;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return FALSE;
    ordinary = GetTokenInformation(token, TokenElevation, &elevation, sizeof(elevation), &size)
        && size == sizeof(elevation) && !elevation.TokenIsElevated;
    CloseHandle(token);
    return ordinary;
}

typedef BOOL (WINAPI *CX_URL_ACTION)(SHELLEXECUTEINFOW *);
static BOOL cx_user_open_home(HWND owner, const WCHAR *homePage, CX_URL_ACTION execute) {
    SHELLEXECUTEINFOW action = {0};
    if (!execute || !cx_home_url_valid(homePage)) return FALSE;
    action.cbSize = sizeof(action);
    action.hwnd = owner;
    action.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    action.lpFile = homePage;
    action.nShow = SW_SHOWNORMAL;
    return execute(&action);
}

/* Obtain Application from the existing desktop folder view. Activating a
   fresh Shell.Application in this process can inherit the host's elevation. */
static IShellDispatch2 *cx_desktop_shell(void) {
    IShellWindows *windows = NULL;
    IDispatch *desktop = NULL, *background = NULL, *application = NULL;
    IServiceProvider *services = NULL;
    IShellBrowser *browser = NULL;
    IShellView *view = NULL;
    IShellFolderViewDual *folder = NULL;
    IShellDispatch2 *shell = NULL;
    VARIANT location = {0}, root = {0};
    HRESULT result;
    LONG window = 0;

    result = CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER,
        &IID_IShellWindows, (void **)&windows);
    if (FAILED(result) || !windows) goto done;
    V_VT(&location) = VT_I4;
    V_I4(&location) = CSIDL_DESKTOP;
    result = windows->lpVtbl->FindWindowSW(windows, &location, &root, SWC_DESKTOP,
        &window, SWFO_NEEDDISPATCH, &desktop);
    if (result != S_OK || !desktop) goto done;
    result = desktop->lpVtbl->QueryInterface(desktop, &IID_IServiceProvider, (void **)&services);
    if (FAILED(result) || !services) goto done;
    result = services->lpVtbl->QueryService(services, &SID_STopLevelBrowser, &IID_IShellBrowser, (void **)&browser);
    if (FAILED(result) || !browser) goto done;
    result = browser->lpVtbl->QueryActiveShellView(browser, &view);
    if (FAILED(result) || !view) goto done;
    result = view->lpVtbl->GetItemObject(view, SVGIO_BACKGROUND, &IID_IDispatch, (void **)&background);
    if (FAILED(result) || !background) goto done;
    result = background->lpVtbl->QueryInterface(background, &IID_IShellFolderViewDual, (void **)&folder);
    if (FAILED(result) || !folder) goto done;
    result = folder->lpVtbl->get_Application(folder, &application);
    if (FAILED(result) || !application) goto done;
    result = application->lpVtbl->QueryInterface(application, &IID_IShellDispatch2, (void **)&shell);
    if (FAILED(result)) shell = NULL;
done:
    if (application) application->lpVtbl->Release(application);
    if (folder) folder->lpVtbl->Release(folder);
    if (background) background->lpVtbl->Release(background);
    if (view) view->lpVtbl->Release(view);
    if (browser) browser->lpVtbl->Release(browser);
    if (services) services->lpVtbl->Release(services);
    if (desktop) desktop->lpVtbl->Release(desktop);
    if (windows) windows->lpVtbl->Release(windows);
    if (!shell) SetLastError(FAILED(result) ? (DWORD)result : ERROR_NOT_FOUND);
    return shell;
}

/* Use the desktop's default action for the URL alone, just like a shortcut.
   Leave arguments, directory, verb and display mode to the system. */
static BOOL cx_desktop_open_home(IShellDispatch2 *shell, const WCHAR *homePage) {
    VARIANT empty = {0};
    BSTR url;
    HRESULT result;
    if (!shell || !cx_home_url_valid(homePage)) return FALSE;
    url = SysAllocString(homePage);
    if (!url) { SetLastError(ERROR_NOT_ENOUGH_MEMORY); return FALSE; }
    result = shell->lpVtbl->ShellExecute(shell, url, empty, empty, empty, empty);
    SysFreeString(url);
    if (result != S_OK) SetLastError(FAILED(result) ? (DWORD)result : ERROR_GEN_FAILURE);
    return result == S_OK;
}

#endif
