#include "native-d04.h"

/* Ordinary parent only. This is the real producer of verified host state. */
static BOOL home_ordinary_same_owner(const HA_NATIVE_OWNER *a, const HA_NATIVE_OWNER *b) {
    return a && b && a->key[0] && b->key[0] && !lstrcmpW(a->base, b->base) && !lstrcmpW(a->key, b->key);
}

static BOOL home_ordinary_config_matches(const HA_NATIVE_OWNER *owner, const CX_HOME_CONFIG *config) {
    WCHAR base[CX_HOME_ADAPTER_URL_CAP];
    return cx_ordinary_source_base(config->adapterBaseUrl, base, ARRAYSIZE(base))
        && !lstrcmpW(base, owner->base) && !lstrcmpW(config->apiKey, owner->key);
}

static BOOL home_ordinary_owner_probe(const HA_NATIVE_OWNER *owner, const WCHAR *bearer, BOOL quota,
    CX_ADAPTER_REPLY *reply, HANDLE stop) {
    return stop ? cx_adapter_diagnostic_device_probe(owner->base, bearer, owner->device, quota, reply, stop)
        : cx_adapter_ordinary_device_probe(owner->base, bearer, owner->device, quota, reply);
}

/* Agreement checks are the only probes allowed before current consent.
 * Never send a quota, status or diagnostic request on a cached grant alone. */
static HOME_NATIVE_DECISION home_ordinary_consent_decision_ex(const HA_NATIVE_OWNER *owner, HANDLE stop,
    BOOL *transient) {
    WCHAR bearer[CX_HOME_API_KEY_CAP + 8];
    HA_STATUS status = {0};
    DWORD httpStatus = 0;
    BOOL ok;
    if (transient) *transient = FALSE;
    if (cx_or_stopped(stop) || !owner || !owner->key[0] || !ha_device(owner->logicalDevice)
        || !ha_proof(owner->proof) || !ha_version(owner->version) || !ha_digest(owner->hash)) return HOME_NATIVE_UNKNOWN;
    lstrcpyW(bearer, L"Bearer "); lstrcatW(bearer, owner->key);
    ok = ha_status_request(NULL, NULL, owner->base, bearer, owner->proof, owner->logicalDevice, &status, &httpStatus, stop, owner->device);
    SecureZeroMemory(bearer, sizeof(bearer));
    if (httpStatus == 401 || httpStatus == 403) return HOME_NATIVE_DENIED;
    if (!ok || cx_or_stopped(stop)) {
        if (transient && !cx_or_stopped(stop) && home_ordinary_network_status(httpStatus)) *transient = TRUE;
        return HOME_NATIVE_UNKNOWN;
    }
    return !status.pending && !lstrcmpA(status.version, owner->version) && !lstrcmpA(status.hash, owner->hash)
        && (!owner->epoch[0] || !lstrcmpA(status.epoch, owner->epoch)) ? HOME_NATIVE_CURRENT : HOME_NATIVE_STALE;
}
static HOME_NATIVE_DECISION home_ordinary_consent_decision(const HA_NATIVE_OWNER *owner, HANDLE stop) {
    return home_ordinary_consent_decision_ex(owner, stop, NULL);
}

/* Capacity can recover on the next heartbeat. Only recognize this
   particular health response after confirming the exact device binding.
   A missing binding, revoked credential or blocked device stays denied. */
static BOOL home_health_capacity(const CX_ADAPTER_REPLY *reply, JT *tokens, CX_DEVICE_QUOTA *quota) {
    char code[48], reason[40];
    return reply->status == 403 && ha_object(reply, tokens, 8192)
        && ha_copy_s(reply, tokens, "code", code, ARRAYSIZE(code)) && !lstrcmpA(code, "DEVICE_LIMIT_EXCEEDED")
        && ha_copy_s(reply, tokens, "reason", reason, ARRAYSIZE(reason)) && !lstrcmpA(reason, "limit-exceeded")
        && ha_field(reply->body, tokens, "limit") > 0 && ha_field(reply->body, tokens, "used") > 0
        && cx_device_quota_parse(reply->body, reply->length, quota) && quota->limit > 0
        && (quota->largeUsed[0] || quota->used > quota->limit);
}

