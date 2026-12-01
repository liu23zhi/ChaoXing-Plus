/* Two x86 processes, one ordinary profile. Build this driver against each
 * revision's original device-quota/config-store/json and its owned transport.
 * Only seed and verify below are entry points; the broader suite is not run.
 * This tests device-level compatibility, not delivery of a signed CRX or HTTPS.
 */
#define main unused_device_admission_suite
#include "tests/owned-device-admission-tests.c"
#undef main

#ifndef CX_DEVICE_HOST_CONSENT_REQUIRED
#error This fixture needs real candidate-scoped ordinary admission.
#endif

/* The persisted model is independent of the profile under test. Capture the
 * old transport's observed count and device, never infer either from config. */
typedef struct { DWORD slots; WCHAR device[CX_DEVICE_ID_CAP]; } SLOT;
static const WCHAR slotPath[] = L"ordinary-modeled-slot.bin";

static BOOL transferSlot(SLOT *slot, BOOL write) {
    HANDLE h = CreateFileW(slotPath, write ? GENERIC_WRITE : GENERIC_READ, 0, NULL,
        write ? CREATE_NEW : OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    DWORD bytes = 0;
    BOOL ok;
    if (h == INVALID_HANDLE_VALUE) return FALSE;
    ok = write ? WriteFile(h, slot, sizeof(*slot), &bytes, NULL) :
        (GetFileSize(h, NULL) == sizeof(*slot) && ReadFile(h, slot, sizeof(*slot), &bytes, NULL));
    return CloseHandle(h) && ok && bytes == sizeof(*slot);
}

#ifndef CX_DEVICE_HOST_D04
static int seed(void) {
    WCHAR published[CX_DEVICE_ID_CAP], confirmed[CX_DEVICE_ID_CAP];
    SLOT slot = {0};
    char unadmitted[8192];
    /* A dirty directory is not a clean upgrade scenario. Never overwrite it. */
    CHECK(GetFileAttributesW(fixturePath) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
    CHECK(GetFileAttributesW(slotPath) == INVALID_FILE_ATTRIBUTES && GetLastError() == ERROR_FILE_NOT_FOUND);
    CHECK(writeFixture(neverAdmitted) && readFixture(unadmitted, sizeof(unadmitted)) &&
        !strcmp(unadmitted, neverAdmitted));
    phase(ACCEPT);
    consentMode = CONSENT_EACH_FIXTURE_CANDIDATE;
    CHECK(admit(resource, fixtureKey, FALSE, FALSE, published));
    CHECK(consentChecks == 1 && !lstrcmpW(checkedCandidate, published));
    CHECK(requests == 1 && committed == 1 && !lstrcmpW(remoteDevice, published));
    CHECK(cx_device_host_confirmed(fixturePath, resource, fixtureKey, confirmed, ARRAYSIZE(confirmed)) &&
        !lstrcmpW(confirmed, published) && checkConfig(published, FALSE));
    slot.slots = committed;
    lstrcpyW(slot.device, remoteDevice);
    CHECK(transferSlot(&slot, TRUE));
    puts("old ordinary: explicit fixture consent=1 admission_posts=1 confirmed=1 modeled_slots=1");
    return 0;
}
#else
static unsigned selections, servicePosts;

/* Offer a valid fake service choice if consulted. An unlinked marker should
 * short-circuit before either callback, even when renewal would be allowed. */
static CX_D04_ROUTE offerService(const WCHAR *id, const WCHAR *instance, void *ctx, CX_DEVICE_D04_PIN *pin) {
    unsigned i;
    (void)id; (void)instance; (void)ctx;
    ++selections;
    for (i = 0; i < 64; ++i) pin->subject[i] = L'a';
    pin->subject[64] = 0;
    lstrcpyW(pin->epoch, L"2");
    return CX_D04_REQUIRED;
}
static BOOL refuseServicePost(const WCHAR *id, const WCHAR *instance, const CX_DEVICE_D04_PIN *pin,
    const char *json, void *ctx, CX_ADAPTER_REPLY *reply) {
    (void)id; (void)instance; (void)pin; (void)json; (void)ctx; (void)reply;
    ++servicePosts;
    return FALSE;
}

static int verify(void) {
    static const CX_DEVICE_D04_OPS service = {offerService, refuseServicePost};
    WCHAR confirmed[CX_DEVICE_ID_CAP];
    char before[8192] = {0}, after[8192] = {0};
    SLOT slot = {0}, reopened = {0};
    CHECK(transferSlot(&slot, FALSE) && slot.slots == 1 && slot.device[0] &&
        slot.device[ARRAYSIZE(slot.device) - 1] == 0);
    phase(ACCEPT);
    lstrcpyW(remoteDevice, slot.device);
    committed = slot.slots;
    CHECK(readFixture(before, sizeof(before)) && checkConfig(slot.device, FALSE));
    CHECK(cx_device_host_confirmed(fixturePath, resource, fixtureKey, confirmed, ARRAYSIZE(confirmed)) &&
        !lstrcmpW(confirmed, slot.device));
    CHECK(!cx_device_host_d04_restore(fixturePath, resource, fixtureKey, confirmed, &service, NULL, FALSE, FALSE));
    CHECK(!cx_device_host_d04_restore(fixturePath, resource, fixtureKey, confirmed, &service, NULL, TRUE, TRUE));
    CHECK(requests == 0 && selections == 0 && servicePosts == 0 && committed == 1 &&
        !lstrcmpW(remoteDevice, slot.device));
    CHECK(readFixture(after, sizeof(after)) && !memcmp(before, after, sizeof(after)) &&
        checkConfig(slot.device, FALSE) && transferSlot(&reopened, FALSE) && !memcmp(&slot, &reopened, sizeof(slot)));
    puts("new ordinary: same_confirmed_id=1 D04_selected=0 D04_restored=0 D04_posts=0 ordinary_posts=0 modeled_slots=1");
    puts("boundary: device-level compatibility; no HTTPS transport, signed CRX installation, or browser upgrade tested");
    return 0;
}
#endif

int main(int argc, char **argv) {
#ifndef CX_DEVICE_HOST_D04
    CHECK(argc == 2 && !strcmp(argv[1], "seed"));
    return seed();
#else
    CHECK(argc == 2 && !strcmp(argv[1], "verify"));
    return verify();
#endif
}
