/* Resources and drawing. Not covered: Texture1D/3D, staging and read-back, instancing, geometry shaders, queries,
 * GetDesc on objects. Only views are freed early; everything else is freed with the device. */
#include "../Include/d3dc_so.h"       /* descriptor structs only */
static uint32_t mali_send(Device* d, struct mali_args* a) {
    if (!d->gl) {
        struct mali_args c = { OP_CREATE_DEVICE };
        if (mali_call(MALI_CALL_DRAW, &c) || !c.out) { fprintf(stderr, "[mali-d3d10] no GLES device\n"); return 0; }
        d->gl = c.dev;
    }
    a->dev = d->gl;
    return mali_call(MALI_CALL_DRAW, a) ? 0 : a->out;
}

enum { OBJ_BUFFER, OBJ_TEXTURE2D, OBJ_RTV, OBJ_SRV, OBJ_DSV, OBJ_VS, OBJ_PS, OBJ_LAYOUT,
       OBJ_SAMPLER, OBJ_RASTER, OBJ_DEPTH, OBJ_BLEND };
typedef struct Obj { const void* const* vtbl; LONG ref; Device* dev; uint32_t handle; int kind; struct Obj* res; uint8_t* shadow; UINT size, mips; } Obj;

static HRESULT WINAPI o_QueryInterface(Obj* o, REFIID id, void** out) {
    static const IID* const iid[] = { &IID_ID3D10Buffer, &IID_ID3D10Texture2D, &IID_ID3D10RenderTargetView,
                                      &IID_ID3D10ShaderResourceView, &IID_ID3D10DepthStencilView, &IID_ID3D10VertexShader,
                                      &IID_ID3D10PixelShader, &IID_ID3D10InputLayout, &IID_ID3D10SamplerState,
                                      &IID_ID3D10RasterizerState, &IID_ID3D10DepthStencilState, &IID_ID3D10BlendState };
    if (!out) return E_POINTER;
    if (IsEqualGUID(id, &IID_IUnknown) || IsEqualGUID(id, &IID_ID3D10DeviceChild) || IsEqualGUID(id, iid[o->kind]) ||
        ((o->kind == OBJ_BUFFER || o->kind == OBJ_TEXTURE2D) && IsEqualGUID(id, &IID_ID3D10Resource))) {
        InterlockedIncrement(&o->ref); *out = o; return S_OK;
    }
    *out = NULL; return E_NOINTERFACE;
}
static ULONG WINAPI o_AddRef(Obj* o) { return InterlockedIncrement(&o->ref); }
static ULONG WINAPI o_Release(Obj* o) {
    ULONG r = InterlockedDecrement(&o->ref);
    if (r) return r;
    if (o->kind >= OBJ_RTV && o->kind <= OBJ_DSV) {
        struct mali_args a = { OP_DESTROY_VIEW }; a.u[0] = o->handle; mali_send(o->dev, &a);
        if (o->res) o_Release(o->res);
    }
    d_Release(&o->dev->iface);
    HeapFree(GetProcessHeap(), 0, o->shadow);
    HeapFree(GetProcessHeap(), 0, o);
    return 0;
}
static void WINAPI o_GetDevice(Obj* o, ID3D10Device** out) { d_AddRef(&o->dev->iface); *out = &o->dev->iface; }
static HRESULT WINAPI o_GetPrivateData(Obj* o, REFGUID g, UINT* n, void* p) { return DXGI_ERROR_NOT_FOUND; }
static HRESULT WINAPI o_SetPrivateData(Obj* o, REFGUID g, UINT n, const void* p) { return S_OK; }
static HRESULT WINAPI o_SetPrivateDataInterface(Obj* o, REFGUID g, const IUnknown* p) { return S_OK; }
static void WINAPI o_GetType(Obj* o, D3D10_RESOURCE_DIMENSION* t) {
    *t = o->kind == OBJ_BUFFER ? D3D10_RESOURCE_DIMENSION_BUFFER : D3D10_RESOURCE_DIMENSION_TEXTURE2D;
}
static void WINAPI o_SetEvictionPriority(Obj* o, UINT p) {}
static UINT WINAPI o_GetEvictionPriority(Obj* o) { return 0; }
static HRESULT WINAPI o_Map(Obj* o) { return E_NOTIMPL; }
static void WINAPI o_Unmap(Obj* o) {}
static void WINAPI o_GetDesc(Obj* o, void* d) {}
/* Map works on a copy in this process; Unmap uploads the whole buffer. */
static HRESULT WINAPI b_Map(Obj* o, D3D10_MAP type, UINT flags, void** data) {
    if (!o->shadow || !data || type == D3D10_MAP_READ) return E_INVALIDARG;
    *data = o->shadow;
    return S_OK;
}
static void WINAPI b_Unmap(Obj* o) {
    struct mali_args a = { OP_UPDATE_BUFFER };
    a.u[0] = o->handle; a.p = (uintptr_t)o->shadow; a.size = o->size;
    mali_send(o->dev, &a);
}
static void WINAPI o_GetResource(Obj* o, ID3D10Resource** out) {
    if (o->res) o_AddRef(o->res);
    *out = (ID3D10Resource*)o->res;
}

