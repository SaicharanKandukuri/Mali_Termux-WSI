/* malibridge.dll built as ARM64X (for x86-64 programs). The unix call goes through Wine's own winecrt0, because
 * ARM64EC code needs a special dispatcher that bridge_pe.c does not handle. */
#include <windows.h>
#include <winternl.h>
#include "wine/unixlib.h"

/* Own entry point: the bridge is linked with -nostdlib, so no CRT startup is wanted. */
BOOL WINAPI DllMainCRTStartup(HINSTANCE inst, DWORD reason, LPVOID reserved) { return TRUE; }

__declspec(dllexport) LONG WINAPI mali_call(unsigned int code, void* args) {
    static LONG state = 1;                      /* 1 = not initialised, 0 = ok, < 0 = failed */
    if (state == 1) state = __wine_init_unix_call();
    return state ? state : WINE_UNIX_CALL(code, args);
}
