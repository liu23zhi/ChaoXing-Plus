/* Compile the real native quota/identity code with only its I/O boundary
   substituted. Never include this translation unit in a product build. */
#ifndef CX_OWNED_COLD_HOST_LIFECYCLE
#error This translation unit is only for the owned cold-host fixture.
#endif
#define cx_adapter_request owned_cold_host_adapter_request
#include "../device-quota.c"
