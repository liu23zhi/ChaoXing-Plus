/* Included by adapter-account.c after its bounded agreement and receipt
   transports. Private seams are only available to the owned test binary.
   No launcher, CLI grant import, ordinary installation, or disk persistence. */
#include "owned-exam-consent.h"
#include "owned-exam-consent-view.h"
typedef enum { XCO_ENROLL, XCO_STATUS, XCO_NOTICE, XCO_DECISION } XCO_ROUTE;
typedef BOOL (*XCO_TRANSPORT)(void *, XCO_ROUTE, const WCHAR *, const CX_OWNED_RUN_GRANT *,
    const WCHAR *, const char *, const char *, CX_ADAPTER_REPLY *);
typedef BOOL (*XCO_NOTICE_ALLOWED)(void *, const char *, const char *);
typedef enum {
    XCO_NEW, XCO_READING, XCO_REVIEWED, XCO_UNCERTAIN, XCO_ON, XCO_OFF, XCO_CLOSED
} XCO_PHASE;

struct CX_OWNED_EXAM_CONSENT {
    XCO_PHASE phase;
    BOOL busy;
    CX_OWNED_RUN_GRANT grant;
    WCHAR platform[1024], installation[37], proof[48];
    char version[49], digest[65];
    XCO_TRANSPORT fetch;
    CX_OWNED_EXAM_CURRENT current;
    void *context;
};

#define XCO_NOTICE_MAX 8192

static void xco_close(CX_OWNED_EXAM_CONSENT *c) {
    BOOL busy=c->busy;
    SecureZeroMemory(c,sizeof(*c));
    c->phase=XCO_CLOSED; c->busy=busy;
}

static BOOL xco_same_live(const CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g) {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    return g && c->grant.token[0] && !lstrcmpW(c->grant.service,g->service)
        && !lstrcmpW(c->grant.token,g->token) && !lstrcmpW(c->grant.identity,g->identity)
        && CompareFileTime(&c->grant.expires,&g->expires)==0 && CompareFileTime(&g->expires,&now)>0;
}

static BOOL xco_live(const CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g) {
    if (!xco_same_live(c,g)) return FALSE;
    if (c->current && !c->current(c->context,&c->grant)) return FALSE;
    /* A callback can synchronously close the owner window. */
    return xco_same_live(c,g);
}

static BOOL xco_pin(CX_OWNED_EXAM_CONSENT *c,const WCHAR *trusted,const CX_OWNED_RUN_GRANT *g) {
    DWORD i;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    if (!g || !trusted || !cx_adapter_agreement_base(trusted,c->platform,ARRAYSIZE(c->platform))
        || lstrcmpW(c->platform,trusted) || lstrcmpW(c->platform,g->service)
        || cx_wlen(g->identity)!=64 || cx_wlen(g->token)<19 || cx_wlen(g->token)>256
        || !cx_mem_equal(g->token,L"sr_",3*sizeof(WCHAR)) || CompareFileTime(&g->expires,&now)<=0) return FALSE;
    for (i=8;c->platform[i];++i) if (c->platform[i]==L'/') return FALSE;
    for (i=0;i<64;++i) if (!cx_exam_hex(g->identity[i])) return FALSE;
    for (i=3;g->token[i];++i) {
        WCHAR ch=g->token[i];
        if (!((ch>=L'0'&&ch<=L'9') || (ch>=L'a'&&ch<=L'z') || (ch>=L'A'&&ch<=L'Z') || ch==L'-' || ch==L'_')) return FALSE;
    }
    c->grant=*g;
    return TRUE;
}

/* Wipe replies with proof or agreement data before returning them. */
static void xco_drop(CX_ADAPTER_REPLY *r) {
    if (r->body) SecureZeroMemory(r->body,r->length);
    cx_adapter_reply_free(r);
}

static BOOL xco_object(const CX_ADAPTER_REPLY *r,DWORD status,JT *t,int cap,int pairs) {
    return r->status==status && r->body && r->length<65536 && jparse(r->body,(int)r->length,t,cap)>0
        && t[0].type=='{' && t[0].count==pairs*2;
}

