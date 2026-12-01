# Mesa NVK を Windows ARM64（switchgpu）で動かすための作業場所

H3 の段階で使う Mesa（Vulkan の NVK）への修正と、ビルドの設定をここに置きます。Mesa 本体（大きいので）はこのリポジトリには入れず、**パッチ**として持ちます。

- `patches/` … Mesa `mesa-26.3.1` に当てるパッチ（`git apply` で当てる）。中身は次のとおり。
  - `src/nouveau/vulkan/nvkmd/swgpu/` … NVK のカーネル層の switchgpu 版（新規、MIT）。switchgpu の IOCTL（`drivers/SwitchGpu/src/swgpu-uapi.h` と同じ内容の `swgpu_uapi.h`）を使う。
  - Windows で通すための小さな修正: `mesa_clc` の SPIR-V をバイナリで書く（`"wb"`）、nouveau の winsys（Linux の drm）を Windows では外す、`sys/mman.h` などの Linux ヘッダー、`FALSE` マクロの衝突、ELF の build-id の代わり、DRM modifier のフィールド、`vk_drm_syncobj_copy_payloads`、DLL の書き出し（`.def`）。
  - Windows でのデバイスの見つけ方（`nvk_instance.c` の enumerate）。
  - Windows のウィンドウ表示（`wsi_common_win32.cpp`）: D3D12 が無いときの CPU 経由の表示（GDI の StretchBlt）で、GPU の描画とコピーが終わるのを待ってから読む（元のコードはソフトウェアのデバイスでしか待たない）。失敗の段階を stderr に出す（`SWGPU_TRACE` があるときは作成のたびにも出す）。
  - NVK の Windows の WSI: `NVK_USE_WSI_PLATFORM` に Windows を足し、`VK_KHR_win32_surface` を出す。Windows の WSI に無い present id / wait / timing は出さない。
  - `wsi_device_options.win32_no_dxgi`（NVK が有効にする）: WSI の初期化で DXGI.DLL と DirectComposition を読み込まない。DXVK の下では DXGI.DLL が DXVK 自身の dxgi.dll なので、読み込むと Vulkan の初期化が入れ子になって止まる（H6 で見つけた）。
  - Windows では `NVK_I_WANT_A_BROKEN_VULKAN_DRIVER` を求めない（このビルドは Switch の GM20B 専用。試験用の実装である旨の警告は出す）。
  - 調査用の切り替え `NVK_SWGPU_NO_SET_CBUF=1`: H5 の UBO の回避策を切る（初期値は回避策あり）。
  - GM20B（switchgpu）向けの回避策（H5 で見つけたもの）:
    - 描画シェーダーが記述子セットのメモリーをグローバル読み込みすると 0 が返る（compute では起きない。原因は未解決）。UBO の記述子は、記述子セットを定数バッファーとして結び付けて LDC で読む（`nvk_nir_lower_descriptors.c`）。
    - 3D の初期化で MME shadow RAM を TRACK_WITH_FILTER にし、CB0 はマクロを通さず直接選ぶ（`nvk_cmd_draw.c`）。どちらも原因の切り分け中に入れたもので、効果は確かめていないが、試験に通った形のまま残している。
    - コピーエンジンでの待ち合わせ（長さ 0 のコピー）の前に、読み書きのアドレスをゼロページに向ける（`nvk_cmd_buffer.c`）。同上。
  - 調査用: `SWGPU_TRACE=<file>` で nvkmd/swgpu の投入・待ち・同期・メモリー確保・VM_BIND を記録し、例外が起きたらモジュールとオフセットを残す。このとき `vk_error*()` のメッセージも stderr に出す。
  - `nvkmd_swgpu.c`: 長さ 0 の投入は飛ばす。ドライバーが「使用中」や「掃除の時間切れ」を返したら、VM_BIND と EXEC をやり直す。
- `buildenv/` … ビルド環境の設定。
  - `env.ps1` … dot-source して使う（PATH、Rust、`PYTHONUTF8=1` など）。
  - `cross-arm64.ini` / `native.ini` … meson のクロス設定（llvm-mingw、aarch64-w64-mingw32、`-mno-ms-bitfields`）。
  - `build-host.sh` … MSYS2 mingw64 でホスト用の `mesa_clc` / `vtn_bindgen2` を作る。
  - `deps/` … `sys/ioccom.h` の互換ヘッダー、bindgen 用の `endian.h`、libelf の `.pc`。
  - `build-vk.sh` は、キット用のローダー（管理者でも `VK_DRIVER_FILES` が効く版）と、`System32` に入れる標準のローダー（`b-loader-sys`）の 2 つを作る。
  - `build-vk.sh` / `build-cube.sh` … Khronos の Vulkan ローダー・vulkaninfo・vkcube を ARM64 向けにビルドする（`toolchain-arm64.cmake`）。
  - `package.ps1` … 出来上がった `vulkan_nouveau.dll`、Khronos の `vulkan-1.dll`、`vulkaninfo.exe`、`vkcube.exe`、H4 の `vkh4.exe` を `build\Vulkan-arm64` に集める。`drivers\SwitchGpu\build.ps1` は、このフォルダーがあればキットの `vulkan` フォルダーに入れる。

