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
  - GM20B（switchgpu）向けの対策（H5 で見つけたもの）:
    - **ルート表を描画ごとにメモリーに書き出して c[0] として結び付ける**（`nvk_cmd_draw.c` の `nvk_swgpu_flush_root_upload`）。この環境では、描画シェーダーから LOAD_CONSTANT_BUFFER で CB0 に書いた値が見えない（記述子セットのアドレスや BaseInstance が 0 に読める。CB0 のメモリーには正しい値が入っている。ルート表の位置をずらしても、WFI やキャッシュ破棄をしても同じ）。ルート表が変わったときだけ、CPU 側の写しをコマンドバッファーのアップロード領域に書き出し、5 つのグループの c[0] として結び付ける。直接の描画（Draw / DrawIndexed / Multi）では、BaseVertex・BaseInstance・DrawIndex も CPU から写しに入れる。H5 の最初の回避策（記述子セットを定数バッファーとして結び付ける）は、これで要らなくなったので外した。
    - 残る制限: 間接描画（Indirect）の BaseVertex・BaseInstance・DrawIndex、マルチビューの ViewIndex、サンプルシェーディング時のサンプルマスクは、MME マクロが CB0 に書く値なので 0 に読める。
    - 原因（なぜ CB0 の更新が描画シェーダーから見えないのか）は未解決。GR のコンテキストか、定数バッファー更新の仕組みの設定が疑わしい。`NVK_SWGPU_CB_UPDATES=1` で元の CB0 更新に戻せる（調査用）。
    - 3D の初期化で MME shadow RAM を TRACK_WITH_FILTER にし、CB0 はマクロを通さず直接選ぶ（`nvk_cmd_draw.c`）。どちらも原因の切り分け中に入れたもので、効果は確かめていないが、試験に通った形のまま残している。
    - コピーエンジンでの待ち合わせ（長さ 0 のコピー）の前に、読み書きのアドレスをゼロページに向ける（`nvk_cmd_buffer.c`）。同上。
  - 調査用: `SWGPU_TRACE=<file>` で nvkmd/swgpu の投入・待ち・同期・メモリー確保・VM_BIND を記録し、例外が起きたらモジュールとオフセットを残す。このとき `vk_error*()` のメッセージも stderr に出す。
  - 調査用（W8b3、キット 0.26.4）: `C:\Users\Public\swidd\swgpu-diag.txt` があるとき、直前の命令列 64 個・VM_BIND 256 回・投入とフェンスの対応を覚えておく。ドライバーがコンテキストを失ったと伝えたら、`C:\Users\Public\swidd\fault-<exe>-<pid>-<n>.txt` に書き出す（命令列は `vk_push_print` で読める形にする）。
  - `nvkmd_swgpu.c`: 長さ 0 の投入は飛ばす。ドライバーが「使用中」や「掃除の時間切れ」を返したら、VM_BIND と EXEC をやり直す。
  - シェーダーの高速化（switchdisplay 1.13.57 から）:
    - 定数バッファーをハードウェアの定数バッファーとして結び付ける（`nvk_cmd_buffer.c`、`nvk_nir_lower_descriptors.c`）。元の NVK は Turing より前ではこれをせず、読むたびに範囲の確認とメモリーの読み込みをしていた。`NVK_SWGPU_BIND_UBOS=0` で元に戻せる。
    - 範囲を確認するメモリーの読み込みから分岐をなくす（`nvk_nir_flatten_bounded_loads.c`）。範囲外のときは GPU アドレス 0 の読み取り専用のゼロページを読むので、switchgpu 0.23.4 以降が必要。`NVK_SWGPU_FLATTEN_LOADS=0` で元に戻せる。
    - 64 KB の定数バッファーで、配列の要素の一部を読むときの範囲の計算を直す（元のコードは大きく見積もり、専用の経路を使わなかった）。
  - 調査用: `-DSWGPU_FAKE` でビルドすると、GPU の無い PC でシェーダーのコンパイル結果を調べられる（配布には使わない）。
  - シェーダーの保存（`swgpu_shader_store.c`、switchdisplay 1.13.39 から）: Mesa 標準のディスクキャッシュは Windows に無いので、コンパイル済みのシェーダーをプログラムごとに保存する（上限 64 MB）。`vulkan_nouveau.dll` が変わると作り直す。止めるときは `C:\Users\Public\swrumd-shaderstore-off.txt` を置く。
  - 記録の書き込み（`swgpu_alog.h`、1.13.40 から）: 記録はメモリーにため、別のスレッドがファイルに書く。SD カードが混んでいるときに、描画が書き込みを待って数秒止まるのを防ぐ。`drivers/SwitchRender/umd/alog.h` と同じ内容なので、直すときは両方を直す。投入ごとの細かい記録は、swrumd から使うときは出さない（`SWGPU_TRACE_QUIET=1`）。出すには `C:\Users\Public\swrumd-nvktrace.txt` を置く。