static BOOL xco_ascii(const char *json,const JT *t,const char *key,char *out,int cap) {
    int n=jkey(json,t,0,key), i, count;
    if (n<0 || t[n].type!='s') return FALSE;
    count=t[n].end-t[n].start;
    if (!count || count>=cap) return FALSE;
    for (i=0;i<count;++i) {
        char c=json[t[n].start+i];
        if ((unsigned char)c<=32 || (unsigned char)c>=127 || c=='\\' || c=='"') return FALSE;
        out[i]=c;
    }
    out[count]=0; return TRUE;
}

static BOOL xco_uuid(const char *json,const JT *t,const char *key,WCHAR out[37]) {
    char value[37], checked[37]; int i;
    if (!xco_ascii(json,t,key,value,ARRAYSIZE(value)) || lstrlenA(value)!=36) return FALSE;
    for (i=0;i<=36;++i) out[i]=(WCHAR)value[i];
    return cx_exam_uuid(out,checked);
}

static BOOL xco_version(const char *s) {
    int i;
    for (i=0;s[i];++i) {
        char c=s[i];
        if (!((c>='0'&&c<='9') || (c>='a'&&c<='z') || (c>='A'&&c<='Z') ||
            (i && (c=='.'||c=='_'||c=='-')))) return FALSE;
    }
    return i && i<49;
}

static BOOL xco_digest(const char *d) {
    int i;
    if (lstrlenA(d)!=64) return FALSE;
    for (i=0;i<64;++i) if (!cx_exam_hex((WCHAR)d[i])) return FALSE;
    return TRUE;
}

static BOOL xco_flag(const char *json,const JT *t,const char *key,BOOL value) {
    int n=jkey(json,t,0,key);
    return n>=0 && t[n].type=='p' && jeq(json,t,n,value?"true":"false");
}

static BOOL xco_date(const char *json,const JT *t,const char *key) {
    WCHAR date[48]; FILETIME at;
    return jwstr(json,t,jkey(json,t,0,key),date,ARRAYSIZE(date)) && cx_grant_time(date,&at);
}

static BOOL xco_scope(const CX_OWNED_EXAM_CONSENT *c,const char *json,const JT *t) {
    WCHAR deviceID[37];
    return xco_uuid(json,t,"deviceId",deviceID) && !lstrcmpW(c->installation,deviceID)
        && cx_exam_field(json,t,0,"version",c->version)
        && cx_exam_field(json,t,0,"content_hash",c->digest);
}

