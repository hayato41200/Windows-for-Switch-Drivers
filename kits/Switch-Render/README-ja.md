# Switch-Render（W3〜W4 試験キット）

GPU（GM20B）を Windows に「描画専用の GPU」として認識させるドライバー `switchrender` の試験キットです。
今のドライバー（switchgpu、画面の switchdisplay）には触らず、別のデバイス（`Root\SwitchWoaRender`）として追加します。

この段階（W3a）では、Windows に WDDM のアダプターとして見えることだけを確かめます。
まだ GPU は動かしません（送られた処理はすぐ「終わった」と返すだけです）。

## 使い方

1. `Install.cmd` を実行します（管理者の確認が出ます）。
   - テスト用の証明書を登録し、デバイスを作り、`switchrender.inf` を入れます。
   - 最後に状態を表示します。
2. 再起動は不要のはずです。結果は `Status.cmd` でもう一度見られます。
3. 外すときは `Remove.cmd` を実行します。

ログは `C:\SwitchWOA-Render.txt` に書かれます。

## 結果の見かた

- `W3 RENDER RESULT PASS` … `switchrender` が WDDM のアダプターとして動いています。
- `W3 RENDER RESULT PASS?` … 描画専用の WDDM 1.3 アダプターは見えるが、ドライバー独自の問い合わせに答えていません。
- `W3 RENDER RESULT FAIL` … アダプターが見えません。`device:` の行の problem 番号と、`DxgkInitialize status` を見ます。

`adapter N:` の行の `type Render`（`Display` なし）と `sources 0` が、描画専用の印です。
`wddm 1300` は WDDM 1.3 です。

## Probe（0.1.4）

0.1.2 と 0.1.3 の結果を比べると、ユーザーモードドライバーの名前（`UserModeDriverName`）がないと、Windows は能力の問い合わせの直後にデバイスを止めることが分かりました。名前があると、コンテキストを作るところまで進みます。

0.1.4 では、この名前を INF で登録します（`swrumd.dll`。中身はまだありません）。`Status` の `UserModeDriverName:` の行で確かめられます。

`Probe.cmd` は、名前がある状態でコンテキストの報告内容などを 7 通り試します。ETW ログは、警告とエラーだけを読むようにしたので、前より早く終わります。

先に `Install.cmd` で 0.1.4 を入れてから、`Probe.cmd` を実行します。

## W4: WDDM 2.0（0.2.0）

0.2.0 から、Windows に WDDM 2.0 の GPU として名乗ります。GPU の仮想アドレスを Windows が管理し、GPU のページテーブル（GM20B の形）をドライバーが書きます。

- ページテーブル用に、連続したメモリーを 32 MB 確保します（足りなければ半分ずつ減らし、1 MB まで。0.2.1 からはキャッシュなしのメモリーも試します）。
- アプリのメモリーは普通のメモリー（システムメモリー）に置きます。
- まだ GPU は動かしません。書いたページテーブルも GPU には見せていません。

試し方:

1. `Install.cmd` で 0.2.0 を入れます。結果の `W4 RENDER RESULT PASS` が目標です（`adapter` の行に `wddm 2000`）。
2. PASS でなければ `Probe.cmd` を実行します。区画（セグメント）の報告のしかたを 6 通り試します。
3. PASS なら `Kmt.cmd` を実行します。アプリと同じ道（D3DKMT）で、デバイス・メモリー・GPU アドレス・フェンスを順に試します（`kmttest.exe`）。

どれもログは自動で PC に送られます。

## 0.3.0

0.2.2 は入れている途中でブルースクリーンになりました（ダンプは残っていません）。疑わしいのは、ページテーブル用に確保した連続メモリーを Windows が別の形で地図に載せたことです。

0.3.0 では、Windows に見せるページテーブルを普通のメモリーに置く形（4 KB の表を 3 段）に変えました。連続メモリーはもう確保しません。GM20B の本当のページテーブル（256 KB の表）は、あとの段階でドライバーが別に作ります。

入れ方は前と同じで `Install.cmd` です。もしまたブルースクリーンになったら、再起動のあとに `Status.cmd` を実行してください（ブルースクリーンの記録とダンプを PC に送ります）。

