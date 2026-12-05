#!/bin/sh
# Compiles tri.hlsl into tri_vs.h / tri_ps.h with the WDK fxc (run on the build PC).
cd "$(dirname "$0")"
FXC="/c/Program Files (x86)/Windows Kits/10/bin/10.0.26100.0/x64/fxc.exe"
"$FXC" //nologo //T vs_5_0 //E vs_main //Vn g_triVs //Fh tri_vs.h tri.hlsl || exit 1
"$FXC" //nologo //T ps_5_0 //E ps_main //Vn g_triPs //Fh tri_ps.h tri.hlsl || exit 1
