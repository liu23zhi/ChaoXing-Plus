/* Synthetic provider + explicit actions for the Win32 owned exam fixture.
   Included only by owned-exam-log-tests.c, never by a shipping binary. */
#ifndef CX_EXAM_RECEIPT_BASELINE

static const WCHAR xf_notice[] = L"First-party diagnostics. No exam content is collected.";
static const WCHAR xf_accept_id[] = L"11111111-0000-4000-8000-000000000011";
static const WCHAR xf_withdraw_id[] = L"22222222-0000-4000-8000-000000000022";
static const char xf_accept[] = "11111111-0000-4000-8000-000000000011";
static const char xf_withdraw[] = "22222222-0000-4000-8000-000000000022";
static const char xf_device[] = "23000000-0000-4000-8000-000000000123";
static const char xf_proof[] = "agd_0123456789abcdefghijklmnopqrstuvwxyzABCDEFG";
typedef struct XCO_FIXTURE {
    char digest[65], reply[1024];
    int calls[4], panels, problems;
    int epoch;
    BOOL accepted, tamperBody, badAck, lostAccept, lostWithdraw, closeOnReview;
    BOOL tryDuringWithdraw;
    CX_OWNED_EXAM_CONSENT *state;
    const CX_OWNED_RUN_GRANT *grant;
    const CX_OWNED_EXAM_READY *eventData;
} XCO_FIXTURE;

static BOOL xf_response(XCO_FIXTURE *f, DWORD status, CX_ADAPTER_REPLY *out) {
    out->status = status;
    out->length = (DWORD)strlen(f->reply);
    out->body = (char *)HeapAlloc(GetProcessHeap(), 0, out->length + 1);
    if (!out->body) return FALSE;
    memcpy(out->body, f->reply, out->length + 1);
    return TRUE;
}

static BOOL xf_transport(void *context, XCO_ROUTE route, const WCHAR *origin,
    const CX_OWNED_RUN_GRANT *grant, const WCHAR *installationProof,
    const char *version, const char *payload, CX_ADAPTER_REPLY *out) {
    XCO_FIXTURE *f = context;
    ++f->calls[route];
    if (lstrcmpW(origin, provider)) ++f->problems;
    if (route == XCO_ENROLL) {
        if (!grant || lstrcmpW(grant->identity, identity) || installationProof || version || payload) ++f->problems;
        snprintf(f->reply, sizeof(f->reply), "{\"deviceId\":\"%s\",\"deviceCredential\":\"%s\"}", xf_device, xf_proof);
        return xf_response(f, 201, out);
    }
    if (!grant || lstrcmpW(grant->identity, identity) || lstrcmpW(grant->token, token) ||
        !installationProof || lstrcmpW(installationProof, proof)) ++f->problems;
    switch (route) {
    case XCO_STATUS:
        if (version || payload) ++f->problems;
        snprintf(f->reply, sizeof(f->reply), "{\"version\":\"v1.0\",\"content_hash\":\"%s\","
            "\"deviceId\":\"%s\",\"accepted\":%s,\"epoch\":%d}", f->digest, xf_device, f->accepted ? "true" : "false", f->epoch);
        return xf_response(f, 200, out);
    case XCO_NOTICE:
        if (!version || strcmp(version, "v1.0") || payload) ++f->problems;
        snprintf(f->reply, sizeof(f->reply), "{\"type\":\"user_agreement\",\"version\":\"v1.0\",\"summary\":\"Diagnostics\","
            "\"publishedAt\":\"2026-01-01T00:00:00Z\",\"needsAcceptance\":true,\"content_hash\":\"%s\",\"body\":\"%s\"}",
            f->digest, f->tamperBody ? "other text" : "First-party diagnostics. No exam content is collected.");
        return xf_response(f, 200, out);
    case XCO_DECISION: {
        char expected[256];
        const char *request = f->accepted ? xf_withdraw : xf_accept;
        BOOL withdraw = f->accepted;
        snprintf(expected, sizeof(expected), "{\"version\":\"v1.0\",\"content_hash\":\"%s\",\"epoch\":%d,"
            "\"request_id\":\"%s\",\"action\":\"%s\"}", f->digest, f->epoch, request, withdraw ? "withdraw" : "accept");
        if (version || !payload || strcmp(expected,payload)) ++f->problems;
        if (withdraw && f->tryDuringWithdraw && xco_send(f->state,f->grant,f->eventData)) ++f->problems;
        f->accepted = !withdraw;
        ++f->epoch;
        if ((!withdraw && f->lostAccept) || (withdraw && f->lostWithdraw)) return FALSE;
        snprintf(f->reply, sizeof(f->reply), "{\"version\":\"v1.0\",\"content_hash\":\"%s\",\"deviceId\":\"%s\","
            "\"accepted\":%s,\"epoch\":%d,\"request_id\":\"%s\",\"decidedAt\":\"2026-01-01T00:00:00Z\"}",
            f->digest, xf_device, f->accepted ? "true" : "false", f->epoch, f->badAck ? xf_withdraw : request);
        return xf_response(f, 200, out);
    }
    default: return FALSE;
    }
}

