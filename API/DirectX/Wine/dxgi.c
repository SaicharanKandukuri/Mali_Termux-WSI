/* dxgi.dll: factory and adapter only (enough to identify the GPU). No outputs, no swap chains yet. */
#define COBJMACROS
#include <windows.h>
#include <dxgi.h>
#include <stdio.h>
#include "bridge.h"

__declspec(dllimport) LONG WINAPI mali_call(unsigned int code, void* args);

typedef struct { IDXGIFactory1 iface; LONG ref; HWND window; } Factory;
typedef struct { IDXGIAdapter1 iface; LONG ref; Factory* parent; struct mali_adapter_info info; } Adapter;
static const IDXGIAdapter1Vtbl adapter_vtbl;

/* ---- factory ---- */
static HRESULT WINAPI f_QueryInterface(IDXGIFactory1* t, REFIID id, void** out) {
    if (!out) return E_POINTER;
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_IDXGIObject) ||
        IsEqualGUID(id, &IID_IDXGIFactory) || IsEqualGUID(id, &IID_IDXGIFactory1)) {
        *out = t; IDXGIFactory1_AddRef(t); return S_OK;
    }
    *out = NULL; return E_NOINTERFACE;
}
static ULONG WINAPI f_AddRef(IDXGIFactory1* t) { return InterlockedIncrement(&((Factory*)t)->ref); }
static ULONG WINAPI f_Release(IDXGIFactory1* t) {
    ULONG r = InterlockedDecrement(&((Factory*)t)->ref);
    if (!r) HeapFree(GetProcessHeap(), 0, t);
    return r;
}
static HRESULT WINAPI f_SetPrivateData(IDXGIFactory1* t, REFGUID g, UINT n, const void* d) { return E_NOTIMPL; }
static HRESULT WINAPI f_SetPrivateDataInterface(IDXGIFactory1* t, REFGUID g, const IUnknown* u) { return E_NOTIMPL; }
static HRESULT WINAPI f_GetPrivateData(IDXGIFactory1* t, REFGUID g, UINT* n, void* d) { return DXGI_ERROR_NOT_FOUND; }
static HRESULT WINAPI f_GetParent(IDXGIFactory1* t, REFIID id, void** p) { if (p) *p = NULL; return E_NOINTERFACE; }

static HRESULT WINAPI f_EnumAdapters1(IDXGIFactory1* t, UINT index, IDXGIAdapter1** out) {
    if (!out) return DXGI_ERROR_INVALID_CALL;
    *out = NULL;
    if (index) return DXGI_ERROR_NOT_FOUND;
    Adapter* a = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *a);
    if (!a) return E_OUTOFMEMORY;
    LONG st = mali_call(MALI_CALL_ADAPTER_INFO, &a->info);
    if (st) {
        fprintf(stderr, "[mali-dxgi] adapter query failed, status 0x%08lX\n", (unsigned long)st);
        HeapFree(GetProcessHeap(), 0, a);
        return DXGI_ERROR_UNSUPPORTED;
    }
    a->iface.lpVtbl = (IDXGIAdapter1Vtbl*)&adapter_vtbl;
    a->ref = 1; a->parent = (Factory*)t; IDXGIFactory1_AddRef(t);
    *out = &a->iface;
    return S_OK;
}
static HRESULT WINAPI f_EnumAdapters(IDXGIFactory1* t, UINT i, IDXGIAdapter** out) { return f_EnumAdapters1(t, i, (IDXGIAdapter1**)out); }
static HRESULT WINAPI f_MakeWindowAssociation(IDXGIFactory1* t, HWND w, UINT flags) { ((Factory*)t)->window = w; return S_OK; }
static HRESULT WINAPI f_GetWindowAssociation(IDXGIFactory1* t, HWND* w) { if (!w) return DXGI_ERROR_INVALID_CALL; *w = ((Factory*)t)->window; return S_OK; }
static HRESULT WINAPI f_CreateSwapChain(IDXGIFactory1* t, IUnknown* d, DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** out) { if (out) *out = NULL; return DXGI_ERROR_UNSUPPORTED; }
static HRESULT WINAPI f_CreateSoftwareAdapter(IDXGIFactory1* t, HMODULE m, IDXGIAdapter** out) { if (out) *out = NULL; return DXGI_ERROR_UNSUPPORTED; }
static BOOL WINAPI f_IsCurrent(IDXGIFactory1* t) { return TRUE; }

static const IDXGIFactory1Vtbl factory_vtbl = {
    f_QueryInterface, f_AddRef, f_Release, f_SetPrivateData, f_SetPrivateDataInterface, f_GetPrivateData, f_GetParent,
    f_EnumAdapters, f_MakeWindowAssociation, f_GetWindowAssociation, f_CreateSwapChain, f_CreateSoftwareAdapter,
    f_EnumAdapters1, f_IsCurrent
};