- `buildenv/` … ビルド環境の設定。
  - `env.ps1` … dot-source して使う（PATH、Rust、`PYTHONUTF8=1` など）。
  - `cross-arm64.ini` / `native.ini` … meson のクロス設定（llvm-mingw、aarch64-w64-mingw32、`-mno-ms-bitfields`）。
  - `build-host.sh` … MSYS2 mingw64 でホスト用の `mesa_clc` / `vtn_bindgen2` を作る。
  - `deps/` … `sys/ioccom.h` の互換ヘッダー、bindgen 用の `endian.h`。
  - `build-vk.sh` は、キット用のローダー（管理者でも `VK_DRIVER_FILES` が効く版）と、Windows に入れる標準のローダー（`b-loader-sys`、`-x64`、`-x86`）を作る。`System32\vulkan-1.dll` 自体は転送だけの ARM64X で、`drivers/SwitchRender/umd/build-umd.sh` が作る。
  - `build-vk.sh` / `build-cube.sh` … Khronos の Vulkan ローダー・vulkaninfo・vkcube を ARM64 向けにビルドする（`toolchain-arm64.cmake`）。
  - `package.ps1` … 出来上がった `vulkan_nouveau.dll`、Khronos の `vulkan-1.dll`、`vulkaninfo.exe`、`vkcube.exe`、H4 の `vkh4.exe` を `build\Vulkan-arm64` に集める。`drivers\SwitchGpu\build.ps1` は、このフォルダーがあればキットの `vulkan` フォルダーに入れる。

## ビルドの手順（この PC で確かめた手順）

1. 道具（すべて `D:\Codex\h3` の中。システムの PATH は変えない）
   - llvm-mingw 20261117（ucrt-x86_64）、Rust 1.100（ホスト `x86_64-pc-windows-gnullvm`、ターゲット `aarch64-pc-windows-gnullvm`、`--no-modify-path`）、`cargo install bindgen-cli cbindgen`、`rustup component add rustfmt`、Python の venv（meson、ninja、mako、pyyaml、packaging）。
   - MSYS2: mingw64 の llvm/clang 22、libclc、spirv-llvm-translator、spirv-tools、cmake、pkgconf、msys の bison/flex。
