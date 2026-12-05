#ifndef CX_OWNED_EXAM_CONSENT_H
#define CX_OWNED_EXAM_CONSENT_H

#include "adapter-account.h"

/* Standalone first-party diagnostic consent. No launcher/CLI caller.
 * Create and use on one owned UI thread. The owner supplies a configured
 * canonical first-party HTTPS origin, a privately retained verified grant
 * and a predicate that rechecks the exact current authorised live grant.
 * Never use a pasted script URL as the platform pin.
 */
typedef struct CX_OWNED_EXAM_CONSENT CX_OWNED_EXAM_CONSENT;
typedef BOOL (*CX_OWNED_EXAM_CURRENT)(void *context, const CX_OWNED_RUN_GRANT *grant);

/* Optional first-party UI. A separately trusted HTTPS origin and current
   grant are required; opening or closing this dialog is not consent. */
BOOL cx_owned_exam_diagnostic_dialog(HWND owner, const WCHAR *trustedOrigin,
    const CX_OWNED_RUN_GRANT *grant, CX_OWNED_EXAM_CURRENT current, void *context);
typedef BOOL (*CX_OWNED_EXAM_NOTICE_DISPLAY)(void *context, const char *version, const WCHAR *body);

CX_OWNED_EXAM_CONSENT *cx_owned_exam_consent_new(void);
/* Call only after explicit review action. A display success is not consent. */
BOOL cx_owned_exam_consent_review(CX_OWNED_EXAM_CONSENT *consent, const WCHAR *configuredPlatform,
    const CX_OWNED_RUN_GRANT *grant, CX_OWNED_EXAM_CURRENT isCurrent,
    CX_OWNED_EXAM_NOTICE_DISPLAY display, void *context);
/* Owned Win32 dialog variant. TRUE means the user chose the explicit
 * continue control after reviewing the pinned notice. Like review(), this
 * only unlocks a subsequent explicit accept() call; it never POSTs a
 * decision or diagnostic sample. Closing the dialog fails closed.
 * owner is optional and, when supplied, belongs to the calling thread. */
BOOL cx_owned_exam_consent_review_dialog(CX_OWNED_EXAM_CONSENT *consent,
    const WCHAR *configuredPlatform, const CX_OWNED_RUN_GRANT *grant,
    CX_OWNED_EXAM_CURRENT isCurrent, void *context, HWND owner);
/* Call only in response to a separate affirmative action. Only an exact
 * server decision acknowledgement enables the same installation. */
BOOL cx_owned_exam_consent_accept(CX_OWNED_EXAM_CONSENT *consent, const CX_OWNED_RUN_GRANT *grant,
    const WCHAR *requestId);
/* Always disables local permission first. FALSE means no confirmed remote
 * withdrawal; offer the independent owner-account route in that case. */
BOOL cx_owned_exam_consent_withdraw(CX_OWNED_EXAM_CONSENT *consent, const CX_OWNED_RUN_GRANT *grant,
    const WCHAR *requestId);
/* Explicit fixed ready-event operation; no timer/automatic collection.
 * Platform, proof, installation/device and identity come from the state. */
BOOL cx_owned_exam_consent_report_ready(CX_OWNED_EXAM_CONSENT *consent,
    const CX_OWNED_RUN_GRANT *grant, const CX_OWNED_EXAM_READY *event);
/* close() stops locally, including from a display/current callback, but
 * is not a confirmed server withdrawal. destroy() refuses during a call. */
void cx_owned_exam_consent_close(CX_OWNED_EXAM_CONSENT *consent);
BOOL cx_owned_exam_consent_destroy(CX_OWNED_EXAM_CONSENT **consent);

#endif
