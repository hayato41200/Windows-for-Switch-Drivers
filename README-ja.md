# Windows for Switch — Drivers

[English](README.md) | 日本語

**専用サイト: <https://hayato41200.github.io/Windows-for-Switch/ja/>**（[導入ガイド](https://hayato41200.github.io/Windows-for-Switch/ja/install)、[対応機種](https://hayato41200.github.io/Windows-for-Switch/ja/compatibility)、[困ったとき](https://hayato41200.github.io/Windows-for-Switch/ja/faq)）

Windows on ARM (ARM64) で動く、Nintendo Switch（Tegra210 / Erista）用のドライバーと、コントロールセンター（SwitchCenter）、SD を作る PC 用の道具（SwitchPatcher）です。

UEFI と DSDT は [Windows-for-Switch](https://github.com/hayato41200/Windows-for-Switch) にあります。このリポジトリのドライバーは、そちらの UEFI（R367 以降）が DSDT に追加するデバイスを使います。今の UEFI は hekate から起動する R457H で、このリポジトリのリリースに `bl33-R457H.bin` として付けています。

## ドライバー

| ドライバー | デバイス | 必要な UEFI | 内容 |
|---|---|---|---|
| `tegra210gpio` | ACPI\SWOA0101 | R367 | GPIO コントローラー（GpioClx） |
| `tegra210i2c` | ACPI\SWOA0201 | R370 | I2C コントローラー（SpbCx）。I2C1 / I2C3 / I2C5 |
| `switchbattery` | ACPI\SWOA0301 | R371（USB-C は R378、テレビは R440H、電源なしのアダプターは R444H） | バッテリー（battc）、USB-C の抜き差しに合わせた VBUS・充電の切り替え。1.0.0.7 から、DP Alt に対応したハブをつなぐと DP Alt Mode に入り、switchdisplay に知らせる。1.0.0.8 から、電源なしのアダプター（Switch が電気を送る側）でも入る。1.0.0.10 で、電池の電流・消費電力・残り容量を 10 秒ごとに記録する（電力の測定用）。1.0.0.14 で、充電器をつないでいるのに充電の上限が下がったとき自動で戻し、残量計が設定されていないときは電圧から残量を出し、動いたまま外せるようにした（古い版からの入れ替えにはコントロールセンター 0.19.1 以降が必要）。1.0.0.15 から、記録する電流と残り容量を計測チップの設定に合わせる |
| `switchfan` | ACPI\SWOA0401 | R372（明るさは R376） | 温度によるファンの制御、画面の明るさ、画面オフでのバックライトの消灯。1.0.0.3 から、コントロールセンターで手動にできる（再起動すると自動に戻る。68 ℃ 以上では手動でも 100%） |
| `switchtouch` | ACPI\SWOA0501 | R373 | タッチパネル（VHF の HID マルチタッチ）。1.0.0.9 で、スクロールのあとに勝手にタップになる問題を直した |
| `switchpwrbtn` | ACPI\SWOA0601 | R374 | 電源ボタン（VHF の HID）。1.0.2.0 から、Windows の再起動で hekate に戻り（reboot-to-payload、Erista）、シャットダウンで電源が切れる（MAX77620）。1.0.4.0 から、Windows の高速スタートアップを切っておき、「シャットダウン」が休止状態にならないようにする（残したいときは `switchpwrbtn\Parameters` の `FastStartup` = 1）。説明は `drivers/SwitchPowerButton`（[日本語](drivers/SwitchPowerButton/README-ja.md)・[English](drivers/SwitchPowerButton/README.md)） |
| `switchcpu` | ACPI\SWOA0701 | R375 | CPU のクロックのプロファイル（614〜1766 MHz）、温度による制限。1.0.0.4 から、画面が消えている間は 614.4 MHz に下げる（`switchcpu\Parameters` の `ScreenOffLowPower` = 0 で止める）。1.0.0.7 から、充電器をつないでいるのに電池が減り続けるとき、自動モードの上限のクロックを下げる（`PowerGuard` = 0 で止める） |
| `switchrtc` | ACPI\SWOA0801 | R377 | 時計（MAX77620 の RTC を読み、ずれを覚えて時刻を合わせる） |
| `switchbt` | ACPI\SWOA0B01 | R390 | Bluetooth（UART-D の BCM4356A3 を、Windows 標準の BthMini につなぐ）。3 Mbps。ファームウェアのパッチ `BCM4356A3.hcd` は各自で用意（配布しない）。今は電波がとても近くまでしか届かない（原因を調べている） |
| `switchwlan` | `ACPI\SWOA0D01` | R405 | Wi-Fi。WPA2-Personal で接続、DHCP、インターネット接続、再起動後の自動接続。Wi-Fi 5（802.11ac）。速さは fast.com で下り約 55 Mbit/s・上り約 39 Mbit/s。本体の MAC アドレスを使う。ファームウェア `brcmfmac4356(A3)-pcie.bin/.txt` は各自で用意（動作確認済み 7.35.252.108） |
| `switchaudio` | ACPI\SWOA0C01 | R403（R402 ならスピーカーだけ。hekate から起動するときは R445H 以降） | 音声。スピーカーとヘッドホンへの再生（PortCls WaveRT、48 kHz・16 ビット・ステレオ）。ヘッドホンを抜き差しすると自動で切り替わる。Windows に見える出力は「スピーカー」の1つで、音量も共通。マイクは無い。1.1.x で、USB-C のテレビへの出力「Digital Output」を別に加えた。テレビをつないでいるときだけ一覧に出る（Tegra の HDA、48 kHz・16 ビット・ステレオ。`switchdisplay` 1.6 が要る） |
| `switchsensor` | ACPI\SWOA0901 | R379 | 傾きセンサー（画面の自動回転）。明るさセンサーは、この本体では見つからず使えていない |
| `switchdisplay` | ACPI\SWOA0E01 | R408 | 内蔵パネルの表示（WDDM の表示専用ドライバー。Basic Display の代わり）。回転（設定と SwitchCenter の自動回転）。画面オフのときにパネルをスリープさせ、表示コントローラーも止める。入れ替えは次の起動のとき（`kits/Switch-Display`）。1.4.x で USB-C のテレビ出力。1.5.0 で、テレビが対応していれば 1920x1080 で出す。1.6.x で、テレビに音も送る（`switchaudio` 1.1 と組み合わせる）。1.7.0 で、テレビを2つ目の画面として使える（設定の「ディスプレイ」で、拡張・複製・テレビだけを選ぶ）。1.8.0 で、GPU のコピーエンジンで画面を送る道（`GpuPresent`）と、vblank で切り替えるダブルバッファ（`DoubleBuffer`）を足した（どちらも初期状態はオフ。コントロールセンターでオンにする）。1.10.1 で、ダブルバッファの 2 枚とも GPU から書けるメモリにした。1.13.43 で、デスクトップ全体を GPU で描く「GPU モード」を足した（初期状態はオフ。下の「GPU モード」） |
| `switchgpu` | ACPI\SWOA0F01 | R447H | GPU（GM20B、Maxwell）。実験的で、初期状態はオフ。コントロールセンターの「画面」で「GPU で画面を描く」をオンにして再起動すると、画面の転送を GPU で行う。GPU を 10 秒使わないと電源を切り、必要になると入れ直す。GPU のファームウェア（linux-firmware の `nvidia/gm20b`）は各自で用意（配布しない）。0.23.13 から、GPU モードのデスクトップと ARM64 の Vulkan のアプリも GPU で描く（下の「GPU モード」）。入れ替えは次の起動のとき |
| `switchjoy` | ACPI\NVDA0100 | R367 | 本体のレールにつけた Joy-Con を、左右で 1 つの XInput コントローラー（振動あり）にする。いっしょに入るサービス `switchjoysvc` が、レールにつけた Joy-Con を Bluetooth に自動でペアリングし、外したあともワイヤレスで同じコントローラーとして使えるようにする。ジャイロは未対応（`kits/Switch-Joy`） |
| `swoadiag` | —（読み込んだときだけ） | — | USB（XUSB）のレジスタを読むだけの診断用 |
| `nvtsdhc` | ACPI\NVDA0101 | —（SD のローダーがデバイスを足す） | Windows 11 を SD から起動するための SD ホスト（sdport）。SwitchPatcher が SD に入れる（`kits/Switch-Sd`）。起動できないときは、ブルースクリーンに診断用のコードを出す（下の「ブルースクリーンのストップコード」） |

## テレビ出力（USB-C DisplayPort Alt Mode）

- **要るもの:** DP Alt に対応した USB-C ハブ、または USB-C → HDMI アダプター（電源の有無はどちらでもよい）、UEFI R444H 以降、`switchbattery` 1.0.0.8 以降、`switchdisplay` 1.7.0 以降。テレビから音も出すときは `switchaudio` 1.1.3 以降も。
- **できること:** テレビを2つ目の画面として使う。テレビの EDID に 1920x1080@60 があれば 1920x1080、無ければ 1280x720。設定の「ディスプレイ」で、拡張、複製（本体と同じ画面。横向きならテレビいっぱいに、縦向きなら中央に縮めて出す）、テレビだけに表示、を選べる。起動時からつないでいれば UEFI の画面から映り、Windows に入ってからつないでも映る。抜くと2つ目の画面は消える。音は、サウンドの出力の一覧で「Digital Output」を選ぶ（テレビをつないでいるときだけ出る）。48 kHz・ステレオ。
- **今後実装する予定:**
  - Nintendo 純正のドックでの確認
  - 1920x1080 より大きい解像度（今のリンク、2 レーン・2.7 Gbps では 4K は送れない）
- **切りたいとき:** `HKLM\SYSTEM\CurrentControlSet\Services\switchbattery\Parameters` の DWORD `DpAlt` = 0（DP Alt Mode に入らない）、`switchdisplay\Parameters` の `TvHotplug` = 0（抜き差しの処理をしない）、`TvMirror` = 0（テレビに写さない）。1.7.0 より前のように、画面を1つにしてテレビには同じ画面を写すだけにするときは `TvExtend` = 0（`kits/Switch-Display` の `ExtendOff.cmd`）。テレビの音だけ切るときは、`switchdisplay\Parameters` の `TvAudio` = 0、または `switchaudio\Parameters` の `TvAudioOff` = 1。

## GPU モード（実験的、初期状態はオフ）

drivers-2026.12.21 から、デスクトップ全体を CPU ではなく Switch の GPU（GM20B）で描けます。

**使い方：**
1. 自分の Switchroot Linux から、GPU のファームウェア（`nvidia/gm20b`）を用意して入れる（下の「ファームウェア」）。
2. コントロールセンターの「画面」で、「GPU で画面を描く」と「GPU モード（実験的）」をオンにする。
3. Windows を再起動する。

GPU モードで起動できなかったときは、次の起動で自動的に今までの表示に戻ります。

**GPU で描くもの：**

| | 描く場所 |
|---|---|
| デスクトップの合成（本体の画面とテレビ）、エクスプローラー | GPU |
| ARM64 の Vulkan のアプリ | GPU |
| Direct3D 11 のアプリ（機能レベル 11_0。ARM64、x64、32 ビットの x86）。drivers-2026.12.29 から | GPU |
| Steam の画面、Edge などのブラウザー | CPU（今までと同じ） |
| Direct3D 9 と 12、OpenGL | GPU では動かない（CPU で動くか、起動しない） |

Direct3D 10 は確認していません。試したゲーム: Among Us（x64、練習モードで約 21 fps）、Human: Fall Flat（32 ビット、画質を下げたタイトル画面で約 18 fps）、osu!（メニューと選曲画面）、SHRED A BILLION（正しく表示できるが、約 3 fps で遊べない）。Switch のメモリは 4 GB なので、読み込みにとても時間がかかることがあります。不正対策（アンチチート）のあるゲームは動かないことがあります。

**しくみ：** `switchdisplay` が、表示と描画の両方を受け持つ 1 つの WDDM ドライバーとして動きます。DWM とアプリの Direct3D 11 の命令は `swrumd` → DXVK → NVK（Mesa）と渡り、`switchgpu` が GM20B で実行します。必要な部品は `switchdisplay` に入っているので、別の zip は要りません。

**わかっている問題：**
- まれにブルースクリーンや画面の停止が起きる可能性がある。作業は保存してから使う。起動の途中で CRITICAL_PROCESS_DIED が出ることもあり、原因はまだわかっていない。`switchdisplay` 1.13.65 から、ブルースクリーンの一番下に終わったプログラムの名前が出るので、写真があると調べやすい。記録（ダンプ）は保存されない。0% のまま進まないときは、電源ボタンの長押しで切る。
- 「複製」（本体とテレビに同じ画面）は使えないことがある。拡張か、テレビだけの表示を使う。
- UEFI R448H までは、テレビのアダプターを挿したまま再起動すると UEFI で止まることがある（R449H で直した）。R449H でテレビにつないで起動したときは、UEFI の画面で USB のキーボードや USB メモリを使えない（Windows では使える）。
- タスクマネージャーに GPU の使用率は出ない（ドライバーが WDDM 1.3 のため）。使用率はコントロールセンターで見られる。

**予定：** 安定性と速さの改善、純正ドックに挿したときにテレビだけへ映す機能。

## Joy-Con とクイックメニュー

drivers-2026.12.21.1 から、Joy-Con をコントローラーとして使えます。`switchjoy` 0.6.0 以降とコントロールセンター 0.19.0 以降が要ります。

### Joy-Con

- 本体のレールにつけると、左右で 1 つの XInput コントローラーになる。振動も使える。
- レールにつけた Joy-Con は、Bluetooth に自動でペアリングする。レールから外しても、同じコントローラーとしてワイヤレスで使える。ペアリングの間は、Bluetooth が 10 秒ほど切れる。
- ワイヤレスで 5 分使わないと、Joy-Con の電源が切れる。ボタンを押すとまたつながる。
- Joy-Con の接続やペアリングを、画面の上に短く通知する。

### クイックメニュー

コントローラーの **HOME を長押し**すると、実行中のアプリの上に開きます。通知領域にあるコントロールセンターのアイコンのメニューからも開けます。

| 種類 | 項目 |
|---|---|
| 状態の表示 | CPU の使用率とクロック、温度、メモリ、GPU の使用率、ファンの回転 |
| 調整 | 音量、明るさ |
| 切り替え | CPU クロック、ファン、Wi-Fi、Bluetooth、明るさ自動、自動回転、テレビの表示、マウス操作 |
| 操作 | 画面キーボード、デスクトップ、コントロールセンター、スリープ、再起動、シャットダウン |

- 十字キーで選び、メニューの下に出るボタンで決定・戻る。HOME で閉じる。
- 表示する項目と、HOME の長押しで開くかどうかは、コントロールセンターの「クイックメニュー」で選べる。
- 開いている間、Joy-Con の操作は裏のアプリに届かない。

### マウス操作

クイックメニューの「マウス操作」をオンにすると、コントローラーでマウスを動かせます。

| 操作 | 動き |
|---|---|
| 左スティック | ポインターを動かす |
| 右スティック（上下） | スクロール |
| A | 左クリック |
| B | 右クリック |

ポインターとスクロールの速さは、コントロールセンターの「コントローラー」で 5 段階から選べます。文字は、クイックメニューの「画面キーボード」で入力できます。

### わかっていること

- クイックメニューを開いても、裏のゲームは一時停止しない。Joy-Con 以外のコントローラーの操作は、裏のアプリにも届く。
- マウス操作のクリックは、管理者として動いているアプリには効かない。
- ワイヤレスの Joy-Con は、Windows に別のゲームパッド（Wireless Gamepad）としても見える。XInput を使わないゲームでは、入力が二重になることがある。
- 元の Switch の OS で使うときは、そちらでレールにつけ直す。
- ジャイロは使えない。
- まだ試していないもの: 左の Joy-Con のワイヤレス、クイックメニューからの Wi-Fi・Bluetooth・テレビの表示の切り替え。

## 動作を確かめた OS

- Windows 11 Arm64 23H2（ビルド 22631）
- Windows 11 Arm64 22H2（ビルド 22621）

Windows のイメージとライセンスは、各自で用意してください。このリポジトリには、Windows は含まれていません。

## 入れ方

### SwitchPatcher で入れる（おすすめ）

Switch の SD を PC に挿して、SwitchPatcher で入れます（下の「SwitchPatcher」）。ドライバー、テスト署名の設定、コントロールセンター、hekate の起動項目と UEFI、ファームウェアを、まとめて SD に入れられます。新しい SD に Windows のイメージを入れることもできます。

### 手で入れる

1. [Releases](https://github.com/hayato41200/Windows-for-Switch-Drivers/releases) から、最新の `SwitchDrivers-<版>.zip` と `SwitchCenter-<版>-arm64.zip` を取ってくる。
2. **テスト署名の準備（最初の1回だけ）:**
   - `Switch-Stage0` の手順で、テスト署名モードを有効にする。
   - 同梱の `SwitchWOA-Test.cer` を、Switch の「信頼されたルート証明機関」と「信頼された発行元」に入れる。
3. **ドライバーを入れる:** ZIP を展開して、各 `Switch-*` フォルダーのスクリプトで、次の順に入れる。手順は、各フォルダーの README にある。
   1. GPIO（Stage1）
   2. I2C（Stage3）
   3. バッテリー
   4. ファン
   5. タッチ
   6. 電源ボタン（再起動で hekate に戻る・シャットダウンで電源が切れる機能も入る。`Install.cmd`）
   7. CPU
   8. RTC
   9. センサー
   10. Bluetooth（UEFI R390 以降。キットの README を見て、ファームウェアのパッチを入れる）
   11. 音声（UEFI R403 以降。hekate から起動するときは R445H 以降）
   12. Wi-Fi（UEFI R405 以降。ファームウェアを入れる）
   13. 画面（UEFI R408 以降。次の起動で入れ替わる）
   14. GPU（任意・実験的。UEFI R447H 以降。ファームウェアを入れる）
   15. Joy-Con（`Switch-Joy` の `Install.cmd`）
4. **コントロールセンターを使う:** `SwitchCenter-<版>-arm64.zip` を展開して、`SwitchCenter.exe` を起動する。

### ファームウェア

ファームウェアは配布していません。自分の Switchroot Linux のインストールファイルから取り出して、SwitchPatcher の「ファームウェア」か、コントロールセンターの「ドライバー」タブで入れてください。

| ファイル（Switchroot の場所） | 使うもの |
|---|---|
| `tegra21x_xusb_firmware`（`/lib/firmware`） | UEFI（USB） |
| `brcmfmac4356A3-pcie.bin/.txt`（`/lib/firmware/brcm`） | Wi-Fi |
| `BCM4356A3.hcd`（`/lib/firmware/brcm`） | Bluetooth |
| `nvidia/gm20b` 一式（linux-firmware） | GPU |

## コントロールセンター（SwitchCenter）

Switch の上で動くアプリ（.NET 8、WinForms、ARM64）。0.11.0 から、Windows 11 の設定アプリに近い明るい見た目で、画面の下（横向きなら左）の大きなボタンでページを切り替える。日本語と英語を切り替えられる。

- **概要:** 主な状態の数値と、グラフ（1 分〜1 時間から選べる）
- **パフォーマンス:** CPU のプロファイル、ファンの自動・手動
- **画面:** 明るさ、自動回転、GPU（実験的）と GPU モード（実験的）のオン・オフ
- **コントローラー:** Joy-Con の状態と電池、自動ペアリング、通知、マウス操作の速さ
- **クイックメニュー:** HOME の長押しで開くメニューの設定（表示する項目など。上の「Joy-Con とクイックメニュー」）
- **電源:** 電池と USB-C の状態、電源の設定
- **ドライバー:** 入っているドライバーの一覧、ドライバー・コントロールセンター・UEFI の更新（OTA）、ファームウェアの取り込み
- **記録:** 今の状態、過去 30 日のブルースクリーン、「問題を報告」（Issue に付ける ZIP を作る。アドレスや名前は取り除き、どこにも送信しない）

## SwitchPatcher（PC で SD に入れる道具）

Switch の SD を PC に挿して、SD の Windows にドライバー、テストモード、コントロールセンターを入れる道具。ARM64 の Windows のイメージを、SD に入れ直すこともできる。hekate の起動項目と UEFI（`bl33.bin`）、各自で用意したファームウェアも入れられる。

- **入手:** リリースの `SwitchPatcher-<版>-x64.zip`
- **使い方:** `kits/Switch-Patcher/README-ja.md`
- **設計:** `docs/Design-SwitchPatcher-ja.md`
- **状態:** 0.7.0 から、6 つのステップのウィザード（はじめに → SD カード → すること → 入れるもの → hekate → 確認と開始）。本物の SD と Switch では、0.6.1 で Windows 11 23H2 の新しい SD を作り、起動するところまで確かめた。0.7.2 からは、毎回「はじめに」から始まる。0.7.2 で SD に書き込むことは、まだ確かめていない。

## ブルースクリーンのストップコード

このリポジトリのドライバーは、原因を画面に残すために、自分でブルースクリーンを出すことがある。起動に失敗すると、ログもダンプも残らないため。ブルースクリーンの「Stop code:」の行を写真に撮れば、どこで止まったかが分かる。

### `0xD???????`（`nvtsdhc`、SD から起動するとき）

Windows 11 の SD で、ドライバーが読み込まれてから 2.5 秒たっても SD を読めていないと出る。コードは `0xD S F CC EE K` の形で、1桁ずつ意味がある。

| 部分 | 意味 |
|---|---|
| `D` | 目印（いつも D） |
| `S` | 段階。0: SD の差し込み口（スロット）が一度も初期化されていない。1: SD にコマンドを1つも送っていない。2: 成功したコマンドが1つも無い |
| `F` | 足し算した印。1: カードがある、2: カードが安定している（どちらも初期化したときのコントローラーの状態）。4: 割り込みが来た。8: コントローラーのリセットに失敗した |
| `CC` | 最後に送ったコマンドの番号（16 進） |
| `EE` | 最後にエラーになったコマンドの番号（16 進。`FF` はエラー無し） |
| `K` | 最後のエラーの種類。0: 無し、1: コマンドの応答が来ない、2: コマンドの CRC、3: コマンドの終わりのビットか番号、4: データが来ない、5: データの CRC、6: データの終わりのビット、7: そのほか、8: 要求を出せなかった |

コマンドが通り始めたら（段階 3 以降）、カードの準備に時間がかかっているだけなので、このブルースクリーンは出さない。

よくある例:

- **`0xD0000FF0`（段階 0、何も記録が無い）:** ドライバーは読み込まれたが、SD ホストのデバイスが Windows に見えていない。SD ホストのデバイスは、ESP の `EFI\Boot\bootaa64.efi`（SwitchPatcher が入れる `SDLOADAA64-NOCID.EFI`）が起動のたびに足している。次のことを確かめる。
  - ESP の `EFI\Boot\bootaa64.efi` が `SDLOADAA64-NOCID.EFI` になっているか。SwitchPatcher で入れ直すと確実。
  - UEFI が `bootmgfw.efi` を直接起動していないか。ローダーを通らないと、SD ホストのデバイスが足されない。
  - [Windows-for-Switch](https://github.com/hayato41200/Windows-for-Switch) の UEFI を使っているか。ほかの UEFI では確かめていない。
- **段階 1・2（`0xD1…`、`0xD2…`）:** デバイスは見えていて、SD とのやりとりで止まっている。`K` がエラーの種類、`EE` がそのコマンド。この形のコードは、写真と一緒に Issue で知らせてほしい。

ブルースクリーンを出さない設定は無い。このコードが出る場面では SD を読めていないので、出さなくても Windows は起動ドライブが見つからずに止まる（`INACCESSIBLE_BOOT_DEVICE`）。

### `0xDEADDEAD`（`switchaudio`）

音声のドライバーの内部の誤り（呼んではいけない関数が呼ばれた）。普通は出ない。出たら、ドライバーの版と一緒に Issue で知らせてほしい。

### そのほか

- `WHEA_UNCORRECTABLE_ERROR`: `nvtsdhc` 0.2.2〜0.2.5 で出ていた。新しい版に入れ替える。
- それ以外の名前の付いたコード（`INACCESSIBLE_BOOT_DEVICE` など）は Windows 自身が出すもの。使っている UEFI の版、ドライバーの版、直前に変えたことを添えて知らせてほしい。

## ビルド（PC）

必要なもの:
- LLVM（clang-cl、lld-link）
- WDK のヘッダーとライブラリ（10.0.19041 と 10.0.26100）
- .NET SDK（.NET 8 を対象にできるもの）
- 証明書ストアにある、テスト署名の証明書（「CN=SwitchWOA Test Driver Signing」）。秘密鍵はリポジトリに入っていない。

```powershell
.\release\Make-Release.ps1 -Version 2026.10.26
```

`out\<版>\` に、リリースに付ける4つのファイルができる。
- `SwitchDrivers-<版>.zip`
- `SwitchCenter-<版>-arm64.zip`
- `SwitchPatcher-<版>-x64.zip`
- `manifest.json`

GitHub でリリースを作って（タグは `drivers-<版>`）、この4つを付ける。

ベータ版（プレリリース）は作らない（2026-11-20 から）。リリースは 1 種類だけで、コントロールセンターと SwitchPatcher は、いつもいちばん新しいリリースを使う。そのため、リリースノート（`release/notes/<版>.md`）には、実機で試したものと、まだ試していないものを書き分ける。リリースに入れるのは、実機で試したものだけにする。

GitHub CLI（`gh auth login` 済み）があれば、`-Publish` を付けるとリリースの作成とアップロードまで自動で行う。すでに作ったファイルをあとから公開するときは、`-PublishOnly` を使う。

## OTA（コントロールセンターからの更新）

設計は `docs/Design-DriverRepo-OTA-ja.md`。コントロールセンターは、このリポジトリの最新のリリースの `manifest.json` を読んで、入っているドライバーと版を比べる。更新を入れる前に、次の3つを確かめる。
- HTTPS で取ってきたものか
- SHA-256 が合っているか
- テスト署名の証明書で署名されているか

インストールは、管理者の確認を出してから行う。管理者として起動し直したコントロールセンターが、同じリリースを GitHub から自分で取り直して、上の3つを確かめてから `pnputil` で入れる。

使い方: コントロールセンターの「ドライバー」タブで「更新を確認」→ 青い行（更新できるもの）を見て「更新する」。コントロールセンター v0.5.0 以降で使える。

GPIO と I2C（ほかのドライバーが使っている）、バッテリー、画面、GPU のドライバーは、その場では入れ替えない。Windows に登録して、次に起動したときに入れ替える（v0.5.1 以降）。バッテリーのドライバーの更新は v0.19.1 以降だけに出るので、先にコントロールセンターを更新する。1.0.0.14 より古いバッテリーのドライバーは、動いている間に外せず再起動で止まることがあるので、手作業で入れ替えない。

コントロールセンター自身も、新しい版があれば同じタブから更新できる（v0.5.1 以降）。ZIP の SHA-256 を確かめてから、自分を上書きして起動し直す。

新しいデバイスのドライバーも、コントロールセンターを直さずに配れる（v0.5.2 以降）。コントロールセンターは、manifest の各ドライバーの次の項目を使う。
- `hwid`: 見に行くデバイス
- `nameJa`、`nameEn`: 表示する名前
- `installAt`: `boot`（次の起動で入れ替える）か `live`（その場で入れる）
- `minUefi`: デバイスが無いときに、必要な UEFI の版として表示する

新しいドライバーを足すときは、`release/Make-Release.ps1` の表に1行足す。

## フォルダー

| 場所 | 内容 |
|---|---|
| `drivers/` | 各ドライバーのソースと INF |
| `kits/` | Switch で使う導入スクリプトと README（バイナリはリリースの ZIP に入る）。`Switch-Gpu` は GPU の試験キット、`Switch-Sleep` はスリープの調査と電力の測定 |
| `app/SwitchCenter/` | コントロールセンター（.NET 8、WinForms、win-arm64） |
| `app/SwitchPatcher/` | SwitchPatcher（.NET 8、WinForms、win-x64、PC 用） |
| `app/Shared/` | 両方で使う、リリースの読み込みと確かめ、画面の部品（`Ui.cs`） |
| `tools/` | `Build-Driver.ps1`（clang-cl + lld-link で KMDF をビルドし、テスト署名する）、テスト証明書の公開鍵 |
| `release/` | `Make-Release.ps1` |
| `docs/` | 設計のメモ |

## クレジット
Claude:このGithubリポジトリや、Readmeの作成、など手伝ってくれてありがとう。

## ライセンス

GPL-2.0（Windows-for-Switch と同じ）。レジスタの手順の一部は、Hekate と Linux（どちらも GPL-2.0）に従っています。