static HOME_NATIVE_DECISION home_ordinary_owner_check_ex(const HA_NATIVE_OWNER *owner, HANDLE stop,
    CX_DEVICE_QUOTA *capacity, BOOL *transient) {
    CX_DEVICE_QUOTA ignored;
    WCHAR bearer[CX_HOME_API_KEY_CAP + 8];
    CX_ADAPTER_REPLY reply = {0};
    JT *tokens = NULL;
    int schema, devices, i, matches = 0;
    HOME_NATIVE_DECISION decision;
    BOOL recordTransient = FALSE;
    if (transient) *transient = FALSE;
    if (!owner || !ha_device(owner->device)) return HOME_NATIVE_UNKNOWN;
    decision = home_ordinary_consent_decision_ex(owner, stop, &recordTransient);
    if (decision != HOME_NATIVE_CURRENT) {
        if (transient) *transient = recordTransient;
        return decision;
    }
    decision = HOME_NATIVE_UNKNOWN;
    lstrcpyW(bearer, L"Bearer "); lstrcatW(bearer, owner->key);
    if (!home_ordinary_owner_probe(owner, bearer, TRUE, &reply, stop)) {
        if (!cx_or_stopped(stop)) recordTransient = TRUE;
        goto done;
    }
    if (reply.status != 200) {
        if (home_ordinary_network_status(reply.status)) recordTransient = TRUE;
        goto done;
    }
    tokens = (JT *)HeapAlloc(GetProcessHeap(), 0, 8192 * sizeof(JT));
    if (!tokens || !ha_object(&reply, tokens, 8192)) goto done;
    schema = ha_field(reply.body, tokens, "schemaReady");
    devices = ha_field(reply.body, tokens, "devices");
    if (schema < 0 || tokens[schema].type != 'p' || !jeq(reply.body, tokens, schema, "true")
        || devices < 0 || tokens[devices].type != '[') goto done;
    for (i = devices + 1; i < tokens[devices].next; i = tokens[i].next) {
        WCHAR id[37];
        int field = jkey(reply.body, tokens, i, "deviceId");
        if (field < 0) goto done;
        if (jwstr(reply.body, tokens, field, id, ARRAYSIZE(id)) && !lstrcmpW(id, owner->device)) ++matches;
    }
    if (matches != 1) { if (matches == 0) decision = HOME_NATIVE_DENIED; goto done; }
    ha_release(&reply);
    if (cx_or_stopped(stop)) goto done;
    if (!home_ordinary_owner_probe(owner, bearer, FALSE, &reply, stop)) {
        if (!cx_or_stopped(stop)) recordTransient = TRUE;
        goto done;
    }
    if (reply.status == 200) decision = HOME_NATIVE_CURRENT;
    else if (home_health_capacity(&reply, tokens, capacity ? capacity : &ignored)) decision = HOME_NATIVE_CAPACITY;
    else if (home_ordinary_network_status(reply.status)) recordTransient = TRUE;
done:
    if (decision != HOME_NATIVE_CAPACITY && (reply.status == 401 || reply.status == 403))
        decision = HOME_NATIVE_DENIED;
    if (decision == HOME_NATIVE_CURRENT || decision == HOME_NATIVE_DENIED || decision == HOME_NATIVE_STALE)
        recordTransient = FALSE;
    if (transient) *transient = recordTransient;
    if (tokens) HeapFree(GetProcessHeap(), 0, tokens);
    ha_release(&reply);
    SecureZeroMemory(bearer, sizeof(bearer));
    return decision;
}

static HOME_NATIVE_DECISION home_ordinary_owner_check(const HA_NATIVE_OWNER *owner, HANDLE stop,
    CX_DEVICE_QUOTA *capacity) {
    return home_ordinary_owner_check_ex(owner, stop, capacity, NULL);
}

static HOME_NATIVE_DECISION home_ordinary_owner_decision(const HA_NATIVE_OWNER *owner, HANDLE stop) {
    return home_ordinary_owner_check(owner, stop, NULL);
}

static BOOL home_ordinary_owner_current(HOME_STATE *home) {
    LONG generation = home_diagnostic_scope(home);
    HOME_NATIVE_DECISION result;
    if (home_notice_changed(home)) return FALSE;
    result=home_ordinary_owner_decision(&home->admittedOwner,NULL);
    if (result==HOME_NATIVE_STALE) home_expire_notice(home,generation);
    return result==HOME_NATIVE_CURRENT && !home_notice_changed(home);
}