static BOOL xco_prepare(CX_OWNED_EXAM_CONSENT *c,const WCHAR *trusted,const CX_OWNED_RUN_GRANT *g,
    XCO_TRANSPORT fetch,XCO_NOTICE_ALLOWED approved,CX_OWNED_EXAM_NOTICE_DISPLAY display,
    void *ctx,void *displayContext) {
    CX_ADAPTER_REPLY r={0}; JT t[24];
    WCHAR id[37], *body=NULL;
    char proofBytes[48], digest[65], *utf8=NULL; int i, length, n;
    BOOL ok=FALSE, ordinaryLooking=FALSE;
    if (c->phase!=XCO_NEW || !fetch || !display) return FALSE;
    if (!xco_pin(c,trusted,g)) goto done;
    c->phase=XCO_READING; c->fetch=fetch; c->context=ctx;
    if (!xco_live(c,g) || !fetch(ctx,XCO_ENROLL,c->platform,&c->grant,NULL,NULL,NULL,&r) || c->phase!=XCO_READING ||
        !xco_live(c,g) || !xco_object(&r,201,t,ARRAYSIZE(t),2) ||
        !xco_uuid(r.body,t,"deviceId",c->installation) ||
        !xco_ascii(r.body,t,"deviceCredential",proofBytes,ARRAYSIZE(proofBytes)) ||
        lstrlenA(proofBytes)!=47) goto done;
    for (i=0;i<=47;++i) c->proof[i]=(WCHAR)proofBytes[i];
    if (!cx_agreement_proof_valid(c->proof)) goto done;
    xco_drop(&r);
    if (!fetch(ctx,XCO_STATUS,c->platform,&c->grant,c->proof,NULL,NULL,&r) || c->phase!=XCO_READING ||
        !xco_live(c,g) || !xco_object(&r,200,t,ARRAYSIZE(t),5) ||
        !xco_uuid(r.body,t,"deviceId",id) || lstrcmpW(c->installation,id) ||
        !xco_ascii(r.body,t,"version",c->version,ARRAYSIZE(c->version)) || !xco_version(c->version) ||
        !xco_ascii(r.body,t,"content_hash",c->digest,ARRAYSIZE(c->digest)) || !xco_digest(c->digest) ||
        (n=jkey(r.body,t,0,"epoch"))<0 || t[n].type!='p' || !jeq(r.body,t,n,"0") ||
        !xco_flag(r.body,t,"accepted",FALSE)) goto done;
    if (approved && !approved(ctx,c->version,c->digest)) goto done;
    xco_drop(&r);
    body=(WCHAR *)HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,(XCO_NOTICE_MAX+1)*sizeof(WCHAR));
    utf8=(char *)HeapAlloc(GetProcessHeap(),0,XCO_NOTICE_MAX*4+1);
    if (!body || !utf8 || !fetch(ctx,XCO_NOTICE,c->platform,&c->grant,c->proof,c->version,NULL,&r) ||
        c->phase!=XCO_READING || !xco_live(c,g) || !xco_object(&r,200,t,ARRAYSIZE(t),7) ||
        !cx_exam_field(r.body,t,0,"type","user_agreement") || !cx_exam_field(r.body,t,0,"version",c->version) ||
        !cx_exam_field(r.body,t,0,"content_hash",c->digest) || !xco_flag(r.body,t,"needsAcceptance",TRUE) ||
        !xco_date(r.body,t,"publishedAt") || (n=jkey(r.body,t,0,"summary"))<0 ||
        t[n].type!='s' || t[n].start==t[n].end || (n=jkey(r.body,t,0,"body"))<0 ||
        !jwstr(r.body,t,n,body,XCO_NOTICE_MAX+1) || !body[0]) goto done;
    /* NUL escapes must not let display/hash silently truncate review content.
       Conservative even for a literal textual sequence. */
    for (i=t[n].start;i+6<=t[n].end;++i)
        if (cx_mem_equal(r.body+i,"\\u0000",6)) goto done;
    for (i=0;body[i];++i)
        if (body[i]>32) ordinaryLooking=TRUE;
    length=WideCharToMultiByte(CP_UTF8,WC_ERR_INVALID_CHARS,body,-1,utf8,XCO_NOTICE_MAX*4+1,NULL,NULL);
    if (!ordinaryLooking || length<=1 || !cx_adapter_agreement_sha256((const BYTE *)utf8,(DWORD)length-1,digest) ||
        lstrcmpA(digest,c->digest)) goto done;
    /* Returning TRUE means the validated notice was displayed, NOT clicked. */
    ok=display(displayContext,c->version,body) && c->phase==XCO_READING && xco_live(c,g);
    if (ok) c->phase=XCO_REVIEWED;
done:
    xco_drop(&r);
    SecureZeroMemory(proofBytes,sizeof(proofBytes));
    if (body) {SecureZeroMemory(body,(XCO_NOTICE_MAX+1)*sizeof(WCHAR));HeapFree(GetProcessHeap(),0,body);}
    if (utf8) {SecureZeroMemory(utf8,XCO_NOTICE_MAX*4+1);HeapFree(GetProcessHeap(),0,utf8);}
    if (!ok) xco_close(c);
    return ok;
}

static BOOL xco_epoch(const char *json,const JT *t,const char *epoch) {
    const int n=jkey(json,t,0,"epoch");
    return n>=0 && t[n].type=='p' && jeq(json,t,n,epoch);
}

static BOOL xco_decide(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,
    const char requestID[37],BOOL accept) {
    char payload[256]; CX_ADAPTER_REPLY r={0}; JT t[24];
    const XCO_PHASE expected=c->phase;
    BOOL ok;
    wsprintfA(payload,"{\"version\":\"%s\",\"content_hash\":\"%s\",\"epoch\":%s,"
        "\"request_id\":\"%s\",\"action\":\"%s\"}",c->version,c->digest,accept?"0":"1",
        requestID,accept?"accept":"withdraw");
    ok=c->fetch(c->context,XCO_DECISION,c->platform,&c->grant,c->proof,NULL,payload,&r)
        && c->phase==expected && xco_live(c,g) && xco_object(&r,200,t,ARRAYSIZE(t),7)
        && xco_scope(c,r.body,t) && xco_flag(r.body,t,"accepted",accept)
        && xco_epoch(r.body,t,accept?"1":"2") && cx_exam_field(r.body,t,0,"request_id",requestID)
        && xco_date(r.body,t,"decidedAt");
    xco_drop(&r); return ok;
}

