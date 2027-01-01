#ifndef CX_PRACTICE_INTERACTION_H
#define CX_PRACTICE_INTERACTION_H

#include <windows.h>
#include "options.h"

/* Direct-launch interaction settings are kept only in this home session.
   They are injected into the selected CXExam client through the same
   common.settings.windows-* / script.ui.* keys the production script uses. */
typedef enum CX_PRACTICE_PANEL_MODE {
    CX_PRACTICE_PANEL_ALWAYS = 0,
    CX_PRACTICE_PANEL_HOLD = 1,
    CX_PRACTICE_PANEL_NEVER = 2
} CX_PRACTICE_PANEL_MODE;

typedef struct CX_PRACTICE_INTERACTION {
    BOOL manual;
    WCHAR answerKey[CX_OPTIONS_SHORT_CAP];
    int count;
    int panelMode;
    WCHAR panelKey[CX_OPTIONS_SHORT_CAP];
    BOOL deep;
} CX_PRACTICE_INTERACTION;

#define CX_PRACTICE_DEFAULT_ANSWER_KEY L"F8"
#define CX_PRACTICE_DEFAULT_PANEL_KEY L"Ctrl+Shift+A"
#define CX_PRACTICE_MAX_MANUAL_COUNT 100
#define CX_PRACTICE_INJECT_MODE_CAP 16
#define CX_PRACTICE_INJECT_MODE_AUTO L"auto"
#define CX_PRACTICE_INJECT_MODE_PORT L"cdp-port"
#define CX_PRACTICE_INJECT_MODE_PROXY L"dll-proxy"
#define CX_PRACTICE_PROXY_CARRIER_CAP 16
#define CX_PRACTICE_PROXY_CARRIER_AUTO L"auto"

#endif
