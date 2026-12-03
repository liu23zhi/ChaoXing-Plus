/* Optional native-export test build only: bind the real browser UUID
   generator without changing the deterministic default receipt fixture. */
#ifndef CX_OWNED_NATIVE_BROWSER_EXPORT
#error This source is only for the owned native-browser receipt export fixture.
#endif
#define cx_device_uuid_v4 owned_receipts_product_uuid_v4
#include "../device-quota.c"