2. Mesa の取得とパッチ: `git clone --depth 1 --branch mesa-26.3.1 https://gitlab.freedesktop.org/mesa/mesa.git` → `git apply <このフォルダー>\patches\*.patch`
3. ホスト用の道具: `bash build-host.sh`（MSYS2 の bash で）。できた exe の横に、MSYS2 mingw64 の DLL をコピーする（`ldd` で調べる）。
4. ARM64 の NVK: `. env.ps1` のあと `meson setup ..\build-arm64 --cross-file cross-arm64.ini --native-file native.ini -Dvulkan-drivers=nouveau -Dgallium-drivers= -Dplatforms=windows -Dbuildtype=release -Dllvm=disabled -Dopengl=false -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dmesa-clc=system -Dprecomp-compiler=system -Dbuild-tests=false` → `ninja`。結果は `src\nouveau\vulkan\vulkan_nouveau.dll`。
5. Khronos の loader と vulkaninfo: `vulkan-sdk-1.4.363.0` の Vulkan-Headers / Vulkan-Loader / Vulkan-Tools を、同じ llvm-mingw の CMake ツールチェーンでビルドする。Vulkan-Tools には先に `patches\vulkan-tools\vulkaninfo-mingw.patch` を当てる（MinGW でビルドした vulkaninfo が、ウィンドウを作るところで落ちるのを直す）。
6. `package.ps1` → `drivers\SwitchGpu\build.ps1` → `publish-share.ps1`。

## はまったところ

- **日本語のコードページ（cp932）**: Mesa の生成スクリプトが © を rustfmt に渡すところで失敗し、rustfmt が入力待ちのまま止まる。`PYTHONUTF8=1` で直る。
- **rustup の中継プログラム**が、ninja から同時に 10 個起動されると固まる。ツールチェーンの rustc / rustfmt を直接 PATH に置く。
- meson の `--reconfigure` では、クロスファイルの `c_args` は読み直されない。クロスファイルを変えたら `--wipe` する。
- libelf（LGPL）は使わない（2026-12-20 から）。NVK では CUDA のバイナリの読み込み（`VK_NVX_binary_import`）だけが使うので、Windows のビルドではその機能ごと外した。
- NVK はそのままでは Tegra を断る。Switch では `NVK_I_WANT_A_BROKEN_VULKAN_DRIVER=1` が必要（`Vk.cmd` が設定する）。

## ライセンス

- Mesa（NVK、nvkmd/swgpu を含む）: MIT。
- Khronos Vulkan-Loader / Vulkan-Tools: Apache-2.0（キットに入れるバイナリだけ。ソースはここに入れない）。
- NVIDIA のファームウェアは今後も配布しない（利用者が linux-firmware から取り込む）。

## DXVK（H6）

- `buildenv/dxvk/build-dxvk.ps1` … DXVK 2.7.1 を ARM64 向けにビルドする。ソースが無ければ取得して、`dxvk-2.7.1-libcxx22.patch`（llvm-mingw の新しい libc++ で通すための 2 か所の修正）、`dxvk-2.7.1-swgpu-share.patch`（テクスチャーの共有）、`dxvk-2.7.1-nvk-descriptor-sets.patch`（Turing より前の NVK では descriptor buffer を使わない。下の定数バッファーの対策に必要）、`dxvk-2.7.1-out-of-memory.patch`（メモリーを確保できないときに落ちずにエラーを返す）を当てる。必要なもの: git、MSYS2 mingw64 の glslang（`pacman -S mingw-w64-x86_64-glslang`）、上の H3 のビルド環境。
- `buildenv/dxvk/build-winarm64.txt.in` … meson のクロス設定のひな形（llvm-mingw の場所は `build-dxvk.ps1` が埋める）。
- 出来た `d3d11.dll`・`dxgi.dll`・`d3d9.dll`・`d3d10core.dll` は、`package.ps1` がキットの `vulkan` に入れる。DXVK は zlib ライセンス。

## OpenGL（Mesa WGL + Zink、★A）