/* The explicit "still open" choice applies to a local window only. The
   result channel below always needs HOME_NATIVE_CURRENT for business use. */
static BOOL home_ordinary_window_ready_ex(HOME_STATE *home, const HA_NATIVE_OWNER *owner, BOOL *transient) {
    CX_DEVICE_QUOTA capacity = {0};
    HOME_NATIVE_DECISION access = home_ordinary_owner_check_ex(owner, NULL, &capacity, transient);
    if (access == HOME_NATIVE_CURRENT) return TRUE;
    if (access==HOME_NATIVE_STALE && home_ordinary_same_owner(&home->admittedOwner,owner))
        home_expire_notice(home,home_diagnostic_scope(home));
    if (access != HOME_NATIVE_CAPACITY) return FALSE;
    if (home->quotaAcknowledged && (home->operation == HOME_EDGE || home->operation == HOME_CHROME)
        && home->deviceInitialized && home_ordinary_same_owner(&home->admittedOwner, owner)
        && !lstrcmpW(home->admittedOwner.device, owner->device)) return TRUE;
    cx_device_limit_notice(&capacity, TRUE, home->error, ARRAYSIZE(home->error));
    return FALSE;
}
static BOOL home_ordinary_window_ready(HOME_STATE *home, const HA_NATIVE_OWNER *owner) {
    return home_ordinary_window_ready_ex(home, owner, NULL);
}

static void home_ordinary_stop_after_withdrawal(HOME_STATE *home) {
    const HA_NATIVE_OWNER *owner = &home->admittedOwner;
    DWORD i;
    InterlockedExchange(&home->agreementWithdrawalHold, 1);
    home_run_log_revoke_all();
    for (i = 0; i < home->sessionCapacity; ++i) {
        HOME_NATIVE_SCOPE *scope = home->sessions[i].native;
        if (scope && home_ordinary_same_owner(&scope->owner, owner)
            && !lstrcmpW(scope->owner.device, owner->device)
            && !lstrcmpW(scope->owner.logicalDevice, owner->logicalDevice)) {
            InterlockedExchange(&scope->revoked, 1);
            home_run_log_revoke(home->sessions[i].runLog);
        }
    }
    if (ha_memory_only(home)) InterlockedIncrement(&home->diagnosticEpoch);
    else home_diagnostic_revoke(home);
}

/* Read the exact confirmed subject before presenting the native confirmation.
 * A stale revision, offline request, wrong receipt or cancelled dialog never
 * becomes authorization or a different device's decision. */