## 0.3.3（起動の安全装置）

0.3.2 は、入れ終わったあと起動のたびにブルースクリーンになり、SD を PC で書き換えて直しました。落ちたのは、区画（セグメント）を 1 つも報告しなかった直後で、Windows の中でした。

- 0.3.3 は、0.1.5 と同じアパーチャー区画を 1 つ報告します。
- 安全装置: ドライバーは、キットが `Install.cmd`（と `Probe.cmd`）の直前に書く「あと 1 回」の印があるときだけ読み込まれ、読み込むと印を使い切ります。ブルースクリーンになっても、次の起動では読み込まれず、Windows はそのまま立ち上がります。
- 落ちたときは、再起動のあと `Status.cmd` を実行してください。

## 0.4.0（WDDM 1.3 に戻す）

WDDM 2.0 の GpuMmu（0.2.x〜0.3.4）は、どの形でも Windows の中でブルースクリーンになり、原因を見る手段（ダンプやデバッガー）がないので、いったんやめました。0.4.0 は、動いていた 0.1.5（WDDM 1.3）に、起動の安全装置とディスクに残る記録を足したものです。GPU のアドレスは、今までどおり switchgpu が管理します。

`Install.cmd` で入れて `W4 RENDER RESULT PASS` が出れば、`Kmt.cmd` も実行してください（アプリと同じ道でデバイスとメモリーを試します）。

## 0.5.0（W5a: 処理の送信と TDR、GPU はまだ使わない）

アプリと同じ道（D3DKMTRender）で処理を送り、ドライバーの Render と SubmitCommand を通って「終わった」（フェンス）が返るかを試します。GPU にはまだ流しません（終わったことにするだけです）。

1. `Install.cmd` で 0.5.0 を入れます（`W4 RENDER RESULT PASS`）。
2. `Kmt.cmd` を実行します。目標は `W5A SUBMIT RESULT PASS` です（3 回送って、3 回とも終わりが返る）。
3. PASS なら `Tdr.cmd` を実行します。わざと終わらない処理を送り、Windows が約 2 秒で GPU を止めてやり直す（TDR）かを試します。そのあと、もう一度ふつうの試験を流します。目標は `W5A TDR RESULT PASS` です。画面が一瞬暗くなることがあります。

安全装置のため、ドライバーは `Install.cmd` 1 回につき 1 回だけ読み込まれます。再起動したあとは `Install.cmd` からやり直してください。

## 0.6.2（W5b: 送った処理を GPU で実行）

D3DKMTRender で送った処理を、switchrender が switchgpu に渡して GM20B で実行します。GPU は送られた番号と値をメモリーに書き、ドライバーはその GPU が書いた値で完了を報告します。switchgpu 0.22.0 以降が必要です（入れてあります）。

0.6.1 は、最初の処理が GPU の目覚めを待っているあいだに Windows の待ち時間（2 秒）を過ぎ、TDR のブルースクリーンになりました。0.6.2 では:

- アプリがデバイスを作った時点で GPU を起こし始めます（kmttest は GPU が起きるのを待ってから処理を送ります）。
- `Install.cmd` が Windows の待ち時間を 10 秒に延ばします（TdrDelay。再起動で有効）。

試し方:

1. render キットの `Install.cmd` を実行します。初回は「TDR wait raised ... Restart Windows」と出て、何も入れずに終わります。
2. Windows を再起動します。
3. もう一度 `Install.cmd` を実行します（今度は 0.6.2 が入ります）。
4. `Kmt.cmd` を実行します。目標は `W5B GPU RESULT PASS` です（`gpu_ready` と `render_on_gpu` が PASS）。

GPU は 5 秒何もなければ手放します。`Tdr.cmd` は今は実行しないでください。

## 0.7.0（W6a: D3D11 のユーザーモードドライバーを入れて、呼ばれ方を見る）

