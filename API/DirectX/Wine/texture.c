/* Textured quad: 8x8 checkerboard with a red top-left texel block, point sampler. */
#include "demo.h"
static void draw(int frame) { ID3D10Device_Draw(dev, 6, 0); }
int main(void) {
    init("Texture - Mali");
    const D3D10_INPUT_ELEMENT_DESC el[] = {
        { "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 },
        { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 8, D3D10_INPUT_PER_VERTEX_DATA, 0 } };
    shaders("Texture2D tex : register(t0); SamplerState smp : register(s0);"
            "struct V { float4 pos : SV_Position; float2 uv : TEXCOORD; };"
            "V vs(float2 p : POSITION, float2 uv : TEXCOORD) { V o; o.pos = float4(p, 0.5, 1); o.uv = uv; return o; }"
            "float4 ps(V i) : SV_Target { return tex.Sample(smp, i.uv); }", el, 2);
    const float v[] = { -0.6f,0.8f, 0,0,   0.6f,0.8f, 1,0,   -0.6f,-0.8f, 0,1,
                        -0.6f,-0.8f, 0,1,  0.6f,0.8f, 1,0,    0.6f,-0.8f, 1,1 };
    ID3D10Buffer* vb = buffer(v, sizeof v, D3D10_BIND_VERTEX_BUFFER, D3D10_USAGE_DEFAULT);
    const UINT stride = 16, offset = 0;
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    DWORD px[64];                                       /* 0xAABBGGRR */
    for (int i = 0; i < 64; i++) px[i] = ((i % 8) + i / 8) & 1 ? 0xFFFFFFFF : 0xFF404040;
    px[0] = px[1] = px[8] = px[9] = 0xFF0000FF;
    D3D10_TEXTURE2D_DESC td = { 8, 8, 1, 1, DXGI_FORMAT_R8G8B8A8_UNORM, { 1, 0 }, D3D10_USAGE_DEFAULT, D3D10_BIND_SHADER_RESOURCE, 0, 0 };
    D3D10_SUBRESOURCE_DATA sd = { px, 32, 0 };
    ID3D10Texture2D* tex; ID3D10ShaderResourceView* srv; ID3D10SamplerState* smp;
    CHECK(ID3D10Device_CreateTexture2D(dev, &td, &sd, &tex));
    CHECK(ID3D10Device_CreateShaderResourceView(dev, (ID3D10Resource*)tex, NULL, &srv));
    D3D10_SAMPLER_DESC s = { D3D10_FILTER_MIN_MAG_MIP_POINT, D3D10_TEXTURE_ADDRESS_CLAMP, D3D10_TEXTURE_ADDRESS_CLAMP,
                             D3D10_TEXTURE_ADDRESS_CLAMP, 0, 1, D3D10_COMPARISON_NEVER, { 0, 0, 0, 0 }, 0, 1000 };
    CHECK(ID3D10Device_CreateSamplerState(dev, &s, &smp));
    ID3D10Device_PSSetShaderResources(dev, 0, 1, &srv);
    ID3D10Device_PSSetSamplers(dev, 0, 1, &smp);
    run(draw);
    return 0;
}
