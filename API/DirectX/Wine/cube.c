/* Rotating cube: index buffer, dynamic constant buffer (Map), depth, back-face culling. */
#include "demo.h"
static ID3D10Buffer* cb;
static void draw(int frame) {
    float* p;
    CHECK(ID3D10Buffer_Map(cb, D3D10_MAP_WRITE_DISCARD, 0, (void**)&p));
    p[0] = frame * 0.02f; p[1] = 640.0f / 480.0f; p[2] = p[3] = 0;
    ID3D10Buffer_Unmap(cb);
    ID3D10Device_DrawIndexed(dev, 36, 0, 0);
}
int main(void) {
    init("Cube - Mali");
    const D3D10_INPUT_ELEMENT_DESC el = { "POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0, D3D10_INPUT_PER_VERTEX_DATA, 0 };
    shaders("cbuffer C : register(b0) { float angle; float aspect; float2 pad; };"
            "struct V { float4 pos : SV_Position; float3 col : COLOR; };"
            "V vs(float3 p : POSITION) { V o; float s = sin(angle), c = cos(angle), t = sin(0.5), u = cos(0.5);"
            "  float3 a = float3(c * p.x + s * p.z, p.y, c * p.z - s * p.x);"
            "  float3 b = float3(a.x, u * a.y + t * a.z, u * a.z - t * a.y); float z = b.z + 5;"
            "  o.pos = float4(b.x * 2.4 / aspect, b.y * 2.4, (z - 1) * 1.111, z); o.col = p * 0.5 + 0.5; return o; }"
            "float4 ps(V i) : SV_Target { return float4(i.col, 1); }", &el, 1);
    const float v[24] = { -1,-1,-1,  1,-1,-1,  -1,1,-1,  1,1,-1,  -1,-1,1,  1,-1,1,  -1,1,1,  1,1,1 };
    const WORD idx[36] = { 0,2,3, 0,3,1,  5,7,6, 5,6,4,  4,6,2, 4,2,0,  1,3,7, 1,7,5,  2,6,7, 2,7,3,  4,0,1, 4,1,5 };
    ID3D10Buffer* vb = buffer(v, sizeof v, D3D10_BIND_VERTEX_BUFFER, D3D10_USAGE_DEFAULT);
    const UINT stride = 12, offset = 0;
    ID3D10Device_IASetVertexBuffers(dev, 0, 1, &vb, &stride, &offset);
    ID3D10Device_IASetIndexBuffer(dev, buffer(idx, sizeof idx, D3D10_BIND_INDEX_BUFFER, D3D10_USAGE_DEFAULT), DXGI_FORMAT_R16_UINT, 0);
    cb = buffer(NULL, 16, D3D10_BIND_CONSTANT_BUFFER, D3D10_USAGE_DYNAMIC);
    ID3D10Device_VSSetConstantBuffers(dev, 0, 1, &cb);
    run(draw);
    return 0;
}