D3D11 アプリが GPU を使うには、ユーザーモードドライバー（UMD）が要ります。0.7.0 は最小の UMD `swrumd.dll` を System32 に入れます。中身はまだ空で、D3D11 の仕組みから呼ばれた関数を `C:\Users\Public\swrumd.log` に書き、デバイス作成はわざと失敗させます（E_NOTIMPL）。デスクトップ（dwm.exe）からは使われないようにしてあります。

試し方:

1. render キットの `Install.cmd` を実行します（TDR の待ち時間はもう延ばしてあるので、再起動なしで入ります）。
2. `D3D.cmd` を実行します。`d3dprobe.exe` が DXGI のアダプター一覧を出し、switchrender のアダプターで D3D11CreateDevice を試します。

目標は `W6A UMD RESULT: swrumd.dll was loaded ...` です。D3D11CreateDevice が失敗するのは予定どおりです。ログは PC に送られます（swrumd.log も一緒）。

## 0.7.1（W6b: デバイス作成まで呼ばれるか）

0.7.0 では、D3D11 の仕組みがデバイスを作る前に UMD を閉じました。0.7.1 の swrumd.dll（0.2.0）は、対応する版の一覧に WDDM 1.3 用の版を加えました。`D3D.cmd` は一覧を 5 通り変えて 1 回ずつ試します。

試し方: `Install.cmd` を実行してから `D3D.cmd` を実行します。目標は `W6B DEVICE RESULT PASS` です（D3D11CreateDevice はまだ失敗で正常です）。

## 0.7.2（W6b: UMD の外の失敗を探す）

0.7.1 では、版の一覧を 5 通り変えても同じところで閉じられました。0.7.2 の swrumd.dll（0.3.0）は、D3D11 の仕組みが UMD の外でカーネルに出す呼び出し（D3DKMT）と、その結果を swrumd.log に書きます。試し方は同じです（`Install.cmd` → `D3D.cmd`）。

## 0.7.3（W6b: 能力の答え方を変えて試す）

0.7.2 では、D3D11 の仕組みは UMD の外に何も問い合わせず、UMD の答えだけで打ち切っていました。0.7.3 の swrumd.dll（0.4.0）は、Microsoft の描画専用サンプル（ROS）の答え方など 5 通りの答え方を持ち、`D3D.cmd` が順に試します。試し方は同じです（`Install.cmd` → `D3D.cmd`）。

## 0.7.4（W6c: D3D11 デバイスを作る）

0.7.3 で、シェーダーの能力（doubles と compute）を答えるとデバイス作成まで進むとわかりました。0.7.4 の swrumd.dll（0.5.0）は CreateDevice を成功させます。デバイスの関数はまだ「呼ばれたことを記録するだけ」で、描画はしません。`D3D.cmd` はデバイスを作ったあと、テクスチャ作成・クリア・Flush を試します。

試し方は同じです（`Install.cmd` → `D3D.cmd`）。目標は `W6C DEVICE RESULT PASS` です。d3dprobe が途中で落ちても、どこまで呼ばれたかは swrumd.log に残ります。

## 0.7.5（W6c: フォーマット対応の答えを直す）

0.7.4 では、デバイスはできて既定の状態まで設定されましたが、そのあとフォーマット対応の問い合わせの途中で Windows がデバイスを壊しました（全部のビットを「対応」と答えていたため）。0.7.5 の swrumd.dll（0.6.0）は、フォーマットの種類ごとに妥当な答えを返し、問い合わせを全部 swrumd.log に書きます。試し方は同じです（`Install.cmd` → `D3D.cmd`）。

## 0.7.6（W6c: マルチサンプルなしにする）

0.7.5 では、R32G32B32A32_FLOAT の 4x マルチサンプルに「対応」と答えた直後に、Windows がデバイスを壊しました。0.7.6 の swrumd.dll（0.7.0）はマルチサンプルに対応しないと答えます。試し方は同じです（`Install.cmd` → `D3D.cmd`）。

## 0.7.7（W6c: 試験アプリだけに使わせる）

0.7.6 でデバイスが作れるようになった結果、Explorer・ログオン画面・検索・ターミナルなど Windows のアプリまでこのアダプターで「描画」し始めました（中身はまだ空なので、画面が出ないなどのおそれがあります）。0.7.7 の swrumd.dll（0.8.0）は d3dprobe.exe だけに使わせ、ほかのアプリは今までどおり別のアダプターを使います（`C:\Users\Public\swrumd-allow.txt` に exe 名を書いたアプリは例外）。