static BOOL home_ordinary_withdraw(HOME_STATE *home) {
    const HA_NATIVE_OWNER *owner = home_agreement_subject(home);
    WCHAR bearer[CX_HOME_API_KEY_CAP + 8] = {0};
    const WCHAR *auth = NULL;
    HA_STATUS seen = {0}, confirmed = {0};
    char epoch[17];
    BOOL success = FALSE;
    home->withdrawalConfirmed = FALSE;
    home_copy(home->error, ARRAYSIZE(home->error), L"当前没有可在本机撤回的已确认协议同意。");
    if (home->examPage || ha_cancelled(home) || !ha_device(owner->device) || !ha_device(owner->logicalDevice)
        || !ha_proof(owner->proof) || !ha_version(owner->version) || !ha_digest(owner->hash)) return FALSE;
    if (owner->deviceOnly) {
        WCHAR base[CX_HOME_ADAPTER_URL_CAP], local[CX_DEVICE_ID_CAP];
        if (!cx_ordinary_source_base(home->pendingConfig.adapterBaseUrl, base, ARRAYSIZE(base))
            || CompareStringOrdinal(owner->base, -1, base, -1, FALSE) != CSTR_EQUAL) return FALSE;
        if (home->deviceInitialized) home_copy(local, ARRAYSIZE(local), home->deviceId);
        else if (!ha_local_candidate(home, local, ARRAYSIZE(local))) return FALSE;
        if (lstrcmpW(owner->device, local)) return FALSE;
    } else {
        /* A legacy account-bound proof still requires its original authority. */
        if (ha_memory_only(home) || !home->deviceInitialized || !owner->key[0]
            || lstrcmpW(owner->device, home->deviceId) || !home_ordinary_config_matches(owner, &home->pendingConfig)) return FALSE;
        lstrcpyW(bearer, L"Bearer "); lstrcatW(bearer, owner->key);
        auth = bearer;
    }
    if (!ha_status_subject(owner->base, auth, owner->proof, owner->logicalDevice, &seen, NULL)
        || !seen.epoch[0] || lstrcmpA(seen.version, owner->version) || lstrcmpA(seen.hash, owner->hash)) {
        home_copy(home->error, ARRAYSIZE(home->error), L"无法在线核对本机当前协议与撤回状态，未提交。");
        goto done;
    }
    if (seen.pending) {
        home_ordinary_stop_after_withdrawal(home);
        home->withdrawalConfirmed = ha_mark_withdrawal(home, owner, HA_WITHDRAWN);
        home_copy(home->error, ARRAYSIZE(home->error), L"服务端已没有本机当前有效同意，无需再次提交撤回。");
        goto done;
    }
    if (ha_cancelled(home) || !CX_HOME_AGREEMENT_WITHDRAW_CONFIRM(home) || ha_cancelled(home)) {
        home_copy(home->error, ARRAYSIZE(home->error), L"已取消，未提交撤回。");
        goto done;
    }

    /* Stop current authorization and queued diagnostics before dispatch. Do
     * not resume because of a timeout or a stale/mismatched receipt. */
    home_ordinary_stop_after_withdrawal(home);
    if (!ha_mark_withdrawal(home, owner, HA_WITHDRAWING)) {
        home_copy(home->error, ARRAYSIZE(home->error), L"本机已停止联网功能，但无法保存撤回状态。请检查配置目录后重试。");
        goto done;
    }
    success = !ha_cancelled(home)
        && ha_submit_decision(owner->base, auth, owner->proof, owner->logicalDevice, &seen, FALSE, epoch)
        && !ha_cancelled(home)
        && ha_status_subject(owner->base, auth, owner->proof, owner->logicalDevice, &confirmed, NULL)
        && confirmed.pending && !lstrcmpA(confirmed.epoch, epoch)
        && !lstrcmpA(confirmed.version, seen.version) && !lstrcmpA(confirmed.hash, seen.hash);
    if (!success) home_copy(home->error, ARRAYSIZE(home->error),
        L"本机已停止授权，但未确认服务端撤回。请重新联网核实；程序不会自动重试。");
    else if (!ha_mark_withdrawal(home, owner, HA_WITHDRAWN)) {
        success = FALSE;
        home_copy(home->error, ARRAYSIZE(home->error), L"服务端已确认撤回，本机未能更新记录。请检查配置目录后核实。");
    }
done:
    SecureZeroMemory(bearer, sizeof(bearer));
    return success;
}

static BOOL home_ordinary_tokenless_channel_current(HOME_STATE *home, const HA_NATIVE_OWNER *owner) {
    const HA_NATIVE_OWNER *subject;
    if (!home || !owner || owner->key[0] || !home_tokenless_subject_ready(home)) return FALSE;
    subject = home_agreement_subject(home);
    return !lstrcmpW(owner->base, subject->base)
        && !lstrcmpW(owner->device, subject->device)
        && !lstrcmpW(owner->logicalDevice, subject->logicalDevice)
        && !lstrcmpW(owner->proof, subject->proof)
        && !lstrcmpA(owner->version, subject->version)
        && !lstrcmpA(owner->hash, subject->hash)
        && !lstrcmpA(owner->epoch, subject->epoch);
}

