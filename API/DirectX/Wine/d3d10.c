/* d3d10.dll: device creation and capability queries. Resources, shaders and drawing are stubs for now. */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include "bridge.h"

__declspec(dllimport) LONG WINAPI mali_call(unsigned int code, void* args);

typedef struct { ID3D10Device iface; LONG ref; UINT flags; struct mali_format_caps caps; } Device;

static HRESULT WINAPI d_QueryInterface(ID3D10Device* t, REFIID id, void** out) {
    if (!out) return E_POINTER;
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_ID3D10Device)) {
        *out = t; InterlockedIncrement(&((Device*)t)->ref); return S_OK;
    }
    *out = NULL; return E_NOINTERFACE;
}
static ULONG WINAPI d_AddRef(ID3D10Device* t) { return InterlockedIncrement(&((Device*)t)->ref); }
static ULONG WINAPI d_Release(ID3D10Device* t) {
    ULONG r = InterlockedDecrement(&((Device*)t)->ref);
    if (!r) HeapFree(GetProcessHeap(), 0, t);
    return r;
}
static HRESULT WINAPI d_CheckFormatSupport(ID3D10Device* t, DXGI_FORMAT f, UINT* support) {
    if (!support) return E_INVALIDARG;
    *support = (unsigned)f < MALI_FORMATS ? ((Device*)t)->caps.support[f] : 0;
    return *support ? S_OK : E_FAIL;
}
static HRESULT WINAPI d_CheckMultisampleQualityLevels(ID3D10Device* t, DXGI_FORMAT f, UINT samples, UINT* levels) {
    const Device* d = (Device*)t;
    if (!levels) return E_INVALIDARG;
    *levels = 0;
    if (!samples || samples > 32) return E_INVALIDARG;
    if ((unsigned)f >= MALI_FORMATS || !d->caps.support[f]) return S_OK;
    if (samples == 1) *levels = 1;
    for (int i = 0; i < 4; i++) if (samples == 2u << i) *levels = d->caps.msaa[f][i];
    return S_OK;
}
static UINT WINAPI d_GetCreationFlags(ID3D10Device* t) { return ((Device*)t)->flags; }
static HRESULT WINAPI d_GetDeviceRemovedReason(ID3D10Device* t) { return S_OK; }
static void WINAPI d_Flush(ID3D10Device* t) {}
static void WINAPI d_ClearState(ID3D10Device* t) {}

#include "d3d10_stubs.inc"

HRESULT WINAPI D3D10CreateDevice(IDXGIAdapter* adapter, D3D10_DRIVER_TYPE type, HMODULE swrast, UINT flags, UINT sdk,
                                 ID3D10Device** out) {
    if (out) *out = NULL;
    if (sdk != D3D10_SDK_VERSION) return E_INVALIDARG;
    if (type != D3D10_DRIVER_TYPE_HARDWARE || swrast) return E_INVALIDARG;   /* no REF / WARP here */
    Device* d = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *d);
    if (!d) return E_OUTOFMEMORY;
    if (mali_call(MALI_CALL_FORMAT_CAPS, &d->caps)) { HeapFree(GetProcessHeap(), 0, d); return E_FAIL; }
    if (!out) { HeapFree(GetProcessHeap(), 0, d); return S_FALSE; }
    d->iface.lpVtbl = (ID3D10DeviceVtbl*)&device_vtbl;
    d->ref = 1; d->flags = flags;
    *out = &d->iface;
    return S_OK;
}
