# SwitchWOA テストの見張り役（Switch-Watch）

PC から共有フォルダー経由で、Switch の GPU テストを流すための仕組みです。RDP は使いません（RDP でつなぐと、本体の画面のセッションが切り離されて、DWM の動きが変わるため）。

## 入れ方（最初の 1 回だけ）

Switch で `\DESKTOP-9Q9MN0V\D\SwitchShare\gpu\watch\WatchSetup.cmd` を実行します（UAC で「はい」）。

- タスク スケジューラに `SwitchWOA-Watch` が登録されます。サインインするたびに、管理者として、本体の画面のセッションで起動します。
- 起動中は、最小化された PowerShell の窓（SwitchWOA-Watch）があります。閉じると止まります（次のサインインでまた起動します）。
- やめるときは `WatchRemove.cmd` を実行します。

## 動き

- PC が `gpu\ctl\job.txt` を置くと、見張り役が受け取って、1 行ずつ実行します。実行できるのは決めた操作だけです（キットの取得、GPU ドライバーは新しいときだけ入れる、render キットの Install / Panel / SendLogs など）。それ以外は断ります。
- 再起動が必要になったら、そこで止まって、残りの手順を覚えておきます。再起動してサインインすると、20 秒待ってから続きを流します。
- 進み具合は `gpu\ctl\status.txt` に、生きているかどうかは `gpu\ctl\alive.txt`（30 秒ごと）に書きます。

テスト中（Panel など）は、Switch の画面に触らずに置いておいてください。

## 1.1.0

- `archive [名前]`: そのジョブが始まってから（または前回の archive から）共有フォルダーの `logs` に届いたファイルを、`runs\<ジョブ名>\<番号>-<名前>` に分けて保存します。Panel を何回も続けて流しても、前の回のログが消えません。
- `update-watcher`: 共有フォルダーの `watch\Watch.ps1` で自分を置き換えて、起動し直します。これからは、見張り役の更新のために WatchSetup.cmd を実行し直す必要はありません。
