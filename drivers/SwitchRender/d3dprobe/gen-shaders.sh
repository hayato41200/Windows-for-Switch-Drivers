#!/bin/sh
# Compiles tri.hlsl / w6f.hlsl into headers with the WDK fxc (run on the build PC).
cd "$(dirname "$0")"
FXC="/c/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/fxc.exe"
"$FXC" //nologo //T vs_5_0 //E vs_main //Vn g_triVs //Fh tri_vs.h tri.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_main //Vn g_triPs //Fh tri_ps.h tri.hlsl || exit 1
"$FXC" //nologo //T vs_5_0 //E vs_main //Vn g_w6fVs //Fh w6f_vs.h w6f.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_tex //Vn g_w6fPsTex //Fh w6f_pstex.h w6f.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_col //Vn g_w6fPsCol //Fh w6f_pscol.h w6f.hlsl || exit 1
