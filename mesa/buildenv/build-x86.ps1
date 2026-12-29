param([string]$Kind = 'x86')
. D:\Codex\h3\env.ps1
$env:PATH = "D:\Codex\h3\build-host\src\compiler\clc;D:\Codex\h3\build-host\src\compiler\spirv;$env:PATH"
$b = "D:\Codex\h3\build-$Kind"
if (-not (Test-Path "$b\build.ninja")) {
  $o = 'vulkan-drivers=nouveau','gallium-drivers=','platforms=windows','llvm=disabled','opengl=false','gles1=disabled','gles2=disabled','glx=disabled','egl=disabled','zstd=disabled','valgrind=disabled','libunwind=disabled','mesa-clc=system','precomp-compiler=system','build-tests=false' | ForEach-Object { "-D$_" }
  meson setup $b D:\Codex\h3\mesa --buildtype release --cross-file "D:\Codex\h3\cross-$Kind.ini" --native-file D:\Codex\h3\native.ini @o > "D:\Codex\h3\setup-$Kind.log" 2>&1
  "setup $LASTEXITCODE" }
cmd /c "ninja -C $b -k 0 -j 8 src/nouveau/vulkan/vulkan_nouveau.dll > D:\Codex\h3\nb-$Kind.log 2>&1"
"exit $LASTEXITCODE"
