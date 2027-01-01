#include <windows.h>
#include <winver.h>
void __stdcall WinMainCRTStartup(void) {
    static const WCHAR fixture[] = L"CXCliManifestFixture";
    (void)GetFileVersionInfoSizeW(fixture, NULL);
    ExitProcess(0);
}
