/* Windowed swap chain: the back buffer is read back and drawn with GDI. Simple, but a CPU copy on every frame. */
typedef struct { const void* const* vtbl; LONG ref; Device* dev; Obj* back; uint8_t* pixels; DXGI_SWAP_CHAIN_DESC desc; } Swap;

static HRESULT WINAPI sc_QueryInterface(Swap* s, REFIID id, void** out) {
    if (!out) return E_POINTER;
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_IDXGIObject) || IsEqualGUID(id, &IID_IDXGISwapChain)) {
        InterlockedIncrement(&s->ref); *out = s; return S_OK;
    }
    *out = NULL; return E_NOINTERFACE;
}
static ULONG WINAPI sc_AddRef(Swap* s) { return InterlockedIncrement(&s->ref); }
static ULONG WINAPI sc_Release(Swap* s) {
    ULONG r = InterlockedDecrement(&s->ref);
    if (r) return r;
    if (s->back) o_Release(s->back);
    d_Release(&s->dev->iface);
    HeapFree(GetProcessHeap(), 0, s->pixels);
    HeapFree(GetProcessHeap(), 0, s);
    return 0;
}
static HRESULT WINAPI sc_unsupported(Swap* s) { return DXGI_ERROR_UNSUPPORTED; }
static HRESULT WINAPI sc_GetDevice(Swap* s, REFIID id, void** out) { return d_QueryInterface(&s->dev->iface, id, out); }
static HRESULT WINAPI sc_Present(Swap* s, UINT sync, UINT flags) {
    if (flags & DXGI_PRESENT_TEST) return S_OK;
    if (!IsWindow(s->desc.OutputWindow)) return DXGI_STATUS_OCCLUDED;     /* closed: not a lost device */
    const UINT w = s->desc.BufferDesc.Width, h = s->desc.BufferDesc.Height;
    struct mali_args a = { OP_READBACK };
    a.u[0] = s->back->handle; a.p = (uintptr_t)s->pixels; a.size = (uint64_t)w * h * 4;
    if (!mali_send(s->dev, &a)) return DXGI_ERROR_DEVICE_REMOVED;
    if (s->desc.BufferDesc.Format == DXGI_FORMAT_R8G8B8A8_UNORM)          /* GDI wants BGRA */
        for (UINT i = 0; i < w * h * 4; i += 4) { uint8_t r = s->pixels[i]; s->pixels[i] = s->pixels[i + 2]; s->pixels[i + 2] = r; }
    BITMAPINFO bi = { { sizeof(BITMAPINFOHEADER), (LONG)w, -(LONG)h, 1, 32, BI_RGB } };
    HDC dc = GetDC(s->desc.OutputWindow);
    if (!dc) return DXGI_ERROR_DEVICE_REMOVED;
    SetDIBitsToDevice(dc, 0, 0, w, h, 0, 0, 0, h, s->pixels, &bi, DIB_RGB_COLORS);
    ReleaseDC(s->desc.OutputWindow, dc);
    return S_OK;
}
static HRESULT WINAPI sc_GetBuffer(Swap* s, UINT i, REFIID id, void** out) {
    if (i || !out) return DXGI_ERROR_INVALID_CALL;
    return o_QueryInterface(s->back, id, out);
}
static HRESULT WINAPI sc_GetDesc(Swap* s, DXGI_SWAP_CHAIN_DESC* d) { if (!d) return E_INVALIDARG; *d = s->desc; return S_OK; }

#define U (const void*)sc_unsupported
static const void* const swap_vtbl[] = {
    (const void*)sc_QueryInterface, (const void*)sc_AddRef, (const void*)sc_Release,
    U, U, U, U,                                   /* private data, GetParent */
    (const void*)sc_GetDevice, (const void*)sc_Present, (const void*)sc_GetBuffer,
    U, U,                                         /* fullscreen */
    (const void*)sc_GetDesc,
    U, U, U, U, U                                 /* resize, output, statistics */
};
#undef U

HRESULT WINAPI D3D10CreateDeviceAndSwapChain(IDXGIAdapter* adapter, D3D10_DRIVER_TYPE type, HMODULE swrast, UINT flags, UINT sdk,
                                             DXGI_SWAP_CHAIN_DESC* desc, IDXGISwapChain** swap, ID3D10Device** device) {
    if (swap) *swap = NULL;
    if (device) *device = NULL;
    if (!desc || !swap || !device || !desc->Windowed || desc->SampleDesc.Count != 1) return E_INVALIDARG;
    DXGI_FORMAT f = desc->BufferDesc.Format;
    if (f != DXGI_FORMAT_R8G8B8A8_UNORM && f != DXGI_FORMAT_B8G8R8A8_UNORM) return E_INVALIDARG;
    UINT w = desc->BufferDesc.Width, h = desc->BufferDesc.Height;
    if (!w || !h) {
        RECT rc;
        if (!GetClientRect(desc->OutputWindow, &rc)) return E_INVALIDARG;
        if (!w) w = rc.right;
        if (!h) h = rc.bottom;
    }
    if (!w || !h || w > 8192 || h > 8192) return E_INVALIDARG;
    HRESULT hr = D3D10CreateDevice(adapter, type, swrast, flags, sdk, device);
    if (hr != S_OK) return hr;
    Device* d = (Device*)*device;
    Swap* s = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *s);
    if (s) s->pixels = HeapAlloc(GetProcessHeap(), 0, (SIZE_T)w * h * 4);
    struct mali_args a = { OP_TEXTURE2D };
    a.u[0] = w; a.u[1] = h; a.u[2] = f; a.u[3] = D3D10_BIND_RENDER_TARGET; a.u[4] = 1;
    if (s && s->pixels) s->back = new_obj(d, OBJ_TEXTURE2D, mali_send(d, &a));
    if (!s || !s->back) {
        if (s) { HeapFree(GetProcessHeap(), 0, s->pixels); HeapFree(GetProcessHeap(), 0, s); }
        d_Release(*device); *device = NULL;
        return E_FAIL;
    }
    s->vtbl = swap_vtbl; s->ref = 1; s->dev = d; s->desc = *desc;
    s->desc.BufferDesc.Width = w; s->desc.BufferDesc.Height = h;
    d_AddRef(*device);
    *swap = (IDXGISwapChain*)s;
    return S_OK;
}