#define CHILD (const void*)o_QueryInterface, (const void*)o_AddRef, (const void*)o_Release, (const void*)o_GetDevice, \
              (const void*)o_GetPrivateData, (const void*)o_SetPrivateData, (const void*)o_SetPrivateDataInterface
static const void* const child_vtbl[] = { CHILD };
static const void* const resource_vtbl[] = { CHILD, (const void*)o_GetType, (const void*)o_SetEvictionPriority,
    (const void*)o_GetEvictionPriority, (const void*)o_Map, (const void*)o_Unmap, (const void*)o_GetDesc };
static const void* const buffer_vtbl[] = { CHILD, (const void*)o_GetType, (const void*)o_SetEvictionPriority,
    (const void*)o_GetEvictionPriority, (const void*)b_Map, (const void*)b_Unmap, (const void*)o_GetDesc };
static const void* const state_vtbl[] = { CHILD, (const void*)o_GetDesc };
static const void* const view_vtbl[] = { CHILD, (const void*)o_GetResource, (const void*)o_GetDesc };

static Obj* new_obj(Device* d, int kind, uint32_t handle) {
    if (!handle) return NULL;
    Obj* o = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof *o);
    if (!o) return NULL;
    o->vtbl = kind == OBJ_BUFFER ? buffer_vtbl : kind == OBJ_TEXTURE2D ? resource_vtbl :
              kind <= OBJ_DSV ? view_vtbl : kind >= OBJ_SAMPLER ? state_vtbl : child_vtbl;
    o->ref = 1; o->dev = d; o->handle = handle; o->kind = kind;
    d_AddRef(&d->iface);
    return o;
}
static uint32_t handle_of(const void* p) { return p ? ((const Obj*)p)->handle : 0; }

