# Dot-source before building Mesa for H3: . D:\Codex\h3\env.ps1
$env:RUSTUP_HOME = 'D:\Codex\h3\rust\rustup'
$env:CARGO_HOME = 'D:\Codex\h3\rust\cargo'
$env:LIBCLANG_PATH = 'C:\Program Files\LLVM\bin'
$env:PATH = "D:\Codex\h3\venv\Scripts;D:\Codex\h3\tools\llvm-mingw-20261117-ucrt-x86_64\bin;D:\Codex\h3\rust\cargo\bin;$env:PATH"

# rustup proxies deadlock when ninja starts many rustfmt at once: use the toolchain binaries directly
$env:PATH = "D:\Codex\h3\rust\rustup\toolchains\stable-x86_64-pc-windows-gnullvm\bin;$env:PATH"
$env:RUSTUP_TOOLCHAIN = 'stable-x86_64-pc-windows-gnullvm'

# Japanese code page (cp932) breaks Mesa's generators piping (c) to rustfmt: hang
$env:PYTHONUTF8 = '1'
$env:PYTHONIOENCODING = 'utf-8'
