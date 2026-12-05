// W6f: full-screen triangle from SV_VertexID at depth cb.zw.x; textured or solid.
cbuffer C : register(b0) { float4 col; float4 zw; };
Texture2D tex : register(t0);
SamplerState samp : register(s0);
struct VsOut { float4 pos : SV_Position; float2 uv : TEXCOORD0; };
VsOut vs_main(uint id : SV_VertexID)
{
    VsOut o;
    float2 uv = float2((id << 1) & 2, id & 2);
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), zw.x, 1);
    o.uv = uv;
    return o;
}
float4 ps_tex(VsOut i) : SV_Target { return tex.Sample(samp, i.uv); }
float4 ps_col(VsOut i) : SV_Target { return col; }