static BOOL xco_accept(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,const WCHAR *actionID) {
    char requestID[37];
    if (c->phase!=XCO_REVIEWED || !xco_live(c,g) || !cx_exam_uuid(actionID,requestID)) return FALSE;
    c->phase=XCO_UNCERTAIN; /* write may commit even if transport times out */
    if (!xco_decide(c,g,requestID,TRUE)) return FALSE;
    c->phase=XCO_ON; return TRUE;
}

static BOOL xco_withdraw(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,const WCHAR *actionID) {
    const XCO_PHASE prior=c->phase;
    CX_ADAPTER_REPLY r={0}; JT t[24]; char requestID[37]; BOOL ready=TRUE, confirmed=FALSE;
    if (prior==XCO_CLOSED || prior==XCO_OFF) return FALSE;
    /* Fail closed BEFORE any network call or callback. */
    c->phase=XCO_OFF;
    if ((prior!=XCO_ON && prior!=XCO_UNCERTAIN) || !xco_live(c,g) || !cx_exam_uuid(actionID,requestID)) goto done;
    if (prior==XCO_UNCERTAIN) {
        ready=c->fetch(c->context,XCO_STATUS,c->platform,&c->grant,c->proof,NULL,NULL,&r)
            && c->phase==XCO_OFF && xco_live(c,g) && xco_object(&r,200,t,ARRAYSIZE(t),5)
            && xco_scope(c,r.body,t) && xco_flag(r.body,t,"accepted",TRUE) && xco_epoch(r.body,t,"1");
    }
    confirmed=ready && xco_decide(c,g,requestID,FALSE);
done:
    xco_drop(&r); xco_close(c); return confirmed;
}

static BOOL xco_send(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,const CX_OWNED_EXAM_READY *eventData) {
    CX_OWNED_EXAM_READY event;
    if (c->phase!=XCO_ON || !xco_live(c,g) || !eventData) return FALSE;
    /* Never take proof, origin or identity from a caller's event fields. */
    event=*eventData; event.platform=c->platform; event.proof=c->proof;
    event.consentedIdentity=c->grant.identity;
    return cx_adapter_report_owned_exam_ready(&c->grant,&event);
}
/* Pin the exact event notices. A matching version alone is insufficient. */
static BOOL xco_approved_v1(void *ctx,const char *version,const char *digest) {
    (void)ctx;
    /* Older sites can still publish the original v1.0 body. Neither text
       changes the requirement for a separate explicit exam decision. */
    return (!lstrcmpA(version,"v1.0") &&
        (!lstrcmpA(digest,CX_EXAM_AUX_DEVICE_HASH) ||
         !lstrcmpA(digest,CX_EXAM_STACK_HASH) ||
         !lstrcmpA(digest,CX_EXAM_IMAGE_HASH) ||
         !lstrcmpA(digest,"93a4c6d73427092e5b2f0154549bf40b70dfcae81f65a41128e3abdc9739b1c2") ||
         !lstrcmpA(digest,"bf373d707b4ed613a435174bcb5839029380e932aa19d367835bb66509124eed"))) ||
        (!lstrcmpA(version,"v1.2-retention") &&
        !lstrcmpA(digest,"5375c27baf3a133e59e9f00e2b636dfb4474d8e258106fb1e67f3db7c2e26567")) ||
        (!lstrcmpA(version,"v1.3-extension") &&
        !lstrcmpA(digest,"2fea41dd85cd09aa84eb89a163a13c48b37eade993ecff7bcedfb11379fcdf94"));
}

