// W6g: compute (buffer + texture UAVs), tessellation, pixel shader UAV counter.
cbuffer C : register(b0) { uint base; uint add; uint2 pad; };
StructuredBuffer<uint> inb : register(t0);
RWStructuredBuffer<uint> outb : register(u0);
RWTexture2D<uint> outt : register(u0);

[numthreads(64, 1, 1)]
void cs_buf(uint3 id : SV_DispatchThreadID)
{
    uint i = base + id.x;
    outb[i] = inb[i] * 3 + add;
}

[numthreads(8, 8, 1)]
void cs_tex(uint3 id : SV_DispatchThreadID)
{
    outt[id.xy] = id.x + id.y * 64 + 1000;
}

struct VsIn { float2 pos : POSITION; };
struct CP { float4 pos : POS; };
CP vs_tess(VsIn i)
{
    CP o;
    o.pos = float4(i.pos, 0, 1);
    return o;
}

struct PC { float e[3] : SV_TessFactor; float inside : SV_InsideTessFactor; };
PC hs_const(InputPatch<CP, 3> p)
{
    PC o;
    o.e[0] = 4; o.e[1] = 4; o.e[2] = 4;
    o.inside = 4;
    return o;
}

[domain("tri")]
[partitioning("integer")]
[outputtopology("triangle_cw")]
[outputcontrolpoints(3)]
[patchconstantfunc("hs_const")]
CP hs_main(InputPatch<CP, 3> p, uint i : SV_OutputControlPointID)
{
    return p[i];
}

struct DsOut { float4 pos : SV_Position; };
[domain("tri")]
DsOut ds_main(PC pc, float3 b : SV_DomainLocation, const OutputPatch<CP, 3> p)
{
    DsOut o;
    o.pos = p[0].pos * b.x + p[1].pos * b.y + p[2].pos * b.z;
    return o;
}

RWStructuredBuffer<uint> counter : register(u1);
float4 ps_count(DsOut i) : SV_Target
{
    InterlockedAdd(counter[0], 1);
    return float4(0, 1, 0, 1);
}