## ビルドの手順（この PC で確かめた手順）

1. 道具（すべて `D:\Codex\h3` の中。システムの PATH は変えない）
   - llvm-mingw 20261117（ucrt-x86_64）、Rust 1.100（ホスト `x86_64-pc-windows-gnullvm`、ターゲット `aarch64-pc-windows-gnullvm`、`--no-modify-path`）、`cargo install bindgen-cli cbindgen`、`rustup component add rustfmt`、Python の venv（meson、ninja、mako、pyyaml、packaging）。
   - MSYS2: mingw64 の llvm/clang 22、libclc、spirv-llvm-translator、spirv-tools、cmake、pkgconf、msys の bison/flex、clangarm64 の libelf（`deps\libelf` にコピーして使う）。
2. Mesa の取得とパッチ: `git clone --depth 1 --branch mesa-26.3.1 https://gitlab.freedesktop.org/mesa/mesa.git` → `git apply <このフォルダー>\patches\*.patch`
3. ホスト用の道具: `bash build-host.sh`（MSYS2 の bash で）。できた exe の横に、MSYS2 mingw64 の DLL をコピーする（`ldd` で調べる）。
4. ARM64 の NVK: `. env.ps1` のあと `meson setup ..\build-arm64 --cross-file cross-arm64.ini --native-file native.ini -Dvulkan-drivers=nouveau -Dgallium-drivers= -Dplatforms=windows -Dbuildtype=release -Dllvm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dmesa-clc=system -Dprecomp-compiler=system -Dbuild-tests=false` → `ninja`。結果は `src\nouveau\vulkan\vulkan_nouveau.dll`。
5. Khronos の loader と vulkaninfo: `vulkan-sdk-1.4.363.0` の Vulkan-Headers / Vulkan-Loader / Vulkan-Tools を、同じ llvm-mingw の CMake ツールチェーンでビルドする。
6. `package.ps1` → `drivers\SwitchGpu\build.ps1` → `publish-share.ps1`。

## はまったところ

- **日本語のコードページ（cp932）**: Mesa の生成スクリプトが © を rustfmt に渡すところで失敗し、rustfmt が入力待ちのまま止まる。`PYTHONUTF8=1` で直る。
- **rustup の中継プログラム**が、ninja から同時に 10 個起動されると固まる。ツールチェーンの rustc / rustfmt を直接 PATH に置く。
- meson の `--reconfigure` では、クロスファイルの `c_args` は読み直されない。クロスファイルを変えたら `--wipe` する。
- MSYS2 clangarm64 の include を丸ごと入れると、llvm-mingw の Windows ヘッダーとぶつかる（pragma pack のエラー）。libelf だけを別のフォルダーに置く。
- NVK はそのままでは Tegra を断る。Switch では `NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1` が必要（`Vk.cmd` が設定する）。

## ライセンス

- Mesa（NVK、nvkmd/swgpu を含む）: MIT。
- Khronos Vulkan-Loader / Vulkan-Tools: Apache-2.0（キットに入れるバイナリだけ。ソースはここに入れない）。
- NVIDIA のファームウェアは今後も配布しない（利用者が linux-firmware から取り込む）。

## DXVK（H6）

- `buildenv/dxvk/build-dxvk.ps1` … DXVK 2.7.1 を ARM64 向けにビルドする。ソースが無ければ取得して、`dxvk-2.7.1-libcxx22.patch`（llvm-mingw の新しい libc++ で通すための 2 か所の修正）を当てる。必要なもの: git、MSYS2 mingw64 の glslang（`pacman -S mingw-w64-x86_64-glslang`）、上の H3 のビルド環境。
- `buildenv/dxvk/build-winarm64.txt.in` … meson のクロス設定のひな形（llvm-mingw の場所は `build-dxvk.ps1` が埋める）。
- 出来た `d3d11.dll`・`dxgi.dll`・`d3d9.dll`・`d3d10core.dll` は、`package.ps1` がキットの `vulkan` に入れる。DXVK は zlib ライセンス。