static BOOL xf_show(void *context, const char *version, const WCHAR *text) {
    XCO_FIXTURE *f = context;
    WCHAR rendered[ARRAYSIZE(xf_notice)];
    HWND notice = CreateWindowExW(0,L"EDIT",text,WS_POPUP|ES_READONLY|ES_MULTILINE,
        0,0,320,120,NULL,NULL,GetModuleHandleW(NULL),NULL);
    ++f->panels;
    if (!notice || !GetWindowTextW(notice,rendered,ARRAYSIZE(rendered)) ||
        !(GetWindowLongW(notice,GWL_STYLE)&ES_READONLY) ||
        strcmp(version,"v1.0") || lstrcmpW(rendered,xf_notice)) {
        if (notice) DestroyWindow(notice);
        ++f->problems;
        return FALSE;
    }
    DestroyWindow(notice);
    if (f->closeOnReview) xco_close(f->state);
    return TRUE; /* Only confirms display. It is deliberately not acceptance. */
}

static void xf_init(XCO_FIXTURE *f, CX_OWNED_EXAM_CONSENT *s, const CX_OWNED_RUN_GRANT *g,
    const CX_OWNED_EXAM_READY *a) {
    ZeroMemory(f,sizeof(*f));
    ZeroMemory(s,sizeof(*s));
    f->state=s; f->grant=g; f->eventData=a;
    if (!cx_adapter_agreement_sha256((const BYTE *)"First-party diagnostics. No exam content is collected.", sizeof("First-party diagnostics. No exam content is collected.") - 1, f->digest))
        ++f->problems;
}

