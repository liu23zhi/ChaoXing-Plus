#ifndef CX_OWNED_EXAM_CONSENT_VIEW_H
#define CX_OWNED_EXAM_CONSENT_VIEW_H

#include <windows.h>

typedef enum CX_EXAM_CONSENT_VIEW_RESULT {
    CX_EXAM_CONSENT_VIEW_ERROR = -1,
    CX_EXAM_CONSENT_VIEW_DECLINE = 0,
    CX_EXAM_CONSENT_VIEW_ACCEPT = 1
} CX_EXAM_CONSENT_VIEW_RESULT;

/* Standard dialog class #32770; the control IDs identify this dialog. */
#define CX_EXAM_CONSENT_NOTICE_ID 1101
#define CX_EXAM_CONSENT_ACCEPT_ID 1102
#define CX_EXAM_CONSENT_DECLINE_ID IDCANCEL

/* View only: never opens a connection or interprets the notice as markup.
 * The caller provides the already-verified notice and version. Use NULL or
 * a window owned by the calling thread. Review is modal on that thread.
 * Returns accept only on the explicit accept control. Escape, Cancel and
 * Close never accept. Accept here is a UI result, not a server receipt.
 */
CX_EXAM_CONSENT_VIEW_RESULT cx_owned_exam_consent_view(HWND owner, const char *version, const WCHAR *body);

#endif