static BOOL home_ordinary_verify_channel(void *context) {
    HOME_NATIVE_SCOPE *scope = (HOME_NATIVE_SCOPE *)context;
    HOME_NATIVE_DECISION decision;
    if (InterlockedCompareExchange(&scope->revoked, 0, 0) || ha_cancelled(scope->home)
        || home_agreement_withdrawal_held(scope->home) || home_notice_changed(scope->home)) return FALSE;
    if (!scope->owner.key[0]) {
        BOOL allowed = home_ordinary_tokenless_channel_current(scope->home, &scope->owner)
            && !InterlockedCompareExchange(&scope->revoked, 0, 0) && !ha_cancelled(scope->home);
        InterlockedExchange(&scope->cacheAllowed, FALSE);
        return allowed;
    }
    decision = home_ordinary_owner_decision(&scope->owner, NULL);
    if (decision==HOME_NATIVE_STALE) home_expire_notice(scope->home,scope->generation);
    if (decision == HOME_NATIVE_DENIED || decision == HOME_NATIVE_STALE) {
        if (!InterlockedExchange(&scope->revoked, 1)) home_diagnostic_revoke(scope->home);
    }
    {
        BOOL allowed = decision == HOME_NATIVE_CURRENT
            && !InterlockedCompareExchange(&scope->revoked, 0, 0) && !ha_cancelled(scope->home)
            && !home_agreement_withdrawal_held(scope->home) && !home_notice_changed(scope->home);
        InterlockedExchange(&scope->cacheAllowed, allowed);
        return allowed;
    }
}

static BOOL home_ordinary_attach_channel(void *context, HANDLE job) {
    return cx_ordinary_channel_attach_job((CX_ORDINARY_CHANNEL *)context, job);
}

static BOOL home_ordinary_candidate(const WCHAR *device, void *context) {
    HOME_STATE *home = (HOME_STATE *)context;
    if (!home || ha_cancelled(home)) return FALSE;
    if (home_open_sessions(home) && lstrcmpW(home->admittedOwner.device, device)) {
        home_copy(home->error, ARRAYSIZE(home->error), L"请先关闭普通会话，再确认新的设备标识。");
        return FALSE;
    }
    if (!home_agreement_admit_for(home, device, &home->pendingOwner)) return FALSE;
    /* A device decision alone never authorizes a business registration.
       Validate the bearer and this exact proof before the admission POST. */
    if (home->pendingOwner.deviceOnly &&
        home_ordinary_consent_decision(&home->pendingOwner, NULL) != HOME_NATIVE_CURRENT) {
        home_copy(home->error, ARRAYSIZE(home->error), L"本机已签署用户协议，令牌验证未通过，请核对后重试。");
        return FALSE;
    }
    return TRUE;
}

/* The subject fingerprint commits to the precise origin/account/runtime ID and
 * private installation. NUL-separated UTF-16 fields are never exported. */
static BOOL home_d04_subject(const HA_NATIVE_OWNER *o, const WCHAR *instance, WCHAR out[65]) {
    WCHAR version[49], digest[65];
    const WCHAR *parts[] = {o->base,o->key,o->device,instance,o->logicalDevice,o->proof,version,digest};
    DWORD i, used = 0, total = 0;
    WCHAR *joined;
    char hash[65];
    BOOL ok;
    if (!instance || !ha_device(instance)
        || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,o->version,-1,version,ARRAYSIZE(version))
        || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,o->hash,-1,digest,ARRAYSIZE(digest))) return FALSE;
    for (i = 0; i < ARRAYSIZE(parts); ++i) total += lstrlenW(parts[i]) + 1;
    joined = (WCHAR *)HeapAlloc(GetProcessHeap(),0,total*sizeof(WCHAR));
    if (!joined) return FALSE;
    for (i = 0; i < ARRAYSIZE(parts); ++i) {
        lstrcpyW(joined+used,parts[i]); used += lstrlenW(parts[i]) + 1;
    }
    ok = cx_adapter_agreement_sha256((const BYTE *)joined,total*sizeof(WCHAR),hash)
        && MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,hash,-1,out,65) == 65;
    SecureZeroMemory(joined,total*sizeof(WCHAR)); HeapFree(GetProcessHeap(),0,joined);
    return ok;
}
/* Independently re-read verified current metadata at D04 dispatch. A mismatch
   disables only status, never an existing ordinary event or browser grant. */
