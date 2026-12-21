# Switch-Joy: レールの Joy-Con を使うドライバー(0.6.0)

本体の左右のレールにつけた Joy-Con を、2 本で 1 つの XInput コントローラーとして Windows に見せます。

レールにつけた Joy-Con は、サービス `switchjoysvc` が Bluetooth に自動でペアリングします。外したあとも、同じコントローラーとしてワイヤレスで使えます。5 分使わないと Joy-Con の電源が切れ、ボタンを押すとまたつながります。通知と設定は、コントロールセンター(0.19.0 以降)の「コントローラー」にあります。

- `Install.cmd`: ドライバーを入れます。
- `Status.cmd`: 接続の状態と記録を表示します(読むだけ)。
- `Watch.cmd`: ボタンとスティックの値を 1 分間表示します。ボタンは 1 秒ほど押し続けてください。
- `Joy.ps1 -Mode XTest`: XInput の値を 60 秒間調べます。B(下)で低い振動、A(右)で高い振動が出ます。
- `Retry.cmd`: 安全モード(前回の開始から 30 秒以内に止まったとき)を解除して、もう一度始めます。
- `Remove.cmd`: ドライバーを取り除きます。

ログは `C:\SwitchWOA-Joy.txt` です。

ボタンは位置で合わせています(B(下)= Xbox の A、A(右)= Xbox の B、Y(左)= X、X(上)= Y)。

XInput を使わない古いゲーム向けに、`HKLM\SYSTEM\CurrentControlSet\Services\switchjoy\Parameters` の `HidGamepad`(DWORD)を 1 にすると、HID のゲームパッドとしても見せます。コントローラーが 2 つに見えるアプリがあるので、普段は 0 です。

設定(`HKLM\SYSTEM\CurrentControlSet\Services\switchjoy\Parameters` の DWORD):

- `AutoPair` = 0: 自動でペアリングしない
- `WirelessPad` = 0: ワイヤレスの Joy-Con をコントローラーに加えない
- `WirelessIdleSec`: 電源を切るまでの秒数(既定は 300、0 なら切らない)

まだ入っていないもの: ジャイロ。

HOME 長押しで開くメニューは、コントロールセンターの「クイックメニュー」です。開いている間は、ほかのアプリに Joy-Con の操作が届きません。

通信の手順は [hekate](https://github.com/CTCaer/hekate) の `bdk/input/joycon.c`(CTCaer、GPL-2.0)から移植しました。

XInput とのやり取りの形式は [OpenXinput](https://github.com/Nemirtingas/OpenXinput) を参考にしました。