static HRESULT WINAPI d_CreateBuffer(ID3D10Device *This, const D3D10_BUFFER_DESC *desc, const D3D10_SUBRESOURCE_DATA *init, ID3D10Buffer **out) {
    Device* d = (Device*)This;
    if (!desc) return E_INVALIDARG;
    struct mali_args a = { OP_BUFFER };
    a.u[0] = desc->ByteWidth; a.u[1] = desc->BindFlags; a.u[2] = desc->Usage == D3D10_USAGE_DYNAMIC;
    a.p = (uintptr_t)(init ? init->pSysMem : NULL);
    if (!out) return S_FALSE;
    Obj* o = new_obj(d, OBJ_BUFFER, mali_send(d, &a));
    if (o) {
        o->size = desc->ByteWidth;
        if (desc->Usage == D3D10_USAGE_DYNAMIC) {
            o->shadow = HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, o->size);
            if (o->shadow && init) CopyMemory(o->shadow, init->pSysMem, o->size);
        }
    }
    *out = (ID3D10Buffer*)o;
    return o ? S_OK : E_FAIL;
}
static HRESULT WINAPI d_CreateRenderTargetView(ID3D10Device *This, ID3D10Resource *res, const D3D10_RENDER_TARGET_VIEW_DESC *desc, ID3D10RenderTargetView **out) {
    Device* d = (Device*)This;
    Obj* tex = (Obj*)res;
    if (!tex || tex->kind != OBJ_TEXTURE2D) return E_INVALIDARG;
    struct mali_args a = { OP_RTV }; a.u[0] = tex->handle;     /* mip 0, slice 0 */
    if (!out) return S_FALSE;
    Obj* v = new_obj(d, OBJ_RTV, mali_send(d, &a));
    if (v) { v->res = tex; o_AddRef(tex); }
    *out = (ID3D10RenderTargetView*)v;
    return v ? S_OK : E_FAIL;
}
static HRESULT create_shader(Device* d, int kind, const void* code, SIZE_T size, void** out) {
    struct mali_args a = { OP_SHADER };
    a.u[0] = kind == OBJ_PS; a.p = (uintptr_t)code; a.size = size;
    if (!out) return S_FALSE;
    *out = new_obj(d, kind, mali_send(d, &a));
    return *out ? S_OK : E_FAIL;
}
static HRESULT WINAPI d_CreateVertexShader(ID3D10Device *This, const void *code, SIZE_T size, ID3D10VertexShader **out) {
    return create_shader((Device*)This, OBJ_VS, code, size, (void**)out);
}
static HRESULT WINAPI d_CreatePixelShader(ID3D10Device *This, const void *code, SIZE_T size, ID3D10PixelShader **out) {
    return create_shader((Device*)This, OBJ_PS, code, size, (void**)out);
}
static HRESULT WINAPI d_CreateInputLayout(ID3D10Device *This, const D3D10_INPUT_ELEMENT_DESC *e, UINT n, const void *code, SIZE_T size, ID3D10InputLayout **out) {
    Device* d = (Device*)This;
    /* same layout as d3dc_input_element */
    struct { const char* semantic; uint32_t index, format, slot, offset; int32_t per_instance; uint32_t step; } v[16];
    if (!e || !n || n > 16) return E_INVALIDARG;
    for (UINT i = 0; i < n; i++) {
        v[i].semantic = e[i].SemanticName; v[i].index = e[i].SemanticIndex; v[i].format = e[i].Format;
        v[i].slot = e[i].InputSlot; v[i].offset = e[i].AlignedByteOffset;
        v[i].per_instance = e[i].InputSlotClass == D3D10_INPUT_PER_INSTANCE_DATA; v[i].step = e[i].InstanceDataStepRate;
    }
    struct mali_args a = { OP_LAYOUT }; a.u[0] = n; a.p = (uintptr_t)v;
    if (!out) return S_FALSE;
    *out = (ID3D10InputLayout*)new_obj(d, OBJ_LAYOUT, mali_send(d, &a));
    return *out ? S_OK : E_FAIL;
}