static BOOL home_ordinary_d04_notice_current(const HA_NATIVE_OWNER *o, HANDLE stop) {
    HA_RECORD *r;
    HA_STATUS status = {0};
    WCHAR auth[CX_HOME_API_KEY_CAP + 8];
    BOOL reviewed = FALSE, ok;
    if (cx_or_stopped(stop) || !o || !cx_d04_provider_matches(o->base) || !o->key[0] || !ha_proof(o->proof) || !ha_device(o->logicalDevice)
        || lstrcmpA(o->version,CX_D04_VERSION) || lstrcmpA(o->hash,CX_D04_HASH) || !ha_valid_epoch(o->epoch)
        || o->epoch[0] == '0') return FALSE;
    r = (HA_RECORD *)HeapAlloc(GetProcessHeap(),HEAP_ZERO_MEMORY,sizeof(*r));
    if (!r) return FALSE;
    lstrcpyW(r->device,o->logicalDevice); lstrcpyW(r->proof,o->proof);
    lstrcpyW(auth,L"Bearer "); lstrcatW(auth,o->key);
    lstrcpyA(status.version,o->version); lstrcpyA(status.hash,o->hash);
    ok = ha_current_until(NULL,NULL,o->base,auth,r,&status,&reviewed,stop) && reviewed;
    SecureZeroMemory(auth,sizeof(auth)); ha_free_record(r);
    return ok;
}
static CX_D04_ROUTE home_d04_select(const WCHAR *device, const WCHAR *instance, void *ctx, CX_DEVICE_D04_PIN *pin) {
    HOME_STATE *home = (HOME_STATE *)ctx;
    const HA_NATIVE_OWNER *o = &home->pendingOwner;
    if (!cx_d04_provider_matches(o->base) || lstrcmpA(o->version,CX_D04_VERSION) || lstrcmpA(o->hash,CX_D04_HASH)
        || !o->d04Notice || !cx_ordinary_receipts_local_enabled(home->options->dataDir)) return CX_D04_NONE;
    if (o->d04Notice < 0 || ha_cancelled(home) || home_agreement_withdrawal_held(home) || home->examPage || home->options->noDiskWrite
        || home->pendingConfig.examTestPage || home->pendingConfig.scriptIdentity[0] || cx_script_lease_active()
        || !home_ordinary_config_matches(o,&home->pendingConfig) || !home_ordinary_config_matches(o,home->config)
        || lstrcmpW(device,o->device) || !ha_device(device) || !ha_device(o->logicalDevice) || !ha_proof(o->proof)
        || !ha_valid_epoch(o->epoch) || o->epoch[0] == '0'
        || !MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,o->epoch,-1,pin->epoch,ARRAYSIZE(pin->epoch))
        || !home_d04_subject(o,instance,pin->subject)) return CX_D04_DENY;
    return CX_D04_REQUIRED;
}
static BOOL home_d04_post(const WCHAR *device, const WCHAR *instance, const CX_DEVICE_D04_PIN *expected, const char *body, void *ctx,
    CX_ADAPTER_REPLY *reply) {
    HOME_STATE *home = (HOME_STATE *)ctx;
    const HA_NATIVE_OWNER *o = &home->pendingOwner;
    HA_STATUS status = {0};
    CX_DEVICE_D04_PIN current = {0};
    WCHAR auth[CX_HOME_API_KEY_CAP + 8];
    BOOL ok;
    LONG fence = home_diagnostic_epoch(home);
    if (home_d04_select(device,instance,ctx,&current) != CX_D04_REQUIRED
        || lstrcmpW(current.subject,expected->subject) || lstrcmpW(current.epoch,expected->epoch)) return FALSE;
    lstrcpyW(auth,L"Bearer "); lstrcatW(auth,o->key);
    ok = ha_status_subject(o->base,auth,o->proof,o->logicalDevice,&status,NULL) && !status.pending
        && !lstrcmpA(status.version,CX_D04_VERSION) && !lstrcmpA(status.hash,CX_D04_HASH) && !lstrcmpA(status.epoch,o->epoch)
        && home_ordinary_d04_notice_current(o, NULL)
        && !ha_cancelled(home) && !home_agreement_withdrawal_held(home) && fence == home_diagnostic_epoch(home)
        && cx_ordinary_receipts_local_enabled(home->options->dataDir)
        && CX_HOME_AGREEMENT_REQUEST(o->base,L"POST",CX_D04_ADMISSION_PATH,auth,o->proof,body,4096,reply)
        && !ha_cancelled(home) && !home_agreement_withdrawal_held(home) && fence == home_diagnostic_epoch(home)
        && cx_ordinary_receipts_local_enabled(home->options->dataDir);
    SecureZeroMemory(auth,sizeof(auth));
    return ok;
}
static const CX_DEVICE_D04_OPS home_d04_ops = {home_d04_select,home_d04_post};

