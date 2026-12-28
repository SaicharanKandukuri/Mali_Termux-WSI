// Animated clear in an X11 window (Termux:X11) through the DXGI-style swap chain.
#include "dxgi_so.h"
#include <X11/Xlib.h>
#include <cstdio>
#include <unistd.h>

int main() {
    Display* d = XOpenDisplay(nullptr);
    if (!d) { std::fprintf(stderr, "no X display (export DISPLAY=:0)\n"); return 1; }
    Window win = XCreateSimpleWindow(d, DefaultRootWindow(d), 0, 0, 320, 240, 0, 0, 0);
    XMapWindow(d, win);
    XSync(d, False);

    d3dc_device dev = d3dc_create();
    if (!dev) return 1;
    dxgi_swapchain_desc desc{};
    desc.width = 320; desc.height = 240; desc.format = 28;   // R8G8B8A8_UNORM
    desc.window_type = DXGI_SO_WINDOW_X11; desc.display = d; desc.window = win;
    dxgi_swapchain sc = nullptr;
    int32_t hr = dxgi_create_swapchain(dev, &desc, &sc);
    if (hr) { std::fprintf(stderr, "create_swapchain 0x%08X\n", unsigned(hr)); return 1; }
    d3dc_handle bb = 0;
    dxgi_get_buffer(sc, 0, &bb);
    d3dc_handle rtv = d3dc_create_rtv(dev, bb, 0, 0, 1);

    for (int i = 0; i < 300; i++) {
        const float t = float(i % 100) / 100.0f;
        const float color[4] = { t, 0.2f, 1.0f - t, 1.0f };
        d3dc_clear_render_target_view(dev, rtv, color);
        hr = dxgi_present(sc, 1, 0);
        if (hr < 0) { std::fprintf(stderr, "present 0x%08X\n", unsigned(hr)); break; }
        usleep(16000);
    }
    d3dc_destroy_view(dev, rtv);
    dxgi_release_swapchain(sc);
    d3dc_destroy(dev);
    XCloseDisplay(d);
    return hr < 0;
}