/* The bound state does not hold references: keep objects alive while they are bound. */
static void set1(ID3D10Device* t, int op, uint32_t a0, uint32_t a1, uint32_t a2, uint32_t a3) {
    struct mali_args a = { op }; a.u[0] = a0; a.u[1] = a1; a.u[2] = a2; a.u[3] = a3; mali_send((Device*)t, &a);
}
static void WINAPI d_IASetInputLayout(ID3D10Device *This, ID3D10InputLayout *l) { set1(This, OP_SET_LAYOUT, handle_of(l), 0, 0, 0); }
static void WINAPI d_IASetVertexBuffers(ID3D10Device *This, UINT start, UINT n, ID3D10Buffer *const *b, const UINT *strides, const UINT *offsets) {
    for (UINT i = 0; i < n; i++)
        set1(This, OP_SET_VB, start + i, handle_of(b ? b[i] : NULL), strides ? strides[i] : 0, offsets ? offsets[i] : 0);
}
static void WINAPI d_IASetPrimitiveTopology(ID3D10Device *This, D3D10_PRIMITIVE_TOPOLOGY t) { set1(This, OP_TOPOLOGY, t, 0, 0, 0); }
static void WINAPI d_VSSetShader(ID3D10Device *This, ID3D10VertexShader *s) { set1(This, OP_SET_SHADER, 0, handle_of(s), 0, 0); }
static void WINAPI d_PSSetShader(ID3D10Device *This, ID3D10PixelShader *s) { set1(This, OP_SET_SHADER, 1, handle_of(s), 0, 0); }
static void WINAPI d_RSSetViewports(ID3D10Device *This, UINT n, const D3D10_VIEWPORT *v) {
    if (!n || !v) return;
    struct mali_args a = { OP_VIEWPORT };
    a.f[0] = v->TopLeftX; a.f[1] = v->TopLeftY; a.f[2] = v->Width; a.f[3] = v->Height; a.f[4] = v->MinDepth; a.f[5] = v->MaxDepth;
    mali_send((Device*)This, &a);
}
static void WINAPI d_OMSetRenderTargets(ID3D10Device *This, UINT n, ID3D10RenderTargetView *const *rtv, ID3D10DepthStencilView *dsv) {
    set1(This, OP_SET_RT, n && rtv ? handle_of(rtv[0]) : 0, handle_of(dsv), 0, 0);
}
static void WINAPI d_ClearRenderTargetView(ID3D10Device *This, ID3D10RenderTargetView *rtv, const FLOAT c[4]) {
    struct mali_args a = { OP_CLEAR };
    a.u[0] = handle_of(rtv); for (int i = 0; i < 4; i++) a.f[i] = c[i];
    mali_send((Device*)This, &a);
}
static void WINAPI d_Draw(ID3D10Device *This, UINT count, UINT start) { set1(This, OP_DRAW, count, start, 0, 0); }