static BOOL home_ordinary_device_admit(HOME_STATE *home) {
    WCHAR base[CX_HOME_ADAPTER_URL_CAP], path[CX_HOME_EXTENSION_PATH_CAP], id[CX_DEVICE_ID_CAP], error[256];
    const CX_HOME_CONFIG *cfg = &home->pendingConfig;
    BOOL justAccepted = FALSE, transient = FALSE;
    home->admitNetworkError = FALSE;
    if (home->examPage || cfg->examTestPage || cfg->scriptIdentity[0] || cx_script_lease_active()
        || ha_memory_only(home) || !cfg->apiKey[0] || !cx_ordinary_source_base(cfg->adapterBaseUrl, base, ARRAYSIZE(base))
        || (CompareStringOrdinal(base, 7, L"http://", 7, TRUE) == CSTR_EQUAL && !cx_ordinary_personal_token(cfg->apiKey))
        || !home_device_config_path(home, path, ARRAYSIZE(path))) {
        home_copy(home->error, ARRAYSIZE(home->error), L"普通会话需要可写配置、有效服务地址、个人访问令牌和当前协议签收。");
        return FALSE;
    }
    if (lstrcmpW(cfg->adapterBaseUrl, home->config->adapterBaseUrl)
        || lstrcmpW(cfg->apiKey, home->config->apiKey)
        || (home->admittedOwner.key[0] && !home_ordinary_config_matches(&home->admittedOwner, cfg))) {
        home_copy(home->error, ARRAYSIZE(home->error), L"请先关闭会话，再到「服务与令牌」中核对设置。");
        return FALSE;
    }
    error[0] = id[0] = 0;
    if (home->admittedOwner.key[0]) home_copy(id, ARRAYSIZE(id), home->admittedOwner.device);
    else (void)cx_device_host_confirmed(path, base, cfg->apiKey, id, ARRAYSIZE(id));
    if (id[0]) {
        /* A recorded device may have been revoked. Revalidate rather than POST
           on startup/launch: reopening the EXE must not restore a removed slot. */
        if (!home_agreement_admit_decision(home, id, &home->pendingOwner, &justAccepted)
            || !home_ordinary_window_ready_ex(home, &home->pendingOwner, &transient)) {
            if (transient && !ha_cancelled(home)) home->admitNetworkError = TRUE;
            if (home->admitNetworkError && !ha_cancelled(home))
                home_copy(home->error, ARRAYSIZE(home->error), L"网络错误：暂时无法连接题库服务，请检查网络后重试。");
            else if (!home->error[0])
                home_copy(home->error, ARRAYSIZE(home->error), L"当前设备没有有效绑定或授权。");
            /* Keep only a freshly verified device decision available for
               withdrawal if the independent access check failed. */
            if (!home->pendingOwner.deviceOnly) SecureZeroMemory(&home->pendingOwner, sizeof(home->pendingOwner));
            return FALSE;
        }
        home->pendingOwner.d04Bound = cx_d04_provider_matches(base)
            && cx_device_host_d04_restore(path,base,cfg->apiKey,id,&home_d04_ops,home,justAccepted,home->operation != HOME_ORDINARY_ADMIT);
        home->pendingAdmitted = TRUE;
        return TRUE;
    }
    /* A first startup uses the same explicit decision callback as a new
       session. The admission request is issued only after it succeeds. */
    if (!cx_device_host_admit(path, base, cfg->apiKey, CX_DEVICE_HOST_ORDINARY, FALSE, 8000,
        home_ordinary_candidate, home, &home_d04_ops, id, ARRAYSIZE(id), error, ARRAYSIZE(error))
        || lstrcmpW(id, home->pendingOwner.device) || ha_cancelled(home)) {
        if (!home->error[0]) home_copy(home->error, ARRAYSIZE(home->error),
            error[0] ? error : L"普通设备登记未确认，未启动浏览器。");
        if (!home->pendingOwner.deviceOnly) SecureZeroMemory(&home->pendingOwner, sizeof(home->pendingOwner));
        return FALSE;
    }
    home->pendingOwner.d04Bound = cx_d04_provider_matches(base)
            && cx_device_host_d04_restore(path,base,cfg->apiKey,id,&home_d04_ops,home,FALSE,FALSE);
    home->pendingAdmitted = TRUE;
    return TRUE;
}
