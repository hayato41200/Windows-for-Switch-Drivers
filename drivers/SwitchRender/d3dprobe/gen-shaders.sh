#!/bin/sh
# Compiles tri.hlsl / w6f.hlsl / w6g.hlsl into headers with the WDK fxc (run on the build PC).
cd "$(dirname "$0")"
FXC="/c/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/fxc.exe"
"$FXC" //nologo //T vs_5_0 //E vs_main //Vn g_triVs //Fh tri_vs.h tri.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_main //Vn g_triPs //Fh tri_ps.h tri.hlsl || exit 1
"$FXC" //nologo //T vs_5_0 //E vs_main //Vn g_w6fVs //Fh w6f_vs.h w6f.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_tex //Vn g_w6fPsTex //Fh w6f_pstex.h w6f.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_col //Vn g_w6fPsCol //Fh w6f_pscol.h w6f.hlsl || exit 1
"$FXC" //nologo //T cs_5_0 //E cs_buf //Vn g_w6gCsBuf //Fh w6g_csbuf.h w6g.hlsl || exit 1
"$FXC" //nologo //T cs_5_0 //E cs_tex //Vn g_w6gCsTex //Fh w6g_cstex.h w6g.hlsl || exit 1
"$FXC" //nologo //T vs_5_0 //E vs_tess //Vn g_w6gVs //Fh w6g_vs.h w6g.hlsl || exit 1
"$FXC" //nologo //T hs_5_0 //E hs_main //Vn g_w6gHs //Fh w6g_hs.h w6g.hlsl || exit 1
"$FXC" //nologo //T ds_5_0 //E ds_main //Vn g_w6gDs //Fh w6g_ds.h w6g.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_count //Vn g_w6gPs //Fh w6g_ps.h w6g.hlsl || exit 1