/* ---- textures, views, state objects ---- */
static HRESULT finish(Device* d, int kind, struct mali_args* a, void* out) {
    Obj* o = new_obj(d, kind, mali_send(d, a));
    *(Obj**)out = o;
    return o ? S_OK : E_FAIL;
}
static HRESULT WINAPI d_CreateTexture2D(ID3D10Device *This, const D3D10_TEXTURE2D_DESC *pDesc, const D3D10_SUBRESOURCE_DATA *pInitialData, ID3D10Texture2D **ppTexture2D) {
    Device* d = (Device*)This;
    if (!pDesc || pDesc->SampleDesc.Count != 1 || (pDesc->MiscFlags & D3D10_RESOURCE_MISC_TEXTURECUBE)) return E_INVALIDARG;
    if (!ppTexture2D) return S_FALSE;
    struct mali_args a = { OP_TEXTURE2D };
    a.u[0] = pDesc->Width; a.u[1] = pDesc->Height; a.u[2] = pDesc->Format; a.u[3] = pDesc->BindFlags;
    a.u[4] = pDesc->MipLevels; a.u[5] = pDesc->ArraySize; a.p = (uintptr_t)pInitialData;
    HRESULT hr = finish(d, OBJ_TEXTURE2D, &a, ppTexture2D);
    if (hr == S_OK) {
        UINT n = pDesc->MipLevels, side = pDesc->Width > pDesc->Height ? pDesc->Width : pDesc->Height;
        if (!n) for (n = 1; side > 1; side /= 2) n++;
        ((Obj*)*ppTexture2D)->mips = n;
    }
    return hr;
}
static HRESULT WINAPI d_CreateShaderResourceView(ID3D10Device *This, ID3D10Resource *pResource, const D3D10_SHADER_RESOURCE_VIEW_DESC *pDesc, ID3D10ShaderResourceView **ppSRView) {
    Obj* tex = (Obj*)pResource;
    if (!tex || tex->kind != OBJ_TEXTURE2D) return E_INVALIDARG;
    if (!ppSRView) return S_FALSE;
    struct mali_args a = { OP_SRV };
    a.u[0] = tex->handle; a.u[2] = tex->mips; a.u[3] = 1;          /* the whole first slice */
    HRESULT hr = finish((Device*)This, OBJ_SRV, &a, ppSRView);
    if (hr == S_OK) { ((Obj*)*ppSRView)->res = tex; o_AddRef(tex); }
    return hr;
}
static HRESULT WINAPI d_CreateDepthStencilView(ID3D10Device *This, ID3D10Resource *pResource, const D3D10_DEPTH_STENCIL_VIEW_DESC *pDesc, ID3D10DepthStencilView **ppDepthStencilView) {
    Obj* tex = (Obj*)pResource;
    if (!tex || tex->kind != OBJ_TEXTURE2D) return E_INVALIDARG;
    if (!ppDepthStencilView) return S_FALSE;
    struct mali_args a = { OP_DSV };
    a.u[0] = tex->handle; a.u[2] = tex->mips; a.u[3] = 1;          /* the whole first slice */
    HRESULT hr = finish((Device*)This, OBJ_DSV, &a, ppDepthStencilView);
    if (hr == S_OK) { ((Obj*)*ppDepthStencilView)->res = tex; o_AddRef(tex); }
    return hr;
}
static HRESULT WINAPI d_CreateSamplerState(ID3D10Device *This, const D3D10_SAMPLER_DESC *pSamplerDesc, ID3D10SamplerState **ppSamplerState) {
    if (!pSamplerDesc) return E_INVALIDARG;
    if (!ppSamplerState) return S_FALSE;
    struct mali_args a = { OP_SAMPLER };
    a.p = (uintptr_t)pSamplerDesc;
    return finish((Device*)This, OBJ_SAMPLER, &a, ppSamplerState);
}
static HRESULT WINAPI d_CreateRasterizerState(ID3D10Device *This, const D3D10_RASTERIZER_DESC *pRasterizerDesc, ID3D10RasterizerState **ppRasterizerState) {
    if (!pRasterizerDesc) return E_INVALIDARG;
    if (!ppRasterizerState) return S_FALSE;
    const d3dc_rasterizer_desc v = { pRasterizerDesc->FillMode == D3D10_FILL_WIREFRAME, pRasterizerDesc->CullMode, pRasterizerDesc->FrontCounterClockwise, pRasterizerDesc->DepthBias,
        pRasterizerDesc->DepthBiasClamp, pRasterizerDesc->SlopeScaledDepthBias, pRasterizerDesc->DepthClipEnable, pRasterizerDesc->ScissorEnable };
    struct mali_args a = { OP_RASTER };
    a.p = (uintptr_t)&v;
    return finish((Device*)This, OBJ_RASTER, &a, ppRasterizerState);
}
static HRESULT WINAPI d_CreateDepthStencilState(ID3D10Device *This, const D3D10_DEPTH_STENCIL_DESC *pDepthStencilDesc, ID3D10DepthStencilState **ppDepthStencilState) {
    if (!pDepthStencilDesc) return E_INVALIDARG;
    if (!ppDepthStencilState) return S_FALSE;
    const d3dc_depth_stencil_desc v = { pDepthStencilDesc->DepthEnable, pDepthStencilDesc->DepthWriteMask, pDepthStencilDesc->DepthFunc, pDepthStencilDesc->StencilEnable,
        pDepthStencilDesc->StencilReadMask, pDepthStencilDesc->StencilWriteMask,
        { pDepthStencilDesc->FrontFace.StencilFailOp, pDepthStencilDesc->FrontFace.StencilDepthFailOp, pDepthStencilDesc->FrontFace.StencilPassOp, pDepthStencilDesc->FrontFace.StencilFunc },
        { pDepthStencilDesc->BackFace.StencilFailOp, pDepthStencilDesc->BackFace.StencilDepthFailOp, pDepthStencilDesc->BackFace.StencilPassOp, pDepthStencilDesc->BackFace.StencilFunc } };
    struct mali_args a = { OP_DEPTH_STATE };
    a.p = (uintptr_t)&v;
    return finish((Device*)This, OBJ_DEPTH, &a, ppDepthStencilState);
}
static HRESULT WINAPI d_CreateBlendState(ID3D10Device *This, const D3D10_BLEND_DESC *pBlendStateDesc, ID3D10BlendState **ppBlendState) {
    if (!pBlendStateDesc) return E_INVALIDARG;
    if (!ppBlendState) return S_FALSE;
    d3dc_blend_desc v;
    v.alpha_to_coverage = pBlendStateDesc->AlphaToCoverageEnable;
    for (int i = 0; i < 8; i++) {
        const d3dc_rt_blend r = { pBlendStateDesc->BlendEnable[i], pBlendStateDesc->SrcBlend, pBlendStateDesc->DestBlend, pBlendStateDesc->BlendOp, pBlendStateDesc->SrcBlendAlpha,
                                  pBlendStateDesc->DestBlendAlpha, pBlendStateDesc->BlendOpAlpha, pBlendStateDesc->RenderTargetWriteMask[i] };
        v.rt[i] = r;
    }
    struct mali_args a = { OP_BLEND_STATE };
    a.p = (uintptr_t)&v;
    return finish((Device*)This, OBJ_BLEND, &a, ppBlendState);
}
static void WINAPI d_UpdateSubresource(ID3D10Device *This, ID3D10Resource *pDstResource, UINT DstSubresource, const D3D10_BOX *pDstBox, const void *pSrcData, UINT SrcRowPitch, UINT SrcDepthPitch) {
    Obj* o = (Obj*)pDstResource;
    if (!o || !pSrcData) return;
    struct mali_args a = { 0 };
    a.u[0] = o->handle; a.p = (uintptr_t)pSrcData;
    if (o->kind == OBJ_BUFFER) {
        const D3D10_BOX* b = pDstBox;
        a.op = OP_UPDATE_BUFFER; a.u[1] = b ? b->left : 0; a.size = b ? b->right - b->left : o->size;
        if (o->shadow && a.u[1] + a.size <= o->size) CopyMemory(o->shadow + a.u[1], pSrcData, a.size);
    } else {
        if (pDstBox) return;                  /* whole subresources only */
        a.op = OP_UPDATE_TEXTURE; a.u[1] = DstSubresource; a.u[2] = SrcRowPitch;
    }
    mali_send((Device*)This, &a);
}

