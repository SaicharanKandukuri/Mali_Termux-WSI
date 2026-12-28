/* malibridge.dll: a Wine builtin with its own name, so no Wine DLL has to be replaced. */
#include <windows.h>
#include <winternl.h>
#include <stdint.h>

extern IMAGE_DOS_HEADER __ImageBase;
typedef LONG (WINAPI *dispatcher_t)(uint64_t handle, unsigned int code, void* args);
typedef LONG (NTAPI *query_t)(HANDLE, const void*, int, void*, SIZE_T, SIZE_T*);

__declspec(dllexport) LONG WINAPI mali_call(unsigned int code, void* args) {
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    dispatcher_t* disp = (dispatcher_t*)(void*)GetProcAddress(nt, "__wine_unix_call_dispatcher");
    query_t query = (query_t)(void*)GetProcAddress(nt, "NtQueryVirtualMemory");
    uint64_t handle = 0;
    if (!disp || !query) return (LONG)0xC0000001;
    LONG st = query(GetCurrentProcess(), &__ImageBase, 1000 /* MemoryWineUnixFuncs */, &handle, sizeof handle, NULL);
    return st ? st : (*disp)(handle, code, args);
}