古い swrumd.dll がアプリの中に残っているので、順番が大事です:

1. Windows を再起動します（安全装置で switchrender は止まった状態で起動し、古い swrumd.dll もなくなります）。
2. `Install.cmd` を実行します。
3. `D3D.cmd` を実行します。目標は `W6C DEVICE RESULT PASS` です。

## 0.8.0（W6d: DXVK につないで GPU で塗る）

swrumd.dll（0.9.0）が、受け取った D3D11 の命令を DXVK（D3D11 を Vulkan に変える）と NVK（GM20B の Vulkan ドライバー）に渡すようになりました。DXVK と NVK は `C:\Windows\System32\swrdxvk` に入ります（Windows の d3d11.dll / dxgi.dll とぶつからないよう、DXVK の DLL は `swr_d3d11.dll` / `swr_dxgi.dll` という名前です）。

d3dprobe.exe（0.5.0）は 64x64 のテクスチャを (1, 0.5, 0.25, 1) で塗り、CPU で読める別のテクスチャにコピーして Map で読み戻し、全部のピクセルが `FF 80 40 FF` か確かめます。

1. Windows を再起動します。
2. `Install.cmd` を実行します。
3. `D3D.cmd` を実行します。目標は `W6D READBACK RESULT PASS` です。

DXVK のログ（`C:\Users\Public\d3dprobe_d3d11.log` など）も結果ファイルと一緒に送られます。

## 0.8.1（W6d: DXVK のデバイス作成の呼び方を直す）

0.8.0 では DXVK の読み込みと GM20B の発見までは進みましたが、デバイスを作るところで d3dprobe.exe が落ちました（DXVK の `D3D11CoreCreateDevice` は Windows のものと引数の数が違うため）。0.8.1 の swrumd.dll（0.9.1）は DXVK の `D3D11CreateDevice` を使います。手順は 0.8.0 と同じです（再起動 → `Install.cmd` → `D3D.cmd`）。

## 0.8.2（W6d: DXVK のデバイス作成の失敗を調べる）

0.8.1 では DXVK が GM20B を見つけて Vulkan のデバイスを作ろうとしましたが、20 秒ほど止まったあと失敗しました。0.8.2 では次の 2 つで原因を絞ります。

- `D3D.cmd` は先に `d3dprobe.exe -dxvk` を実行します。D3D の仕組みも swrumd.dll も通さず、同じ DXVK と NVK を直接呼んで、同じ塗りつぶしと読み戻しをします（結果は `W6D DIRECT RESULT`）。
- NVK の記録（`C:\Users\Public\swgpu-trace-direct.txt` と `swgpu-trace-umd.txt`）を取り、結果ファイルと一緒に送ります。

手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。

## 0.8.3（W6d: GPU が起きていない問題）

0.8.2 の結果から、DXVK と NVK を直接呼んでも同じ 20 秒で失敗すること、そして 21 時ごろから switchrender も GPU に接続できていないこと（`GpuCtxTries = 100`、それまでは 0）が分かりました。GPU そのものが起きていません。switchgpu の起動時安全装置（GPU の起動中に止まったまま再起動すると、次から自動起動を切る）が働いた可能性が高いです。

1. gpu キットの `F3On.cmd` を実行します（GPU の自動起動を入れ直し、安全装置を戻します）。
2. Windows を再起動します。
3. このキットの `Install.cmd` を実行します。
4. `D3D.cmd` を実行します。最初に switchgpu の状態（`switchgpu: AutoResident ...`）が出ます。

NVK の記録が 0.8.2 では取れていなかったのも直しました（NVK は C ランタイムの getenv で読むため）。

## 0.9.0（W6e: 三角形）

swrumd.dll（0.10.0）が、シェーダー（頂点・ピクセル）、入力レイアウト、頂点バッファー、ブレンド・深度・ラスタライザー・サンプラーの状態、描画先、ビューポート、Draw を DXVK につなぐようになりました。Windows から来るシェーダーは入れ物を外した形なので、DXVK に渡す前に DXBC の入れ物を組み立て直します。

