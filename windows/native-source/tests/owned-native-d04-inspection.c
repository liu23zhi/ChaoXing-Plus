/* Native ordinary private observer; not a provider or an authorization stub. */
#include "home-tests.c"

void OwnedD04InspectionMain(void) {
    HOME_STATE *state = (HOME_STATE *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*state));
    HOME_RECEIPT_GUARD g = {0};
    if (!state) ExitProcess(2);
    g.home = state; g.ordinaryStatus = TRUE; g.observing = TRUE; g.startedAt = GetTickCount() - 100;
    check(home_diagnostic_no_event_current(&g), "bounded ordinary no-event observation is current");
    g.startedAt = GetTickCount() - 6000;
    check(!home_diagnostic_no_event_current(&g), "expired observation cannot mean zero");
    g.startedAt = GetTickCount() - 100;
    InterlockedIncrement(&state->readyGeneration);
    check(!home_diagnostic_no_event_current(&g) && home_diagnostic_status_current(&g),
        "producer transition cancels zero, not a positive queue measurement");
    InterlockedIncrement(&state->statusGeneration);
    check(!home_diagnostic_status_current(&g) && home_diagnostic_current(&g),
        "leaving ordinary mode cancels any status without purging pending ordinary receipts");
    g.readyGeneration++; g.statusGeneration++;
    g.observing = FALSE;
    check(!home_diagnostic_no_event_current(&g), "ordinary heartbeat is not a no-event observation");
    InterlockedExchange(&state->agreementWithdrawalHold,1);
    check(!home_diagnostic_status_current(&g) && !home_diagnostic_current(&g), "withdrawal fences all new sends");
    HeapFree(GetProcessHeap(),0,state);
    ExitProcess(failures ? 1 : 0);
}
