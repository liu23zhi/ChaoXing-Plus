#ifndef CX_ORDINARY_QUESTION_CACHE_H
#define CX_ORDINARY_QUESTION_CACHE_H
#include <windows.h>

/* Only a versioned, authenticated ciphertext can leave the extension worker.
   Neither its location nor the service/credential binding is caller-selectable. */
#define CX_QC_MAX (768UL * 1024)
#define CX_QC_PACKET_MAX (CX_QC_MAX + 160)
#define CX_QC_REVISION 64
#define CX_QC_EMPTY "0000000000000000000000000000000000000000000000000000000000000000"

typedef struct CX_QUESTION_CACHE {
    DWORD length;
    char revision[CX_QC_REVISION + 1];
    char payload[CX_QC_MAX + 1];
} CX_QUESTION_CACHE;
typedef BOOL (*CX_ORDINARY_CACHE)(void *context, const CX_QUESTION_CACHE *request, CX_QUESTION_CACHE *reply);

/* Empty payload is a conditional read. Nonempty is a compare-and-swap
   against a content digest, with a fresh encryption nonce for every write. */
static BOOL cx_qc_valid(const CX_QUESTION_CACHE *m) {
    DWORD i;
    if (!m || m->length > CX_QC_MAX || m->revision[CX_QC_REVISION] ||
        (m->length && (m->length < 40 || m->length % 4 == 1))) return FALSE;
    for (i = 0; i < CX_QC_REVISION; ++i) {
        char c = m->revision[i];
        if ((c < '0' || c > '9') && (c < 'a' || c > 'f')) return FALSE;
    }
    for (i = 0; i < m->length; ++i) {
        char c = m->payload[i];
        if ((c < 'a' || c > 'z') && (c < 'A' || c > 'Z') && (c < '0' || c > '9') && c != '-' && c != '_')
            return FALSE;
    }
    return TRUE;
}
#endif
