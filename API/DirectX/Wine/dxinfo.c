/* Prints the DXGI adapters. */
#define COBJMACROS
#include <windows.h>
#include <dxgi.h>
#include <d3d10.h>
#include <stdio.h>

static void d3d10_info(IDXGIAdapter1* a) {
    static const struct { DXGI_FORMAT f; const char* name; } fmt[] = {
#define F(n) { DXGI_FORMAT_##n, #n }
        F(R8G8B8A8_UNORM), F(R8G8B8A8_UNORM_SRGB), F(B8G8R8A8_UNORM), F(R10G10B10A2_UNORM), F(R11G11B10_FLOAT),
        F(R16G16B16A16_FLOAT), F(R32G32B32A32_FLOAT), F(R32_FLOAT), F(R16_UNORM), F(D16_UNORM), F(D24_UNORM_S8_UINT),
        F(D32_FLOAT), F(BC1_UNORM), F(BC3_UNORM), F(BC7_UNORM)
#undef F
    };
    ID3D10Device* dev = NULL;
    HRESULT hr = D3D10CreateDevice((IDXGIAdapter*)a, D3D10_DRIVER_TYPE_HARDWARE, NULL, 0, D3D10_SDK_VERSION, &dev);
    printf("  D3D10CreateDevice: 0x%08lX\n", (unsigned long)hr);
    if (FAILED(hr)) return;
    printf("  %-22s support     tex2d rt depth  msaa 2/4/8\n", "format");
    for (unsigned i = 0; i < sizeof fmt / sizeof *fmt; i++) {
        UINT s = 0, q[3] = { 0, 0, 0 };
        ID3D10Device_CheckFormatSupport(dev, fmt[i].f, &s);
        for (int n = 0; n < 3; n++) ID3D10Device_CheckMultisampleQualityLevels(dev, fmt[i].f, 2u << n, &q[n]);
        printf("  %-22s 0x%08X  %-5s %-2s %-5s  %u/%u/%u\n", fmt[i].name, s,
               s & D3D10_FORMAT_SUPPORT_TEXTURE2D ? "yes" : "-", s & D3D10_FORMAT_SUPPORT_RENDER_TARGET ? "yes" : "-",
               s & D3D10_FORMAT_SUPPORT_DEPTH_STENCIL ? "yes" : "-", q[0], q[1], q[2]);
    }
    ID3D10Device_Release(dev);
}

int main(void) {
    IDXGIFactory1* f = NULL;
    HRESULT hr = CreateDXGIFactory1(&IID_IDXGIFactory1, (void**)&f);
    if (FAILED(hr)) { printf("CreateDXGIFactory1: 0x%08lX\n", (unsigned long)hr); return 1; }
    UINT i = 0;
    IDXGIAdapter1* a;
    while (SUCCEEDED(hr = IDXGIFactory1_EnumAdapters1(f, i, &a))) {
        DXGI_ADAPTER_DESC1 d;
        IDXGIAdapter1_GetDesc1(a, &d);
        printf("Adapter %u: %ls\n  vendor 0x%04X  device 0x%04X  revision %u\n", i, d.Description, d.VendorId, d.DeviceId, d.Revision);
        printf("  video memory %llu MB  shared %llu MB\n", (unsigned long long)d.DedicatedVideoMemory >> 20,
               (unsigned long long)d.SharedSystemMemory >> 20);
        d3d10_info(a);
        IDXGIAdapter1_Release(a);
        i++;
    }
    if (!i) printf("no adapter (0x%08lX)\n", (unsigned long)hr);
    IDXGIFactory1_Release(f);
    return !i;
}