- 同じ Mesa のツリー（パッチを当てたもの）から、Zink だけを別のフォルダーにビルドする: `meson setup ..\build-arm64-gl --cross-file cross-arm64.ini --native-file native.ini -Dbuildtype=release -Dvulkan-drivers= -Dgallium-drivers=zink -Dplatforms=windows -Dllvm=disabled -Dopengl=true -Dgles1=disabled -Dgles2=disabled -Dglx=disabled -Degl=disabled -Dzstd=disabled -Dvalgrind=disabled -Dlibunwind=disabled -Dbuild-tests=false` → `ninja`。
- `package.ps1` は、`opengl32.dll`・`libgallium_wgl.dll`・`libz-1.dll`、キット用の Vulkan ローダー、試験の `glza.exe`（`drivers\SwitchGpu\vktest`）を、キットの `vulkan\gl` に入れる。キットの `GL.cmd` は `GALLIUM_DRIVER=zink` と NVK の ICD を指定して動かす。
- 状態（2026-12-04）: 実機で動いた。GL 4.5（互換プロファイル）、三角形のピクセルがすべて正しく、800x480 で 58.9 fps（GL.cmd）。
- 止まっていた原因: NVK の meta 処理（クリアやコピー）の終わり（`nvk_meta_end_gfx`）は、SET_ZPASS_PIXEL_COUNT / SET_STATISTICS_COUNTER / SET_RENDER_ENABLE_OVERRIDE を MME シャドウ RAM から再生（MODE_METHOD_REPLAY）して戻す。switchgpu のゴールデンコンテキストではこの RAM が初期化されておらず、ゴミの値が再生されて GR が DATA_ERROR（0x400100 = 0x00100000、0x400704 = 0x1944）で止まっていた。
- 直し方: `nvk_push_draw_state_init` で、この 3 つを MODE_METHOD_TRACK で一度書いて、シャドウ RAM に正しい値を入れる（Windows だけ）。

## 表示の高速化（W1）
- 原因: Windows の表示（CPU 経由、StretchBlt）では、毎フレーム GPU の描画結果を CPU で読んでいた。GPU のメモリーは write-combined で CPU に見えていて、読み込みが約 210 MB/s しか出ず、960x540 の 1 フレーム約 16 ms のうち 9.4 ms がこのコピーだった。
- 直し方:
  - switchgpu 0.21.2: メモリー割り当てに `SWGPU_H3_MEM_CACHED`（CPU からキャッシュ付きで見える）を追加。キャッシュの掃除・無効化は `SWGPU_IOCTL_H3_MEM_SYNC` で、ドライバーがカーネル側の別名に `DC CVAC` / `DC CIVAC` を実行する（Windows のユーザーモードではキャッシュ命令が使えない。`KeFlushIoBuffers` では足りなかった）。
  - Mesa: アプリが vkAllocateMemory で HOST_CACHED（coherent でない）を選んだメモリーだけキャッシュ付きにする（NVK の内部メモリーは write-combined のまま。内部は Flush をしないため）。vkFlush/vkInvalidateMappedMemoryRanges がドライバーの同期を呼ぶ。WSI の読み戻し用バッファーはキャッシュ付きを選び、読む前に無効化する。
- 環境変数: `SWGPU_CACHED=0` で元の write-combined に戻す。`SWGPU_PRESENT=stats` で表示の各段階（待ち、コピー、StretchBlt）の時間を 100 フレームごとに出す（`nowait` / `nocopy` / `noblt` で段階を飛ばせる。測定用）。
- 試験: `vkh5 19`（キャッシュ付きメモリーを GPU と CPU で 40 回やり取りして全部確かめる）、キットの `Present.cmd`。
- 実機（2026-12-04）: vkcube 960x540 約 53 → 115 fps、D3D11 ウィンドウ表示 81 → 126 fps、OpenGL 65 fps、Feat 14/14、キャッシュ試験 0/40 ずれ。
- 残り: GPU の完了待ち（約 2 ms）と StretchBlt（約 1.4 ms）。

## x64 版のビルド（★B）

