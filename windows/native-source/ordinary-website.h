#ifndef CX_ORDINARY_WEBSITE_H
#define CX_ORDINARY_WEBSITE_H

#include "ordinary-source.h"
#include <objbase.h>
#include <oleauto.h>
#include <exdisp.h>
#include <shlobj.h>
#include <shldisp.h>
#include <shlguid.h>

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
    LONG window = 0;

    if (FAILED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_LOCAL_SERVER,
        &IID_IShellWindows, (void **)&windows)) || !windows) goto done;
    if (windows->lpVtbl->FindWindowSW(windows, &location, &root, SWC_DESKTOP,
        &window, SWFO_NEEDDISPATCH, &desktop) != S_OK || !desktop) goto done;
    if (FAILED(desktop->lpVtbl->QueryInterface(desktop, &IID_IServiceProvider,
        (void **)&services)) || !services) goto done;
    if (FAILED(services->lpVtbl->QueryService(services, &SID_STopLevelBrowser,
        &IID_IShellBrowser, (void **)&browser)) || !browser) goto done;
    if (FAILED(browser->lpVtbl->QueryActiveShellView(browser, &view)) || !view) goto done;
    if (FAILED(view->lpVtbl->GetItemObject(view, SVGIO_BACKGROUND,
        &IID_IDispatch, (void **)&background)) || !background) goto done;
    if (FAILED(background->lpVtbl->QueryInterface(background, &IID_IShellFolderViewDual,
        (void **)&folder)) || !folder) goto done;
    if (FAILED(folder->lpVtbl->get_Application(folder, &application)) || !application) goto done;
    if (FAILED(application->lpVtbl->QueryInterface(application, &IID_IShellDispatch2,
        (void **)&shell))) shell = NULL;
done:
    if (application) application->lpVtbl->Release(application);
    if (folder) folder->lpVtbl->Release(folder);
    if (background) background->lpVtbl->Release(background);
    if (view) view->lpVtbl->Release(view);
    if (browser) browser->lpVtbl->Release(browser);
    if (services) services->lpVtbl->Release(services);
    if (desktop) desktop->lpVtbl->Release(desktop);
    if (windows) windows->lpVtbl->Release(windows);
    return shell;
}

/* Use the desktop's default action for the URL alone, just like a shortcut.
   Leave arguments, directory, verb and display mode to the system. */
static BOOL cx_desktop_open_home(IShellDispatch2 *shell, const WCHAR *homePage) {
    VARIANT empty = {0};
    BSTR url;
    HRESULT result;
    WCHAR canonical[CX_HOME_ADAPTER_URL_CAP];
    if (!shell || !cx_ordinary_home_page(homePage, canonical, ARRAYSIZE(canonical))
        || CompareStringOrdinal(homePage, -1, canonical, -1, FALSE) != CSTR_EQUAL) return FALSE;
    url = SysAllocString(canonical);
    if (!url) return FALSE;
    result = shell->lpVtbl->ShellExecute(shell, url, empty, empty, empty, empty);
    SysFreeString(url);
    return result == S_OK;
}

#endif
