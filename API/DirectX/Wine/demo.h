/* Shared part of the tests: window, device, swap chain, depth buffer, shaders, main loop. */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAILED 0x%08lX: %s\n", (unsigned long)hr_, #x); exit(1); } } while (0)
typedef HRESULT (WINAPI *compile_t)(const void*, SIZE_T, const char*, const void*, void*, const char*, const char*, UINT, UINT,
                                    ID3D10Blob**, ID3D10Blob**);
static IDXGISwapChain* sc;
static ID3D10Device* dev;
static ID3D10RenderTargetView* rtv;
static ID3D10DepthStencilView* dsv;
static HWND win;

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(w, m, wp, lp);
}

static void init(const char* title) {
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = proc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "demo";
    RegisterClassA(&wc);
    RECT rc = { 0, 0, 640, 480 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Width = 640; sd.BufferDesc.Height = 480; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1; sd.Windowed = TRUE;
    sd.OutputWindow = win = CreateWindowA("demo", title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50,
                                    rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL);
    CHECK(D3D10CreateDeviceAndSwapChain(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &sd, &sc, &dev));
    ID3D10Texture2D *back, *depth;
    CHECK(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D10Texture2D, (void**)&back));
    CHECK(ID3D10Device_CreateRenderTargetView(dev, (ID3D10Resource*)back, NULL, &rtv));
    D3D10_TEXTURE2D_DESC td = { 640, 480, 1, 1, DXGI_FORMAT_D24_UNORM_S8_UINT, { 1, 0 }, D3D10_USAGE_DEFAULT,
                                D3D10_BIND_DEPTH_STENCIL, 0, 0 };
    CHECK(ID3D10Device_CreateTexture2D(dev, &td, NULL, &depth));
    CHECK(ID3D10Device_CreateDepthStencilView(dev, (ID3D10Resource*)depth, NULL, &dsv));
    const D3D10_VIEWPORT vp = { 0, 0, 640, 480, 0, 1 };
    ID3D10Device_OMSetRenderTargets(dev, 1, &rtv, dsv);
    ID3D10Device_RSSetViewports(dev, 1, &vp);
    ID3D10Device_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
}

/* Compiles "vs" and "ps" from one source and binds them with the input layout. */
static void shaders(const char* src, const D3D10_INPUT_ELEMENT_DESC* el, UINT n) {
    HMODULE m = LoadLibraryA("d3dcompiler_47.dll");
    compile_t compile = m ? (compile_t)(void*)GetProcAddress(m, "D3DCompile") : NULL;
    if (!compile) { printf("no D3DCompile\n"); exit(1); }
    ID3D10Blob *v, *p;
    CHECK(compile(src, strlen(src), NULL, NULL, NULL, "vs", "vs_4_0", 0, 0, &v, NULL));
    CHECK(compile(src, strlen(src), NULL, NULL, NULL, "ps", "ps_4_0", 0, 0, &p, NULL));
    ID3D10VertexShader* vs; ID3D10PixelShader* ps; ID3D10InputLayout* il;
    CHECK(ID3D10Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), &vs));
    CHECK(ID3D10Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(p), ID3D10Blob_GetBufferSize(p), &ps));
    CHECK(ID3D10Device_CreateInputLayout(dev, el, n, ID3D10Blob_GetBufferPointer(v), ID3D10Blob_GetBufferSize(v), &il));
    ID3D10Device_VSSetShader(dev, vs);
    ID3D10Device_PSSetShader(dev, ps);
    ID3D10Device_IASetInputLayout(dev, il);
}

static ID3D10Buffer* buffer(const void* data, UINT size, UINT bind, D3D10_USAGE usage) {
    D3D10_BUFFER_DESC d = { size, usage, bind, usage == D3D10_USAGE_DYNAMIC ? D3D10_CPU_ACCESS_WRITE : 0, 0 };
    D3D10_SUBRESOURCE_DATA s = { data, 0, 0 };
    ID3D10Buffer* b;
    CHECK(ID3D10Device_CreateBuffer(dev, &d, data ? &s : NULL, &b));
    return b;
}

static void run(void (*draw)(int frame)) {
    MSG msg = { 0 };
    const float bg[4] = { 0.1f, 0.1f, 0.15f, 1 };
    for (int frame = 0; msg.message != WM_QUIT && frame < 600; frame++) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (!IsWindow(win)) break;               /* closed during this message pump */
        ID3D10Device_ClearRenderTargetView(dev, rtv, bg);
        ID3D10Device_ClearDepthStencilView(dev, dsv, D3D10_CLEAR_DEPTH, 1.0f, 0);
        draw(frame);
        CHECK(IDXGISwapChain_Present(sc, 0, 0));
        if (frame == 0) printf("first frame presented\n");
        Sleep(16);
    }
}
