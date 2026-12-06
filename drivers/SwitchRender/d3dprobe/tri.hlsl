// W6e triangle: position in, constant green out. Compiled by gen-shaders.sh (fxc).
struct VsIn { float2 pos : POSITION; float4 col : COLOR; };
struct VsOut { float4 pos : SV_Position; float4 col : COLOR; };
VsOut vs_main(VsIn i) { VsOut o; o.pos = float4(i.pos, 0.0, 1.0); o.col = i.col; return o; }
float4 ps_main(VsOut i) : SV_Target { return i.col; }
