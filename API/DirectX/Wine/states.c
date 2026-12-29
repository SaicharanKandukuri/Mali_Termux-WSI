/* Alpha blending, scissor and no culling: a half transparent blue triangle over an opaque orange one. */
#include "demo.h"
static ID3D10BlendState* blend;
static void draw(int frame) {
    const float f[4] = { 0, 0, 0, 0 };
    ID3D10Device_OMSetBlendState(dev, NULL, f, 0xFFFFFFFF);
    ID3D10Device_Draw(dev, 3, 0);
    ID3D10Device_OMSetBlendState(dev, blend, f, 0xFFFFFFFF);
    ID3D10Device_Draw(dev, 3, 3);
}
int main(void) {
    init("States - Mali");
    const D3D10_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
        { "COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, 12, D3D10_INPUT_PER_VERTEX_DATA, 0 } };
    shaders("struct V { float4 pos : SV_Position; float4 col : COLOR; };"
            "V vs(float3 p : POSITION, float4 c : COLOR) { V o; o.pos = float4(p, 1); o.col = c; return o; }"
            "float4 ps(V i) : SV_Target { return i.col; }", el, 2);
#define O 1,0.5f,0,1
#define B 0,0.4f,1,0.5f
    const float v[] = { -0.3f,0.8f,0.5f, O,   0.4f,-0.6f,0.5f, O,   -0.9f,-0.6f,0.5f, O,
                         0.3f,0.6f,0.4f, B,   0.9f,-0.8f,0.4f, B,   -0.4f,-0.8f,0.4f, B };
    ID3D10Buffer* vb = buffer(v, sizeof v, D3D10_BIND_VERTEX_BUFFER, D3D10_USAGE_DEFAULT);
    const UINT stride = 28, offset = 0;
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    D3D10_BLEND_DESC bd = { 0 };
    bd.BlendEnable[0] = TRUE; bd.SrcBlend = D3D10_BLEND_SRC_ALPHA; bd.DestBlend = D3D10_BLEND_INV_SRC_ALPHA;
    bd.BlendOp = D3D10_BLEND_OP_ADD; bd.SrcBlendAlpha = D3D10_BLEND_ONE; bd.DestBlendAlpha = D3D10_BLEND_ZERO;
    bd.BlendOpAlpha = D3D10_BLEND_OP_ADD; bd.RenderTargetWriteMask[0] = D3D10_COLOR_WRITE_ENABLE_ALL;
    CHECK(ID3D10Device_CreateBlendState(dev, &bd, &blend));
    D3D10_RASTERIZER_DESC rd = { D3D10_FILL_SOLID, D3D10_CULL_NONE, FALSE, 0, 0, 0, TRUE, TRUE, FALSE, FALSE };
    ID3D10RasterizerState* rs;
    CHECK(ID3D10Device_CreateRasterizerState(dev, &rd, &rs));
    ID3D10Device_RSSetState(dev, rs);
    const D3D10_RECT sc_rect = { 0, 0, 640, 400 };           /* cuts off the bottom */
    ID3D10Device_RSSetScissorRects(dev, 1, &sc_rect);
    run(draw);
    return 0;
}