d3dprobe.exe（0.7.0）は、塗りつぶしと読み戻しのあと、青く塗った 64x64 に緑の三角形を描いて読み戻します。目標は `W6E TRIANGLE RESULT PASS`（中央が緑、角が青、緑が約 512 ピクセル）です。

手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。GPU が起きていないとき（`GpuCtxTries = 100` など）は、先に gpu キットの `F3On.cmd` → 再起動です。

## 0.10.0（W6f: テクスチャと深度）

swrumd.dll（0.11.0）が、テクスチャを読むビュー（SRV）、深度バッファー（DSV と深度のクリア）、クエリー、SetPredication、ジオメトリーシェーダー、1D・3D・キューブのテクスチャ、MSAA のビューを DXVK につなぐようになりました。

d3dprobe.exe（0.8.0）は三角形のあと、64x64 に 3 回描きます。2x2 のテクスチャ（赤・緑・青・白）を深度 0.5 で画面全体に、黄色を奥（0.7）に（隠れるはず）、赤紫を手前（0.3）にシザーで左半分だけ。定数バッファー（UpdateSubresource と、Map で書く動的なもの）とイベントクエリーも使います。目標は `W6F TEXDEPTH RESULT PASS`（左半分が赤紫、右上が緑、右下が白、黄色なし）です。

手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。

## 0.11.0（W6g: コンピュート・UAV・テッセレーション）

swrumd.dll（0.12.0）が、UAV（書き込めるビュー、クリア、ピクセルシェーダーからの書き込み）、コンピュートシェーダーと Dispatch／DispatchIndirect、ハル／ドメインシェーダー、間接描画、CopyStructureCount、GenMips、ResourceCopyRegion を DXVK につなぐようになりました。

d3dprobe.exe（0.9.0）は W6f の試験のあと、4 つを試します。
1. コンピュートでバッファーに `3i + 7` を書く（Dispatch と DispatchIndirect）。後ろの 64 個はクリアした値のまま残るはずです。
2. コンピュートで 64x64 のテクスチャに書く。
3. 三角形をテッセレーションで分割して間接描画し、ピクセルシェーダーが描いたピクセルを UAV で数える。緑のピクセル数（約 512）と数えた値が一致するはずです。
4. 4x4 のテクスチャを赤でクリアして GenMips、いちばん小さいミップ（1x1）が赤になるはずです。

目標は `W6G COMPUTE RESULT PASS` です。手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。

## 0.12.0（W7a: d3dh6 / d3dh6w を Windows の標準の経路で）

`D3D.cmd` は d3dprobe のあと、H6 の試験 2 つを `-swr`（switchrender を選ぶ）で動かします。DXVK を横に置かず、Windows の D3D11 → swrumd.dll（0.13.0）を通ります。

- `d3dh6.exe -swr`: 画面に出さずに三角形を描いて読み戻す。目標は `W7A H6 OFFSCREEN RESULT PASS`。
- `d3dh6w.exe -swr`: ウィンドウにスワップチェーンで 600 フレーム表示し、最後にウィンドウを画面から読み取る。今回は、ランタイムが表示のために swrumd のどの関数をどう呼ぶかを記録するのが目的です（`swrumd.log` の `dxgi:` の行）。まだ画面には出ないはずなので、`PARTIAL`（Present は成功、画面には出ていない）でも想定どおりです。

手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。d3dh6w の間はウィンドウが開きますが、触らずに待ってください。

## 0.13.0（W7b: ウィンドウに表示してみる、CPU で写す仮の方式）

0.12.0 の結果: `d3dh6 -swr` は合格。`d3dh6w -swr`（フリップ方式）はスワップチェーンを作るところで失敗しました（0x80070057）。フリップ方式の裏画面は「共有リソース」で、カーネル側のメモリー確保が必要ですが、swrumd はまだそれをしていません。