static BOOL xco_owned_transport(void *ctx,XCO_ROUTE route,const WCHAR *platform,const CX_OWNED_RUN_GRANT *g,
    const WCHAR *proof,const char *version,const char *body,CX_ADAPTER_REPLY *reply) {
    (void)ctx;
    switch (route) {
    case XCO_ENROLL: return cx_adapter_exam_agreement_request(platform,g,CX_EXAM_AGREEMENT_ENROLL,proof,version,body,reply);
    case XCO_STATUS: return cx_adapter_exam_agreement_request(platform,g,CX_EXAM_AGREEMENT_STATUS,proof,version,body,reply);
    case XCO_NOTICE: return cx_adapter_exam_agreement_request(platform,g,CX_EXAM_AGREEMENT_NOTICE,proof,version,body,reply);
    case XCO_DECISION: return cx_adapter_exam_agreement_request(platform,g,CX_EXAM_AGREEMENT_DECISION,proof,version,body,reply);
    }
    return FALSE;
}

static BOOL xco_enter(CX_OWNED_EXAM_CONSENT *c) {
    if (!c || c->busy || c->phase==XCO_CLOSED) return FALSE;
    c->busy=TRUE; return TRUE;
}

CX_OWNED_EXAM_CONSENT *cx_owned_exam_consent_new(void) {
    return (CX_OWNED_EXAM_CONSENT *)HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(CX_OWNED_EXAM_CONSENT));
}

BOOL cx_owned_exam_consent_review(CX_OWNED_EXAM_CONSENT *c,const WCHAR *platform,const CX_OWNED_RUN_GRANT *g,
    CX_OWNED_EXAM_CURRENT current,CX_OWNED_EXAM_NOTICE_DISPLAY display,void *ctx) {
    BOOL ok;
    if (!current || !display || !c || c->phase!=XCO_NEW || !xco_enter(c)) return FALSE;
    c->current=current;
    ok=xco_prepare(c,platform,g,xco_owned_transport,xco_approved_v1,display,ctx,ctx);
    c->busy=FALSE;return ok;
}

static BOOL xco_display_dialog(void *owner,const char *version,const WCHAR *body) {
    return cx_owned_exam_consent_view((HWND)owner,version,body)==CX_EXAM_CONSENT_VIEW_ACCEPT;
}

BOOL cx_owned_exam_consent_review_dialog(CX_OWNED_EXAM_CONSENT *c,const WCHAR *platform,const CX_OWNED_RUN_GRANT *g,
    CX_OWNED_EXAM_CURRENT current,void *ctx,HWND owner) {
    BOOL ok;
    if (!current || !c || c->phase!=XCO_NEW || !xco_enter(c)) return FALSE;
    c->current=current;
    /* Only device enrollment and verified notice reads, like review().
       A positive modal result is not a server decision acknowledgement. */
    ok=xco_prepare(c,platform,g,xco_owned_transport,xco_approved_v1,xco_display_dialog,ctx,owner);
    c->busy=FALSE;return ok;
}

BOOL cx_owned_exam_consent_accept(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,const WCHAR *requestId) {
    BOOL ok;
    if (!xco_enter(c)) return FALSE;
    ok=xco_accept(c,g,requestId);
    c->busy=FALSE;return ok;
}

BOOL cx_owned_exam_consent_withdraw(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,const WCHAR *requestId) {
    BOOL ok;
    if (c && c->busy) {
        /* A current-grant or display callback can request withdrawal.
           Do not send another request while one is being prepared, but
           invalidate the local state before returning unconfirmed. */
        xco_close(c);
        return FALSE;
    }
    if (!xco_enter(c)) return FALSE;
    ok=xco_withdraw(c,g,requestId);
    c->busy=FALSE;return ok;
}

BOOL cx_owned_exam_consent_report_ready(CX_OWNED_EXAM_CONSENT *c,const CX_OWNED_RUN_GRANT *g,const CX_OWNED_EXAM_READY *ready) {
    BOOL ok; CX_OWNED_EXAM_READY event;
    if (!ready || !xco_enter(c)) return FALSE;
    event=*ready;
    event.device=c->installation;
    ok=xco_send(c,g,&event);
    c->busy=FALSE;return ok;
}

void cx_owned_exam_consent_close(CX_OWNED_EXAM_CONSENT *c) {
    if (c) xco_close(c);
}

BOOL cx_owned_exam_consent_destroy(CX_OWNED_EXAM_CONSENT **c) {
    if (!c || !*c) return TRUE;
    if ((*c)->busy) return FALSE;
    xco_close(*c);HeapFree(GetProcessHeap(),0,*c);*c=NULL;return TRUE;
}

#undef XCO_NOTICE_MAX