static void xf_run(const CX_OWNED_RUN_GRANT *g, const CX_OWNED_EXAM_READY *a) {
    static CX_OWNED_EXAM_CONSENT state;
    static CX_OWNED_RUN_GRANT other;
    CX_OWNED_EXAM_READY caller = *a;
    XCO_FIXTURE f;

    xf_init(&f,&state,g,a);
    reset(ACCEPT);
    check(!xco_send(&state,g,a) && !requestCount, "owned consent: no writes before reviewing");
    check(!xco_prepare(&state,L"https://different.fixture.test",g,xf_transport,NULL,xf_show,&f,&f) &&
        !f.calls[XCO_ENROLL], "owned consent: crossed origin does not even enroll");
    xf_init(&f,&state,g,a);
    check(xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && f.panels==1 &&
        f.calls[XCO_ENROLL]==1 && f.calls[XCO_STATUS]==1 && f.calls[XCO_NOTICE]==1 && !f.calls[XCO_DECISION] &&
        !xco_send(&state,g,a) && !requestCount && !f.problems, "owned consent: fresh enrollment displays pinned hashed notice with no acceptance");
    other=*g; lstrcpyW(other.identity, L"2222222222222222222222222222222222222222222222222222222222222222");
    check(!xco_accept(&state,&other,xf_accept_id) && !f.calls[XCO_DECISION], "owned consent: changed lease cannot accept older review");
    caller.platform=L"https://different.fixture.test"; caller.proof=L"not-a-receipt";
    caller.consentedIdentity=other.identity;
    check(xco_accept(&state,g,xf_accept_id) && f.calls[XCO_DECISION]==1 && f.accepted && !f.problems &&
        xco_send(&state,g,&caller) && policyCount==1 && batchCount==1 && !unexpected,
        "owned consent: explicit accept uses enrolled scope, not caller proof, and validates exact fixed-event receipt");
    f.tryDuringWithdraw=TRUE;
    check(xco_withdraw(&state,g,xf_withdraw_id) && !f.accepted && f.calls[XCO_DECISION]==2 && !f.problems &&
        !xco_send(&state,g,a) && !xco_accept(&state,g,xf_accept_id) && batchCount==1,
        "owned consent: explicit confirmed withdrawal disables immediately and rejects later writes");
    xco_close(&state);

    xf_init(&f,&state,g,a);
    f.lostAccept=TRUE;
    check(xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && !xco_accept(&state,g,xf_accept_id) &&
        f.calls[XCO_DECISION]==1 && f.accepted && !xco_send(&state,g,a) && batchCount==1 &&
        xco_withdraw(&state,g,xf_withdraw_id) && !f.accepted && f.calls[XCO_DECISION]==2 &&
        !xco_send(&state,g,a) && batchCount==1 && !f.problems,
        "owned consent: lost accept reply is not authorization; same proof can still confirm withdrawal");

    xf_init(&f,&state,g,a);
    f.tamperBody=TRUE;
    check(!xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && !f.panels &&
        !xco_accept(&state,g,xf_accept_id) && !f.calls[XCO_DECISION] && !f.problems,
        "owned consent: mismatched body digest cannot be displayed or accepted");

    xf_init(&f,&state,g,a);
    f.accepted=TRUE; f.epoch=2;
    check(!xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && !f.panels && !f.calls[XCO_NOTICE] && !f.problems,
        "owned consent: returned preaccepted enrollment cannot be reused");

    xf_init(&f,&state,g,a);
    f.closeOnReview=TRUE;
    check(!xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && f.panels==1 &&
        !xco_accept(&state,g,xf_accept_id) && !f.calls[XCO_DECISION] && !f.problems,
        "owned consent: closing from review sends no decision");

    xf_init(&f,&state,g,a);
    f.badAck=TRUE;
    check(xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && !xco_accept(&state,g,xf_accept_id) &&
        !xco_send(&state,g,a) && batchCount==1 && !f.problems, "owned consent: foreign decision acknowledgement is fail-closed");
    f.badAck=FALSE; f.lostWithdraw=TRUE;
    check(!xco_withdraw(&state,g,xf_withdraw_id) && f.calls[XCO_DECISION]==2 && !f.accepted &&
        !xco_send(&state,g,a) && !f.problems && batchCount==1,
        "owned consent: withdrawing an uncertain accept still posts an exact decision, lost reply never confirms or reenables");
    xco_close(&state);

    xf_init(&f,&state,g,a);
    check(xco_prepare(&state,provider,g,xf_transport,NULL,xf_show,&f,&f) && xco_accept(&state,g,xf_accept_id) &&
        !xco_send(&state,&other,a) && batchCount==1,
        "owned consent: replacing the live lease is never allowed to upload");
    other=*g;
    ZeroMemory(&other.expires,sizeof(other.expires));
    check(!xco_send(&state,&other,a) && batchCount==1, "owned consent: expired live scope remains off");
    xco_close(&state);
    check(!xco_send(&state,g,a) && batchCount==1, "owned consent: closing clears private proof and stops uploads");
    SecureZeroMemory(&other,sizeof(other));
}
#endif
