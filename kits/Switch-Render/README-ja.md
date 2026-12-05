# Switch-Render（W3 試験キット）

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