0.13.0 では `D3D.cmd` が `d3dh6w -swr -blt` も動かします。古いブリット方式（共有しない裏画面 1 枚）で、Present のたびに swrumd.dll（0.14.0）が裏画面を CPU に読み戻し、GDI でウィンドウに描きます。正式な方式（カーネル側のメモリーとアダプター間の表示）ができるまでのつなぎです。目標は `W7B H6W BLT WINDOW RESULT PASS`（ウィンドウを画面から読み取って三角形が見えること）です。フリップ方式はまだ FAIL のままで想定どおりです。

手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。d3dh6w のウィンドウが 2 回開きます。

### 0.13.1

0.13.0 の結果: CPU での表示は 600 フレームとも動きましたが（約 19 fps）、写す先がコンソールのウィンドウになっていて、d3dh6w のウィンドウは白いままでした（コンソールのウィンドウも同じプログラムのものとして見えるため）。swrumd.dll 0.14.1 はコンソールのウィンドウを除きます。手順は同じです。

## 0.14.0（W7c: フリップ方式の入り口）

0.13.1 の結果: `W7B H6W BLT WINDOW RESULT PASS`（ウィンドウに三角形、18.8 fps）。

フリップ方式（今の Windows の標準のスワップチェーン）では、ランタイムが裏画面を「共有＋表示用」として作らせます。swrumd.dll 0.15.0 は、そういう資源を作るときに switchrender のカーネル側のメモリー（割り当て）も作るようになりました。今回の目的は、スワップチェーンの作成が通るか、通ったら Present でランタイムが何を呼ぶかを記録することです（`swrumd.log` の `kernel allocation` と `dxgi:` の行）。

`d3dh6w -swr` の結果は `W7C H6W FLIP WINDOW` の行に出ます。作成が通れば前進で、`FAIL` でもログが取れていれば想定内です。ブリット方式（`W7B`）は今回も PASS のはずです。

手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。d3dh6w のウィンドウが 2 回開くので、触らずに待ってください。

## 0.15.0（W7d: 表示を速くする）

0.14.0 の結果: `W7C H6W FLIP WINDOW RESULT PASS`（フリップ方式でウィンドウに三角形、32.2 fps）。

表示はまだ CPU で写しています（DWM が GPU を使うようになる W8 までのつなぎ）。swrumd.dll 0.16.0 は、読み戻し用のテクスチャを 2 枚にして、1 つ前のフレームを読むようにしました（GPU の終わりを待たない、表示は 1 フレーム遅れます）。ウィンドウと同じ大きさなら SetDIBitsToDevice で描きます。`swrumd.log` には 100 回ごとに、1 回の時間の内訳（コピー、読み戻しの待ち、色の入れ替え、GDI）が `average of` の行で出ます。

目標: `W7C H6W FLIP WINDOW` と `W7B H6W BLT WINDOW` が PASS のまま、fps の行が 0.14.0（32.2 / 19.0）より上がること。手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`、d3dh6w のウィンドウが 2 回開くので触らずに待つ）。

## 0.16.0（W7e: キャッシュの効くメモリーで読み戻す）

0.15.0 の結果: フリップ 36.1 fps / ブリット 19.8 fps（少し上がった）。内訳を見ると、1 回 17〜22 ms のうち 15〜20 ms が「CPU が画素を読む」部分でした。DXVK の読み戻し用メモリーはキャッシュが効かない種類（書き込み向け）で、CPU が読むととても遅いのが原因です。GPU を待つ時間はほぼ 0 になりました。

swrumd.dll 0.17.0 は、裏画面のコピーを Vulkan で直接、キャッシュの効くメモリーに取り出します（W1 で表示の読み戻しを速くしたのと同じ仕組み）。うまくいかなければ自動で 0.15.0 の方式に戻ります。`swrumd.log` の `vulkan readback` の行と、`average of` の行の方式名（`vulkan readback` か `staging`）で、どちらが使われたかわかります。

目標: `W7C H6W FLIP WINDOW` と `W7B H6W BLT WINDOW` が PASS のまま（画面の色が正しいこと）、fps がさらに上がること。手順は同じです（再起動 → `Install.cmd` → `D3D.cmd`）。