/* ---- adapter ---- */
static HRESULT WINAPI a_QueryInterface(IDXGIAdapter1* t, REFIID id, void** out) {
    if (!out) return E_POINTER;
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_IDXGIObject) ||
        IsEqualGUID(id, &IID_IDXGIAdapter) || IsEqualGUID(id, &IID_IDXGIAdapter1)) {
        *out = t; IDXGIAdapter1_AddRef(t); return S_OK;
    }
    *out = NULL; return E_NOINTERFACE;
}
static ULONG WINAPI a_AddRef(IDXGIAdapter1* t) { return InterlockedIncrement(&((Adapter*)t)->ref); }
static ULONG WINAPI a_Release(IDXGIAdapter1* t) {
    Adapter* a = (Adapter*)t;
    ULONG r = InterlockedDecrement(&a->ref);
    if (!r) { IDXGIFactory1_Release(&a->parent->iface); HeapFree(GetProcessHeap(), 0, a); }
    return r;
}
static HRESULT WINAPI a_SetPrivateData(IDXGIAdapter1* t, REFGUID g, UINT n, const void* d) { return E_NOTIMPL; }
static HRESULT WINAPI a_SetPrivateDataInterface(IDXGIAdapter1* t, REFGUID g, const IUnknown* u) { return E_NOTIMPL; }
static HRESULT WINAPI a_GetPrivateData(IDXGIAdapter1* t, REFGUID g, UINT* n, void* d) { return DXGI_ERROR_NOT_FOUND; }
static HRESULT WINAPI a_GetParent(IDXGIAdapter1* t, REFIID id, void** p) { return f_QueryInterface(&((Adapter*)t)->parent->iface, id, p); }
static HRESULT WINAPI a_EnumOutputs(IDXGIAdapter1* t, UINT i, IDXGIOutput** out) { if (out) *out = NULL; return DXGI_ERROR_NOT_FOUND; }
static HRESULT WINAPI a_GetDesc1(IDXGIAdapter1* t, DXGI_ADAPTER_DESC1* d) {
    const struct mali_adapter_info* i = &((Adapter*)t)->info;
    if (!d) return E_INVALIDARG;
    ZeroMemory(d, sizeof *d);
    for (int n = 0; n < 127 && i->name[n]; n++) d->Description[n] = (unsigned char)i->name[n];
    d->VendorId = i->vendor_id; d->DeviceId = i->device_id; d->Revision = i->revision;
    d->DedicatedVideoMemory = (SIZE_T)i->dedicated_video_memory;
    d->SharedSystemMemory = (SIZE_T)i->shared_system_memory;
    d->AdapterLuid.LowPart = 1;
    return S_OK;
}
static HRESULT WINAPI a_GetDesc(IDXGIAdapter1* t, DXGI_ADAPTER_DESC* d) {
    DXGI_ADAPTER_DESC1 d1;
    if (!d) return E_INVALIDARG;
    a_GetDesc1(t, &d1);
    CopyMemory(d, &d1, sizeof *d);          /* DESC1 = DESC + Flags */
    return S_OK;
}
static HRESULT WINAPI a_CheckInterfaceSupport(IDXGIAdapter1* t, REFGUID g, LARGE_INTEGER* v) {
    static const GUID d3d10_device = { 0x9b7e4c0f, 0x342c, 0x4106, { 0xa1, 0x9f, 0x4f, 0x27, 0x04, 0xf6, 0x89, 0xf0 } };
    if (!IsEqualGUID(g, &d3d10_device)) return DXGI_ERROR_UNSUPPORTED;
    if (v) v->QuadPart = 0;
    return S_OK;
}

static const IDXGIAdapter1Vtbl adapter_vtbl = {
    a_QueryInterface, a_AddRef, a_Release, a_SetPrivateData, a_SetPrivateDataInterface, a_GetPrivateData, a_GetParent,
    a_EnumOutputs, a_GetDesc, a_CheckInterfaceSupport, a_GetDesc1
};

/* ---- exports (dxgi.def) ---- */
HRESULT WINAPI CreateDXGIFactory1(REFIID id, void** out) {
    if (!out) return E_POINTER;
    *out = NULL;
    Factory* f = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *f);
    if (!f) return E_OUTOFMEMORY;
    f->iface.lpVtbl = (IDXGIFactory1Vtbl*)&factory_vtbl;
    f->ref = 1;
    HRESULT hr = f_QueryInterface(&f->iface, id, out);
    f_Release(&f->iface);
    return hr;
}
HRESULT WINAPI CreateDXGIFactory(REFIID id, void** out) { return CreateDXGIFactory1(id, out); }

/* ---- entry points that Wine's own d3d11.dll / d3d12.dll call ---- */
/* Without an export, the call aborts the whole program. We have no D3D11, so say so. */
HRESULT WINAPI DXGID3D10CreateDevice(HMODULE d3d10core, IDXGIFactory* factory, IDXGIAdapter* adapter, UINT flags,
                                     const void* levels, UINT level_count, void** device) {
    if (device) *device = NULL;
    return DXGI_ERROR_UNSUPPORTED;
}
HRESULT WINAPI DXGID3D10RegisterLayers(const void* layers, UINT count) { return S_OK; }
HRESULT WINAPI CreateDXGIFactory2(UINT flags, REFIID id, void** out) { return CreateDXGIFactory1(id, out); }