/* ---- bindings ---- */
static void WINAPI d_IASetIndexBuffer(ID3D10Device *This, ID3D10Buffer *pIndexBuffer, DXGI_FORMAT Format, UINT Offset) {
    set1(This, OP_SET_IB, handle_of(pIndexBuffer), Format, Offset, 0);
}
static void WINAPI d_VSSetConstantBuffers(ID3D10Device *This, UINT StartSlot, UINT NumBuffers, ID3D10Buffer *const *ppConstantBuffers) {
    for (UINT i = 0; i < NumBuffers; i++) set1(This, OP_SET_CB, 0, StartSlot + i, handle_of(ppConstantBuffers ? ppConstantBuffers[i] : NULL), 0);
}
static void WINAPI d_PSSetConstantBuffers(ID3D10Device *This, UINT StartSlot, UINT NumBuffers, ID3D10Buffer *const *ppConstantBuffers) {
    for (UINT i = 0; i < NumBuffers; i++) set1(This, OP_SET_CB, 1, StartSlot + i, handle_of(ppConstantBuffers ? ppConstantBuffers[i] : NULL), 0);
}
static void WINAPI d_VSSetShaderResources(ID3D10Device *This, UINT StartSlot, UINT NumViews, ID3D10ShaderResourceView *const *ppShaderResourceViews) {
    for (UINT i = 0; i < NumViews; i++) set1(This, OP_SET_SRV, 0, StartSlot + i, handle_of(ppShaderResourceViews ? ppShaderResourceViews[i] : NULL), 0);
}
static void WINAPI d_PSSetShaderResources(ID3D10Device *This, UINT StartSlot, UINT NumViews, ID3D10ShaderResourceView *const *ppShaderResourceViews) {
    for (UINT i = 0; i < NumViews; i++) set1(This, OP_SET_SRV, 1, StartSlot + i, handle_of(ppShaderResourceViews ? ppShaderResourceViews[i] : NULL), 0);
}
static void WINAPI d_VSSetSamplers(ID3D10Device *This, UINT StartSlot, UINT NumSamplers, ID3D10SamplerState *const *ppSamplers) {
    for (UINT i = 0; i < NumSamplers; i++) set1(This, OP_SET_SAMPLER, 0, StartSlot + i, handle_of(ppSamplers ? ppSamplers[i] : NULL), 0);
}
static void WINAPI d_PSSetSamplers(ID3D10Device *This, UINT StartSlot, UINT NumSamplers, ID3D10SamplerState *const *ppSamplers) {
    for (UINT i = 0; i < NumSamplers; i++) set1(This, OP_SET_SAMPLER, 1, StartSlot + i, handle_of(ppSamplers ? ppSamplers[i] : NULL), 0);
}
static void WINAPI d_RSSetState(ID3D10Device *This, ID3D10RasterizerState *pRasterizerState) {
    set1(This, OP_SET_RASTER, handle_of(pRasterizerState), 0, 0, 0);
}
static void WINAPI d_RSSetScissorRects(ID3D10Device *This, UINT NumRects, const D3D10_RECT *pRects) {
    struct mali_args a = { OP_SCISSOR };
    a.u[0] = pRects ? NumRects : 0; a.p = (uintptr_t)pRects;          /* D3D10_RECT = four 32-bit ints */
    mali_send((Device*)This, &a);
}
static void WINAPI d_OMSetDepthStencilState(ID3D10Device *This, ID3D10DepthStencilState *pDepthStencilState, UINT StencilRef) {
    set1(This, OP_SET_DEPTH, handle_of(pDepthStencilState), StencilRef, 0, 0);
}
static void WINAPI d_OMSetBlendState(ID3D10Device *This, ID3D10BlendState *pBlendState, const FLOAT BlendFactor[4], UINT SampleMask) {
    struct mali_args a = { OP_SET_BLEND };
    a.u[0] = handle_of(pBlendState); a.u[1] = SampleMask;
    for (int i = 0; i < 4; i++) a.f[i] = BlendFactor ? BlendFactor[i] : 1.0f;
    mali_send((Device*)This, &a);
}
static void WINAPI d_ClearDepthStencilView(ID3D10Device *This, ID3D10DepthStencilView *pDepthStencilView, UINT ClearFlags, FLOAT Depth, UINT8 Stencil) {
    struct mali_args a = { OP_CLEAR_DEPTH };
    a.u[0] = handle_of(pDepthStencilView); a.u[1] = ClearFlags; a.u[2] = Stencil; a.f[0] = Depth;
    mali_send((Device*)This, &a);
}
static void WINAPI d_DrawIndexed(ID3D10Device *This, UINT IndexCount, UINT StartIndexLocation, INT BaseVertexLocation) {
    set1(This, OP_DRAW_INDEXED, IndexCount, StartIndexLocation, (uint32_t)BaseVertexLocation, 0);
}