- NVK: `cross-x64.ini`（`cross-arm64.ini` の aarch64 を x86_64 に変え、bindgen に `-resource-dir=C:/Program Files/LLVM/lib/clang/23` を足したもの）で `build-x64` を作る。オプションは ARM64 と同じ。PATH に `build-host` の `mesa_clc` / `vtn_bindgen2` と `C:\msys64\mingw64in` を足す。
- Vulkan ローダーと vkcube: `vk	oolchain-x64.cmake` で `b-loader-x64` / `b-cube-x64`。
- DXVK: `dxvkuild-winx64-llvm.txt`（llvm-mingw）で `build-dxvk-x64`。
- 試験アプリ: `x86_64-w64-mingw32-clang` で vkh5 / d3dh6 / d3dh6w を `buildktest-x64` に。

## x86（32 ビット）版のビルド（switchdisplay 1.13.58）

- Rust の標準ライブラリを足す: `rustup target add i686-pc-windows-gnullvm --toolchain stable-x86_64-pc-windows-gnullvm`。
- NVK: `buildenv/cross-x86.ini` と `buildenv/build-x86.ps1`（`D:\Codex\h3` に置いて `build-x86.ps1 x86`）で `build-x86` を作る。`pkg_config_libdir` は空のフォルダー（`deps/none-x86/pkgconfig`）を指すこと。空の指定にすると MSYS2 の 64 ビット用ヘッダーが混ざる。
- 32 ビットの Windows の `malloc` は 8 バイト単位なので、`vk_alloc.c` で 16 バイト単位に確保する（`nvk_cmd_buffer` が必要とする）。
- Vulkan ローダー: `buildenv/toolchain-x86.cmake` で `b-loader-x86`（オプションは x64 と同じ）。
- DXVK: `buildenv/dxvk/build-winx86-llvm.txt` で `build-dxvk-x86`。
- 出来た 4 つの DLL と `nouveau_icd.json`（`library_arch` は `"32"`）を `build\Vulkan-x86` に置くと、`drivers\SwitchDisplay\build.ps1` が取り込む。Switch では `SysWOW64\swrumd.dll` と `SysWOW64\swrdxvk` に入る。

## ふつうの OpenGL / Vulkan のアプリへの対応（switchdisplay 1.13.73・1.13.74）

- OpenGL: `build-<arch>-gl` の `libgallium_wgl.dll`（Zink）を `swrgl_*.dll` として入れ、GPU モードのときだけドライバーキーに `OpenGLDriverName` / `Wow` を書く。
- Vulkan: 同じ場所に `VulkanDriverName`（ARM64 と x64 の json）と `VulkanDriverNameWow` を書く。
- `VK_DRIVER_FILES` は、DXVK や Zink が Vulkan のインスタンスを作る間だけ設定して元に戻す（起動した子のプログラムに引き継がれるため）。
- `VK_EXT_descriptor_buffer` は、GM20B では GPU の例外になるので Windows では出さない。
- GPU の L2 キャッシュ（DXVK 以外のデバイス。DXVK は従来どおり全部使う）:
  - ふつうの（タイル化しない）割り当ては L2 を通さない。通すと、CPU が古いクエリ結果を読むことがある。`NVK_SWR_VOL=0/1/2`（既定 2）。
  - 圧縮テクスチャ（BC）も通さない。通すと古い中身が見えることがあり、原因は不明（`gltest bc` で再現する）。`NVK_SWR_BC_L2=1` で通す。
  - 投入の前に書き戻しと破棄、後に書き戻しをする。`NVK_SWR_L2SYNC=0..3`（既定 3）。
- ウィンドウへの表示は専用のスレッドで行う。`SWGPU_PRESENT=sync` で元に戻る。
- 既知の問題: 1 枚ずつの細かい描画を 1 フレームに 1 万回出すような使い方は遅い（約 4.6 fps、`gltest poly`）。描画ごとの待ち（`NVK_SWR_TC=3`、ちらつき対策）と CPU の準備が主な理由。
- パッチは DXVK が 5 つになった（`dxvk-2.7.1-device-lost.patch`: GPU を起動し直したあと、プログラムが待ち続けるのを防ぐ）。
