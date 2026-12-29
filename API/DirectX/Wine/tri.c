/* A D3D10 triangle: runtime HLSL compile, vertex buffer, two shaders, swap chain. */
#define COBJMACROS
#include <windows.h>
#include <d3d10.h>
#include <stdio.h>

static const char hlsl[] =
    "struct V { float4 pos : SV_Position; float3 col : COLOR; };\n"
    "V vs(float2 pos : POSITION, float3 col : COLOR) { V o; o.pos = float4(pos, 0, 1); o.col = col; return o; }\n"
    "float4 ps(V i) : SV_Target { return float4(i.col, 1); }\n";

typedef HRESULT (WINAPI *compile_t)(const void*, SIZE_T, const char*, const void*, void*, const char*, const char*, UINT, UINT,
                                    ID3D10Blob**, ID3D10Blob**);
#define CHECK(x) do { HRESULT hr_ = (x); if (FAILED(hr_)) { printf("FAILED 0x%08lX: %s\n", (unsigned long)hr_, #x); return 1; } } while (0)

static LRESULT CALLBACK proc(HWND w, UINT m, WPARAM wp, LPARAM lp) {
    if (m == WM_DESTROY) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(w, m, wp, lp);
}

int main(void) {
    WNDCLASSA wc = { 0 };
    wc.lpfnWndProc = proc; wc.hInstance = GetModuleHandleA(NULL); wc.lpszClassName = "tri";
    RegisterClassA(&wc);
    RECT rc = { 0, 0, 640, 480 };
    AdjustWindowRect(&rc, WS_OVERLAPPEDWINDOW, FALSE);
    HWND win = CreateWindowA("tri", "D3D10 triangle - Mali", WS_OVERLAPPEDWINDOW | WS_VISIBLE, 50, 50,
                             rc.right - rc.left, rc.bottom - rc.top, NULL, NULL, wc.hInstance, NULL);

    DXGI_SWAP_CHAIN_DESC sd = { 0 };
    sd.BufferDesc.Width = 640; sd.BufferDesc.Height = 480; sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.SampleDesc.Count = 1; sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; sd.BufferCount = 1;
    sd.OutputWindow = win; sd.Windowed = TRUE;
    IDXGISwapChain* sc; ID3D10Device* dev;
    CHECK(D3D10CreateDeviceAndSwapChain(NULL, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &sd, &sc, &dev));
    ID3D10Texture2D* back; ID3D10RenderTargetView* rtv;
    CHECK(IDXGISwapChain_GetBuffer(sc, 0, &IID_ID3D10Texture2D, (void**)&back));
    CHECK(ID3D10Device_CreateRenderTargetView(dev, (ID3D10Resource*)back, NULL, &rtv));

    HMODULE comp = LoadLibraryA("d3dcompiler_47.dll");
    compile_t compile = comp ? (compile_t)(void*)GetProcAddress(comp, "D3DCompile") : NULL;
    if (!compile) { printf("no D3DCompile\n"); return 1; }
    ID3D10Blob *vsb, *psb;
    CHECK(compile(hlsl, sizeof hlsl - 1, NULL, NULL, NULL, "vs", "vs_4_0", 0, 0, &vsb, NULL));
    CHECK(compile(hlsl, sizeof hlsl - 1, NULL, NULL, NULL, "ps", "ps_4_0", 0, 0, &psb, NULL));
    ID3D10VertexShader* vs; ID3D10PixelShader* ps; ID3D10InputLayout* layout; ID3D10Buffer* vb;
    CHECK(ID3D10Device_CreateVertexShader(dev, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &vs));
    CHECK(ID3D10Device_CreatePixelShader(dev, ID3D10Blob_GetBufferPointer(psb), ID3D10Blob_GetBufferSize(psb), &ps));
    const D3D10_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 8, D3D10_INPUT_PER_VERTEX_DATA, 0 },
    };
    CHECK(ID3D10Device_CreateInputLayout(dev, el, 2, ID3D10Blob_GetBufferPointer(vsb), ID3D10Blob_GetBufferSize(vsb), &layout));
    const float verts[] = { 0.0f, 0.7f, 1, 0, 0,   0.7f, -0.7f, 0, 1, 0,   -0.7f, -0.7f, 0, 0, 1 };
    D3D10_BUFFER_DESC bd = { sizeof verts, D3D10_USAGE_DEFAULT, D3D10_BIND_VERTEX_BUFFER, 0, 0 };
    D3D10_SUBRESOURCE_DATA init = { verts, 0, 0 };
    CHECK(ID3D10Device_CreateBuffer(dev, &bd, &init, &vb));

    const UINT stride = 20, offset = 0;
    const D3D10_VIEWPORT vp = { 0, 0, 640, 480, 0, 1 };
    ID3D10Device_OMSetRenderTargets(dev, 1, &rtv, NULL);
    ID3D10Device_RSSetViewports(dev, 1, &vp);
    ID3D10Device_IASetInputLayout(dev, layout);
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    ID3D10Device_IASetPrimitiveTopology(dev, D3D10_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ID3D10Device_VSSetShader(dev, vs);
    ID3D10Device_PSSetShader(dev, ps);

    const float bg[4] = { 0.1f, 0.1f, 0.15f, 1 };
    MSG msg = { 0 };
    for (int frame = 0; msg.message != WM_QUIT && frame < 600; frame++) {
        while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageA(&msg); }
        if (!IsWindow(win)) break;               /* closed during this message pump */
        ID3D10Device_ClearRenderTargetView(dev, rtv, bg);
        ID3D10Device_Draw(dev, 3, 0);
        CHECK(IDXGISwapChain_Present(sc, 0, 0));
        if (frame == 0) printf("first frame presented\n");
        Sleep(16);
    }
    return 0;
}
