#ifndef CX_NATIVE_ORDINARY_RECEIPTS_H
#define CX_NATIVE_ORDINARY_RECEIPTS_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

/*
   Worker-thread only; run after the host has verified ordinary admission.
   dir is the existing host-only, application-owned data directory. base is
   the verified HTTPS service; ordinaryKey is bare, agreementProof is private.
   Call with TRUE once per successful owned browser launch (never from web
   input). version is the actual extension manifest version, not the agreement.
   FALSE retries prior work; browser and version may then be NULL.
   TRUE result means one exact receipt was matched and its packet was retired.
   Diagnostics, including local or transport failure, never grant admission.
*/
BOOL cx_ordinary_receipts_pump(const WCHAR *dir, const WCHAR *base, const WCHAR *ordinaryKey,
    const WCHAR *agreementProof, const WCHAR *device, const WCHAR *browser,
    const WCHAR *version, BOOL recordReady);

/* Same contract as pump. keep is optional, fast and non-reentrant: it is
   checked with the outbox locked. FALSE cancels and purges local work, but
   cannot recall an already-dispatched request. This unscoped API always
   honors a manual opt-out. */
BOOL cx_ordinary_receipts_pump_guarded(const WCHAR *dir, const WCHAR *base, const WCHAR *ordinaryKey,
    const WCHAR *agreementProof, const WCHAR *device, const WCHAR *browser,
    const WCHAR *version, BOOL recordReady, BOOL (*keep)(void *), void *context);

/* The confirmed consent generation (body digest and decision epoch) is an
   additional local binding. It never enters a queued or uploaded JSON packet.
   An old-generation file can never be replayed from a fresh authorization.
   Only an exact accepted mandatory notice with a live keep guard supersedes
   a legacy opt-out. The caller verifies the version and current decision. */
BOOL cx_ordinary_receipts_pump_scoped(const WCHAR *dir, const WCHAR *base, const WCHAR *ordinaryKey,
    const WCHAR *agreementProof, const WCHAR *device, const WCHAR *consentGeneration,
    const WCHAR *browser, const WCHAR *version, BOOL recordReady, BOOL (*keep)(void *), void *context);

/* D04 is a separate, memory-only observation channel. The caller must have a
   current exact D04 device binding; keep must guard the same consent epoch.
   statusCurrent guards only the status actor's lifetime (e.g. leaving the
   ordinary view); false or absent suppresses status but never purges events.
   An optional host inspection witness is live (using the same context), not
   a persisted flag: return TRUE only while its original bounded observation
   still proves no eligible producer. Never supply it for a retry/heartbeat.
   readyAt is the original observation time of an owned successful browser
   launch. NULL pumps existing work only; never replace an old observation
   with the worker's current time. The result still denotes ONLY retirement
   of an exact event receipt. */
BOOL cx_ordinary_receipts_pump_d04(const WCHAR *dir, const WCHAR *base, const WCHAR *ordinaryKey,
    const WCHAR *agreementProof, const WCHAR *device, const WCHAR *consentGeneration,
    const WCHAR *browser, const WCHAR *version, const FILETIME *readyAt, BOOL (*keep)(void *), void *context,
    BOOL d04Bound, BOOL (*statusCurrent)(void *), BOOL (*noEventCurrent)(void *));

/* An optional sticky stop event pauses this job without revoking consent.
   The caller owns the event until the pump returns. Ambiguous cancellation
   preserves the durable packet; the normal revocation guard still wins. */
BOOL cx_ordinary_receipts_pump_d04_until(const WCHAR *dir, const WCHAR *base, const WCHAR *ordinaryKey,
    const WCHAR *agreementProof, const WCHAR *device, const WCHAR *consentGeneration,
    const WCHAR *browser, const WCHAR *version, const FILETIME *readyAt, BOOL (*keep)(void *), void *context,
    BOOL d04Bound, BOOL (*statusCurrent)(void *), BOOL (*noEventCurrent)(void *), HANDLE stop, BOOL *deferReady);

/* Host-only directory; missing opt-out means enabled, read errors mean off.
   Disabling atomically publishes opt-out without waiting for the network.
   Re-enabling first purges pending work and returns FALSE if the queue is busy
   or cannot be purged; in that case the persisted opt-out remains in force. */
BOOL cx_ordinary_receipts_local_enabled(const WCHAR *dir);
BOOL cx_ordinary_receipts_set_local_enabled(const WCHAR *dir, BOOL enabled);

/* Local policy only, for an already verified hash:epoch. No write, consent,
   D04 admission or server permission is implied by this result. */
BOOL cx_ordinary_receipts_enabled_for_generation(const WCHAR *dir, const WCHAR *consentGeneration);

/* Worker-thread only. Drop this directory's pending diagnostics after an
   explicit denial or unbinding, with no HTTP request or new disk state. */
BOOL cx_ordinary_receipts_discard(const WCHAR *dir);

#endif
