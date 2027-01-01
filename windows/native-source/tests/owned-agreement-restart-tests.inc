/* Recreate the home with a fresh state and only the preceding DPAPI file.
   None of the provider callbacks may run until an explicit user operation. */
static HOME_STATE *restart_agreement_home(void) {
    unsigned int before = fixtureRequests;
    HOME_STATE *state = make_home();
    state->ordinaryLayout = TRUE;
    ha_restore_local(state);
    check(before == fixtureRequests && !state->worker && !state->deviceInitialized &&
        !state->admittedOwner.key[0] && !state->pendingAdmitted && !home_ordinary_ready(state),
        "cold local lookup cannot contact the provider, admit a device or unlock online actions");
    state->operation = HOME_AGREEMENT_REVIEW;
    state->pendingConfig = shared;
    return state;
}

/* Write the exact legacy encrypted record size. Its presence means a body
   was read, not that it was accepted. */
static BOOL restart_write_legacy(const HA_WORK *scope, HA_RECORD *r) {
    HMODULE crypt = LoadLibraryW(L"crypt32.dll");
    HA_PROTECT protect = crypt ? (HA_PROTECT)GetProcAddress(crypt, "CryptProtectData") : NULL;
    DATA_BLOB input = { (DWORD)FIELD_OFFSET(HA_RECORD, decision), (BYTE *)r };
    DATA_BLOB entropy = { 128, (BYTE *)scope->scope }, cipher = {0};
    DWORD written;
    HANDLE file;
    BOOL ok = FALSE;
    r->format = HA_FORMAT_V1;
    if (protect && protect(&input, NULL, &entropy, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &cipher)) {
        file = CreateFileW(scope->deviceCache, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (file != INVALID_HANDLE_VALUE) {
            ok = WriteFile(file, cipher.pbData, cipher.cbData, &written, NULL) && written == cipher.cbData;
            CloseHandle(file);
        }
        LocalFree(cipher.pbData);
    }
    if (crypt) FreeLibrary(crypt);
    return ok;
}

static void owned_agreement_restart_tests(void) {
    static const WCHAR service[] = L"https://restart.fixture.invalid/sub/";
    WCHAR temp[MAX_PATH + 1], dir[MAX_PATH + 1], seed[CX_OPTIONS_PATH_CAP];
    HA_WORK *scope = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*scope));
    HA_RECORD *r = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(*r));
    HOME_STATE *state;
    int oldSubmits = submits, oldEnrolled = enrolls, oldPrompts = prompts, oldViews = readonlyViews;
    BOOL exists;
    HANDLE file;
    if (!scope || !r || !GetTempPathW(ARRAYSIZE(temp), temp) ||
        !GetTempFileNameW(temp, L"rst", 0, dir) || !DeleteFileW(dir) || !CreateDirectoryW(dir, NULL)) ExitProcess(11);
    cx_options_init(&testOptions);
    testOptions.dataDirSet = testOptions.configPathSet = TRUE;
    lstrcpyW(testOptions.dataDir, dir);
    lstrcpyW(testOptions.configPath, L"startup-only.json");
    wsprintfW(seed, L"%s\\device\\identity.json.device-agreement-id", dir);
    cx_home_config_init(&shared);
    lstrcpyW(shared.adapterBaseUrl, service);
    state = restart_agreement_home();
    check(home_guide_on_start(state) && GetFileAttributesW(seed) == INVALID_FILE_ATTRIBUTES,
        "a fresh installation offers the guide without creating an agreement identity");
    approve = FALSE;
    check(!home_review_agreement(state) && submits == oldSubmits && prompts == oldPrompts + 1,
        "closing the reader never creates a signature");
    free_home(state);

    state = restart_agreement_home();
    check(!home_signed_here(state) && home_guide_on_start(state), "cached unsigned text still offers first signing");
    approve = TRUE;
    if (!home_review_agreement(state) || !ha_scope(scope, service, state->pendingOwner.device)
        || !ha_path(state, scope->scope, "device", scope->deviceCache)) ExitProcess(12);
    check(state->pendingOwner.deviceOnly && !state->pendingOwner.key[0] && submits == oldSubmits + 1,
        "a matching anonymous receipt is saved only after an explicit decision");
    free_home(state);

    state = restart_agreement_home();
    check(state->localSignature && home_signed_here(state) && !home_guide_on_start(state) && !state->agreementOwner.key[0],
        "a signed cold profile without a token never asks to sign again");
    home_guide_open(state);
    check(state->guide && state->guideStep == 2 && IsWindowEnabled(GetDlgItem(state->guide, HOME_GUIDE_INPUT)),
        "manual guide starts at the token step after local restoration");
    if (state->guide) SendMessageW(state->guide, WM_CLOSE, 0, 0);
    free_home(state);
    lstrcpyW(shared.apiKey, L"tk_synthetic");
    state = restart_agreement_home();
    check(home_signed_here(state) && !home_guide_on_start(state) && !state->agreementOwner.key[0] &&
        !state->deviceInitialized && !state->admittedOwner.key[0],
        "preconfigured token is neither submitted nor installed as an admitted owner on startup");
    offline = TRUE;
    check(!home_review_agreement(state) && !state->pendingOwner.deviceOnly && readonlyViews == oldViews + 1,
        "manual offline review cannot issue a live grant");
    offline = FALSE;
    free_home(state);
    SecureZeroMemory(shared.apiKey, sizeof(shared.apiKey));
    lstrcpyW(shared.adapterBaseUrl, L"https://other.fixture.invalid/");
    state = restart_agreement_home();
    check(!home_signed_here(state) && home_guide_on_start(state), "another provider never inherits a local signature");
    free_home(state);
    lstrcpyW(shared.adapterBaseUrl, service);
    state = restart_agreement_home();
    check(home_signed_here(state), "an offline check did not erase a previous verified signature");
    CopyMemory(&state->admittedOwner, &state->agreementOwner, sizeof(state->admittedOwner));
    SecureZeroMemory(&state->agreementOwner, sizeof(state->agreementOwner));
    check(!home_signed_here(state), "an invalidated business owner cannot replace a missing local signature");
    if (!ha_load(scope->deviceCache, scope->scope, r, &exists) || !exists || !restart_write_legacy(scope, r)) ExitProcess(13);
    free_home(state);

    state = restart_agreement_home();
    check(state->agreementNeedsCheck && !home_signed_here(state) && !home_guide_on_start(state),
        "legacy cache without a decision is unverified, not a fabricated signature or a refusal");
    check(home_review_agreement(state) && submits == oldSubmits + 1 && enrolls == oldEnrolled + 1,
        "explicit review upgrades the same proof without enrollment or duplicate consent");
    free_home(state);
    state = restart_agreement_home();
    withdrawApprove = TRUE;
    unknownConsent = TRUE;
    check(!home_ordinary_withdraw(state) && home_agreement_withdrawal_held(state),
        "a lost withdrawal response leaves the local stop active");
    unknownConsent = FALSE;
    free_home(state);
    state = restart_agreement_home();
    check(!home_signed_here(state) && home_agreement_withdrawal_held(state) &&
        !home_guide_on_start(state) && state->agreementOwner.epoch[0],
        "unconfirmed withdrawal survives restart and retains the explicit retry subject");
    check(home_ordinary_withdraw(state), "explicit withdrawal retry can confirm the same device");
    free_home(state);
    state = restart_agreement_home();
    check(!home_signed_here(state) && home_agreement_withdrawal_held(state) &&
        home_guide_on_start(state) && !state->agreementOwner.epoch[0],
        "after confirmed withdrawal the guide offers a new choice without a provider request");
    check(home_review_agreement(state) && !home_agreement_withdrawal_held(state),
        "explicit re-signing after a confirmed withdrawal restores a durable receipt");
    free_home(state);
    state = restart_agreement_home();
    check(home_signed_here(state) && !home_guide_on_start(state), "the newer decision is restored on restart");
    /* Model a lost acknowledgement after the provider committed the action. */
    unknownConsent = TRUE;
    check(!home_ordinary_withdraw(state), "an unconfirmed withdrawal cannot be mistaken for a receipt");
    unknownConsent = FALSE;
    {
        PROJECT_PROOF *subject = fixture_current_proof(&state->agreementOwner);
        int sent = submits;
        if (!subject) ExitProcess(15);
        ++subject->epoch; subject->accepted = 0;
        free_home(state);
        state = restart_agreement_home();
        check(!home_ordinary_withdraw(state) && state->withdrawalConfirmed && submits == sent,
            "an explicit retry recognizes a committed withdrawal without submitting a duplicate");
    }
    free_home(state);
    state = restart_agreement_home();
    check(home_guide_on_start(state) && home_agreement_withdrawal_held(state) && !home_signed_here(state),
        "a resolved withdrawal remains stopped after another restart");
    free_home(state);
    file = CreateFileW(scope->deviceCache, GENERIC_WRITE, 0, NULL, TRUNCATE_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (file == INVALID_HANDLE_VALUE) ExitProcess(14);
    CloseHandle(file);
    state = restart_agreement_home();
    check(state->agreementNeedsCheck && !home_signed_here(state) && !home_guide_on_start(state),
        "a damaged encrypted record requires an explicit check and grants no access");
    free_home(state);
    DeleteFileW(scope->deviceCache); DeleteFileW(seed);
    wsprintfW(seed, L"%s\\device", dir); RemoveDirectoryW(seed);
    wsprintfW(seed, L"%s\\agreements", dir); RemoveDirectoryW(seed);
    check(RemoveDirectoryW(dir), "cold restart uses only device and agreements under the explicit data root");
    ha_free_record(r); HeapFree(GetProcessHeap(), 0, scope);
}
