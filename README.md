# Mozkey #472 の検証とログの取り方

**ロック解除後の状態を調べるときは、ロックする前に診断を始めてください。**
症状が出てから PowerShell に移ると、元の入力欄からフォーカスが外れます。

配布ファイルを同じフォルダーに展開してください。
Windows の PowerShell 7 以降で[そのフォルダーを開き](#powershell-を開く)、次のコマンドを実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1
```

「いま起きている症状は？」と表示されたら、番号を入力して Enter を押してください。
`1` を選ぶと、記録方法を選ぶ画面が開きます。どちらの画面でも `Q` で終了できます。

| 症状 | 選ぶ順番 | 記録方法 |
| --- | --- | --- |
| `A` から `あ` に切り替わらない | `1` → `1` | [通常版で入力先を記録する](#a-のまま切り替わらないとき) |
| `A` から `あ` に切り替わらない | `1` → `2` | [操作前後の内部状態を比べる](#切り替え操作の前後を比べる) (対応する診断 DLL と管理者権限が必要) |
| 入力欄にカーソルがあるのに `×` が出る | `2` | [通常版で表示とメニューの状態を記録する](#ime-の表示を記録する) |

## A のまま切り替わらないとき

1. `1` → `1` の順に選びます。
2. 「待機を開始しました」と表示されたら、PowerShell を開いたまま普段どおりに作業します。
3. 症状に気づいたら、その入力欄で `Ctrl+Shift+F9` を1回押してください。
   キーを受け取った時刻と入力先の状態を保存し、自動で終了します。

ショートカットを登録できない場合は、同じキーを使うアプリを閉じてやり直してください。
この方法で分かるのは、ショートカットを押した時点の状態です。
キーを押す前の状態を調べるには、[タイマーを使います](#切り替え操作の前後を比べる)。

メニューを使わずに始める場合は、次のコマンドを実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Watch -SnapshotsOnly
```

待機中の Windows イベント (ETW) も必要な場合は、管理者として PowerShell を開き、
上のコマンドから `-SnapshotsOnly` を外してください。
`Ctrl+Shift+F9` で記録を止めるとログを CSV に変換します。
ETW を開始できなくても、待機の案内が出れば時刻と入力先の状態は記録できます。

### 記録を止める

症状の記録を付けずに待機を終えるには `Ctrl+Shift+F11` を押します。
待機時間に上限を設ける場合は、開始コマンドに `-Minutes 20` などを付けてください。
PC が起きている間はロック中も時間に含み、スリープと休止の時間は除きます。

停止キーが効かない場合は、別の PowerShell を開きます。
ETW を使った場合は、別の PowerShell も管理者として開いてください。
[作業フォルダーに移動](#powershell-を開く)して次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Stop
```

保存先を見直すには次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Status
```

### 記録結果を確認する

終了後、画面に出た保存先 `captures\capture-*` を開きます。
F9 の記録は `marks-*.json` にあります。
`Step` は `symptom-observed`、`OperatorResult` は `Observed` です。

`SnapshotStatus` が `Unavailable` や `Pending` の場合も、症状に気づいて押した記録は読めます。
対象アプリを照合する場合は、次の値を確認します。入力欄のカーソル位置は画面で確かめてください。

- `ForegroundApplication` が対象アプリと一致
- `GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` がともに `true`

| ファイル | 内容 |
| --- | --- |
| `events.csv` | ETW の変換結果。日本時間は `jst` 列 |
| `etw-start.txt` / `etw-stop.txt` | ETW の開始 / 停止の詳細 |
| `decoder.txt` | ETL から CSV への変換の詳細 |
| `events.etl` | 変換前の ETW ログ。Windows プロバイダーのペイロードを含むため端末内に保管 |

## IME の表示を記録する

1. 最初の画面で `2` を選びます。
2. 対象アプリの入力欄にカーソルを置いたまま、タスクバーの IME 表示に合うキーを押してください。
3. 同じ入力欄で表示が変わったら、もう一方のキーを押してください。
4. `Ctrl+Shift+F11` で保存して終了します。片方だけでも保存できます。

| IME の表示 | 押すキー | 保存される `Step` |
| --- | --- | --- |
| `×` が出ている | `Ctrl+Shift+F9` | `ime-x-present` |
| `×` が出ていない | `Ctrl+Shift+F8` | `ime-x-absent` |

左 Alt だけを押したときや、`Win+L` でロックして解除したときも、操作の前後で同じように記録できます。
メニューを使わずに始める場合は、次のコマンドを実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action WatchImeX -SnapshotsOnly
```

### 表示とメニューの状態を比べる

保存先の `captures\capture-*` に `complete.txt` ができたら、`marks-*.json` を開きます。
`Step` はキーを押した人が見た表示です。どちらも `OperatorResult` は `Observed` です。
`SnapshotStatus` が `Unavailable` でも、選んだ表示は残ります。

| 項目 | `true` の意味 |
| --- | --- |
| `GuiMenuActive` | 前面のウィンドウを所有するスレッドが Win32 のメニューモードに入っている |
| `GuiMenuOwnerPresent` | メニューを所有するウィンドウがある |

`null` は GUI スレッドの状態を取得できなかったことを示します。
ショートカットを押すとメニューの状態が変わる可能性があります。
この記録だけでは、押す直前の状態や `×` が出た原因は分かりません。

## 切り替え操作の前後を比べる

**左 Alt+バッククォートは、画面に `[2/2]` が出てから押してください。**
[Mozkey PR #545] では、キー入力の事前判定や IME を開く処理で内部コンテキストを作成します。
先に切り替えを試すと、操作前の状態が分からなくなる可能性があります。
タイマーを使うのは、記録用のショートカットでも修飾キーが Mozkey に届く可能性があるためです。

### 準備

[内部状態の取得要求](interop/Mozkey472Snapshot.cs)に応答する診断 DLL を対象アプリに読み込ませてください。
付属の隔離テスト用 DLL、下記の v1.2.0 用パッチ、PR #545 の変更だけでは、この手順は使えません。

対象アプリと管理者として開いた PowerShell を並べます。
初回はロックせず、通常どおり切り替わるときに `tip.focus.snapshot` と切り替えキーの受信を記録できるか確かめてください。

### 操作手順

1. 最初の画面で `1`、次の画面で `2` を選びます。次のコマンドでも開始できます。

   ```powershell
   pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -RequireEtw -TipSnapshot
   ```

2. `[1/2]` が出たら、対象アプリの空の入力欄にカーソルを置き、IME を `A` にします。
   ロック解除後の症状を調べるときは、30秒以内に `Win+L` でロックして解除します。
   解除後はキーもマウスも操作せず、次の案内を待ってください。
3. `[2/2]` が出たら、同じ入力欄で左 Alt+バッククォートを1回だけ押します。
   操作時刻と IME の表示を紙か別の端末に控え、10秒後の記録が終わるまで同じ欄で待ちます。
4. 「記録を終了しました」と表示されたら、画面に出た保存先を開きます。

操作前に DLL から応答がなければ、切り替えを促さずに終了します。
操作後に応答がなかった場合も、操作前の記録は残ります。
時間内にロックを解除できなかった場合や、入力先が変わった場合は、最初からやり直してください。

### 操作前後のログを照合する

1. 保存先の `marks-*.json` で、`Step` が `unlock-before` と `unlock-after-alt` のファイルを開きます。
   両方で `GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` が `true`、
   `TipSnapshotStatus` が `Acknowledged` であることを確認します。
2. 2件の `ForegroundProcessId` と `FocusThreadId` がそれぞれ一致するか確認します。
   同じスレッドに複数の入力欄がある場合、ログだけでは同じ欄かどうかを判別できません。
3. `events.csv` で、同じ `pid` と `tid` の `tip.focus.snapshot` を探します。
   `utc` 列の時刻が各 `TipSnapshotUtc` と同じミリ秒か、その直後の行を確認してください。
   `MarkerUtc` はタイマーの待機を始める前の時刻です。

`Acknowledged` は DLL が応答したことを示します。
対応するイベントが片方でも見つからない場合や、どのイベントか特定できない場合は比較できません。

`hr` と `top_hr` で読み取りに成功したかを確かめ、次の3項目を比べます。

| 項目 | `1` の意味 |
| --- | --- |
| `document` | TSF の文書がある |
| `context` | スタックの先頭に TSF コンテキストがある |
| `managed` | そのコンテキストに対応する Mozkey の内部コンテキストがある |

たとえば、前後とも `document=1 context=1` で、`managed` が `0` から `1` に変わった場合、
2回の記録の間に内部コンテキストが作られたことが分かります。
切り替え操作が原因かを調べるには、途中のフォーカス通知を確認し、何も操作しなかった場合とも比べます。

| 症状 | 次に確認すること |
| --- | --- |
| `A` のまま | 操作に対応する `tip.keyboard.preserved` または `tip.keyboard.test_down` があれば、Mozkey にキーが届いています。`*_result` の `eaten` と `open` を確認します。 |
| `A` のままで受信記録がない | 正常時に同じイベントが出るか、ETW に欠落がないかを確認します。Alt の情報が失われ、別のキーとして届いた可能性もあります。 |
| `×` が出る | `document`、`context` と `GuiMenuActive` を照合します。文書とコンテキストがあっても、TSF の `GUID_COMPARTMENT_KEYBOARD_DISABLED` や表示の更新は別途確認が必要です。 |

### ロックが30秒を超える場合や、ほかの操作を試す場合

管理者の PowerShell で `-Action Record -RequireEtw` を指定して記録を始めます。
別の PowerShell で展開先を開き、次のコードをまとめて実行してください。
最初の30秒間に対象の入力欄に戻ります。
ロックが長引く場合は、先頭に `Start-Sleep` を入れて最初の記録を解除後に合わせます。

```powershell
$trace = '.\Collect-MozkeyTrace.ps1'
$before = & $trace -Action Mark -TipSnapshot -Step before -DelaySeconds 30
if ($before -and (Get-Content -LiteralPath $before -Raw | ConvertFrom-Json).TipSnapshotStatus -eq 'Acknowledged') {
  & $trace -Action Mark -TipSnapshot -Step after -DelaySeconds 10
}
```

最初に「診断 DLL が応答しました」と出たら、次の記録までに調べたい操作を1つだけ試します。
応答がなければ2回目の記録には進みません。
何も操作しない場合も含め、記録中は同じ入力欄にフォーカスを置き、最後に `-Action Stop` で保存します。

左 Alt 単独のほか、左右のクリックも試せます。`tip.button.left` と `tip.button.right` はクリックの受信を示します。
左クリックではスタックの底のコンテキストを使うため、`tip.mode.context` も照合してください。
右クリックでは `tip.button.popup_call` の `owner` を確認します。

[Mozkey PR #545]: https://github.com/koyasi777/mozkey/pull/545

## ロック前後の動作を比較する

ロック前と解除直後に同じ操作を試して比べる場合は、`Record -FocusSafe` を使います。
解除後にキーを押す前の状態も調べるには、[タイマーを使って操作前後を比べてください](#切り替え操作の前後を比べる)。
Mozkey 本体の状態を調べる場合は、[診断版](#診断版-mozkey-を導入する)を入れ、管理者の PowerShell を開いてください。
`-RequireEtw` を付けると、ETW の開始や Mozkey プロバイダーの有効化に失敗した時点で記録を終了し、`etw-start.txt` に結果を残します。
入力先の状態だけを記録する場合は `-RequireEtw` の代わりに `-SnapshotsOnly` を指定してください。
[作業フォルダーに移動](#powershell-を開く)してから実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -RequireEtw -Minutes 20
```

v1.2.0 では、キーボードフォーカスがない場合の右クリックメニューの処理が変更されています。
[Mozkey v1.2.0 のリリースノート](https://github.com/koyasi777/mozkey/releases/tag/v1.2.0)

### 同じ入力欄で4項目を確認する

普段症状が出るアプリの空欄で Mozkey を選びます。パスワード、URL、メールアドレス、数値専用の欄は避けます。
IME ボタンはタスクバーの `A` または `あ` です。

| 操作 | 従来の症状 |
| --- | --- |
| 左 `Alt` とバッククォートを押す。US 配列では `1` の左のキーを `Shift` なしで押す | `A` のまま |
| IME ボタンを左クリック | `A` のまま |
| IME ボタンにポインターを置き、クリックせず数秒待つ | ツールチップが出る |
| IME ボタンを右クリック | メニューが開かない |

1. ロック前に4項目を試し、切り替え前後の `A` と `あ`、ツールチップとメニューの有無を紙や別端末に控えます。
   切り替えを試す前とロック前は `A` に戻し、メニューは `Esc` で閉じます。
2. 同じ欄で `Ctrl+Shift+F8` を押します。`Windows+L` でロックし、解除時刻を控えます。
3. 解除直後は PowerShell に切り替えず、元の欄にカーソルがあることを確かめて同じ4項目を試します。
   Alt+バッククォートで `あ` になったら、同じ欄でもう一度押して `A` に戻してから左クリックします。
   `A` に戻せなければ左クリックは未確認です。メニューは `Esc` で閉じます。
4. 元の欄にカーソルを置いたまま、結果に合うキーを押してください。

| 比較結果 | キー | `Step` / `OperatorResult` |
| --- | --- | --- |
| ロック前の状態 | `Ctrl+Shift+F8` | `baseline-after` / `Observed` |
| 4項目とも表の症状と一致 | `Ctrl+Shift+F9` | `unlock-symptom` / `SymptomConfirmed` |
| 4項目をすべて試し、1つ以上が違う | `Ctrl+Shift+F10` | `unlock-no-symptom` / `SymptomNotObserved` |
| 試せない項目がある、または別の欄に移った | 判定を保留し、確認した項目を控える | |

Windows の設定に応じて、記録時に確認音が鳴ります。IME の選び直し、再ロック、アプリの再起動は記録後に試してください。
必要に応じて、新しいメモ帳の空欄でも4項目を試して結果を控えます。元の欄に戻ると、フォーカスの移動だけで復帰したかを確認できます。
比較を終えたら [記録を止めてください](#記録を止める)。

### ほかの記録方法

PowerShell に切り替えられる場合に使います。

| 用途 | 引数 |
| --- | --- |
| 質問に答えながら記録 | `-Action Guided` |
| 記録中に操作時刻を指定してマークを付ける | `-Action Mark` と `-ObservedAt` |
| ETW 記録中にタイマーで Mozkey の内部状態を記録 | `-Action Mark -TipSnapshot -DelaySeconds 30` |
| 現在の入力先の状態だけを保存 | `-Action Snapshot` |

### PowerShell を開く

相対パスのコマンドを使う場合は、PowerShell 7 以降を開き、引用符の中をファイルの展開先に変えて実行します。

```powershell
Set-Location -LiteralPath 'C:\path\to\mozkey-diagnostics'
```

## 隔離テストを実行する

1. x64 版 Windows に日本語キーボードと Mozkey を用意し、サインイン中のユーザーが Mozkey を選べることを確かめます。
2. [作業フォルダー](#powershell-を開く)から、64 ビット版 PowerShell で次を実行します。管理者権限は不要です。

   ```powershell
   pwsh -NoProfile -ExecutionPolicy Bypass -File .\Invoke-Mozkey472Emulation.ps1
   ```

付属の v1.1.0 系の x64 診断用 DLL を別プロセスで読み込み、元の入力コンテキストへの復帰を模擬します。
自動で終了するまでキーボードやマウスの操作を控えてください。

Alt+バッククォートと左クリックによる切り替え、ツールチップの文言、右クリック時の `TrackPopupMenu` への到達を測ります。
実際に表示されるかは[ロック解除後の操作](#同じ入力欄で4項目を確認する)で確かめてください。

| 画面の結果 | 読み方 |
| --- | --- |
| 想定した隔離動作を確認しました | フォーカスが最初からあると両操作で切り替わった。復帰を模擬するとどちらも切り替わらず、ツールチップの文言を取得し、メニュー API に到達した |
| 測定結果が想定した隔離動作と異なりました | 測定できた。違った値は `summary.txt` で確認 |
| 判定に必要な隔離ログを取得できませんでした | 準備・測定に失敗したか、対照が切り替わらず比較できなかった。画面の案内と、保存先が出た場合は詳細ログを確認 |

結果は `captures\emulation-*` の `summary.txt` です。
測定値は `*.stdout.txt`、エラーの詳細は `*.stderr.txt` で確認できます。

## 診断版 Mozkey を導入する

Mozkey 自身がキーやクリックを受け取った記録も必要な場合に使います。[v1.2.0 用の診断パッチ](Mozkey-v1.2.0-diagnostics.patch)
公式 Mozkey の v1.2.0 (`ba398762010647a2f564801d574d3fdffa395470`) を別の作業ツリーに用意し、依存ツールを準備します。
[Mozkey の Windows ビルド手順](https://github.com/koyasi777/mozkey/blob/v1.2.0/docs/build_mozc_in_windows.md)

1. Mozkey の作業ツリーのルートで、`$bundle` を診断リポジトリのパスに変えて実行します。

   ```powershell
   $bundle = 'C:\path\to\mozkey-diagnostics'
   git apply --check "$bundle\Mozkey-v1.2.0-diagnostics.patch"
   ```

2. 確認が通ったら、同じ PowerShell でパッチを適用し、インストーラーをビルドします。

   ```powershell
   git apply "$bundle\Mozkey-v1.2.0-diagnostics.patch"
   Set-Location src
   python build_tools/update_deps.py
   python build_tools/build_qt.py --release --confirm_license
   bazelisk build package --config release_build --platforms=//:windows-x86_64
   ```

3. ビルドしたインストーラーで導入します。
   左 Alt+バッククォートや左右のクリックが受信ログに出ることを、対象アプリで操作が正常なときに確かめます。

## ETW ログを照合する

### 時刻を合わせる

`events.csv` の `jst` 列と、`marks-*.json` または `snapshot-*.json` の以下の時刻を照合します。

| フィールド | 時刻 (JST) |
| --- | --- |
| `MarkerJst` | 結果を保存する操作の時刻。ショートカットではキー入力を受け取った時刻 |
| `SnapshotJst` | 前面のアプリの状態を調べ始めた時刻 |
| `OperationJst` | `-ObservedAt` で指定した操作時刻。指定しなければ空欄 |

### ロック解除後に Mozkey の入力先が戻ったかを比較する

`events.csv` の `pid` を記録時の `ForegroundProcessId` と照合し、解除直後の行を、症状が出た回と正常な回で比較します。
正常時の比較には解除直後に左 Alt+バッククォートで `A` から `あ` に切り替わった回を使います。

| Mozkey のイベント | 確認する値 |
| --- | --- |
| `tip.focus.thread_return` | `hr` と `document`。スレッドにフォーカスが戻った時点で入力先を取得できたか |
| `tip.focus.document` / `tip.focus.document_top` | `document` と `context`。その後の通知で入力先と入力コンテキストを取得できたか |
| `tip.keyboard.preserved` / `tip.keyboard.test_down` | 切り替えキーが Mozkey まで届いたか |

症状が出た回で `document=0` のあとに入力先を取得できた記録がなければ、フォーカス復帰処理を確認します。
イベントが見当たらない場合は、下の手順で診断版の動作と記録の欠落を確認してください。

### キーやクリックの受信を確かめる

Windows のイベントとツールチップは Windows 側の観測です。
Mozkey の受信は診断版の受信イベントで確認します。`mozkey_enable=0` は ETW が設定を受理したことを示します。

受信イベントが見当たらない場合は次の項目を確認してください。

1. 対象アプリで診断版が動き、正常時に同じ操作の受信が記録されたか。
2. `events.csv` の `jst` 列で見て、操作した時間帯の行が残っているか。
3. `etw-start.txt` のプロバイダー開始結果と、`etw-stop.txt`・`decoder.txt` の欠落件数や読み取り結果に問題がないか。

ETL は 16 MB の循環形式です。古いイベントを上書きしても欠落件数が0の場合があります。
これらを確認できない場合は、配送の有無を判定できません。

| 観測 | 次に確認する箇所 |
| --- | --- |
| 診断版が対象プロセスでキーを受信 | 入力コンテキスト、キー処理の結果、IME の開閉 |
| Windows のメニュー要求と Mozkey の右クリック受信がある | メニューを開く条件、所有ウィンドウ、ポップアップの結果 |
| Windows の要求があり、Mozkey の受信が見当たらない | 対象アプリでの診断版の動作、正常時の受信、TSF のイベント配送 |
| 元の入力欄だけで失敗 | 元のアプリの TSF 入力コンテキストや変換クライアント |
| 新しいメモ帳でも失敗 | Windows セッションで共有する TSF や IME プロファイル |

### イベント名の目安

| イベント | 読み方 |
| --- | --- |
| `tip.lifecycle.activated` | 対象プロセスで診断版の入力サービスが有効になった |
| `tip.keyboard.preserved` | Mozkey の予約キー処理に到達 |
| `tip.keyboard.test_down` / `tip.keyboard.down` | キーの事前判定と処理。結果は `*_result` の `eaten` と `open` |
| `tip.button.left` / `tip.button.right` | Mozkey の IME ボタンが左 / 右クリックを受信 |
| `tip.button.popup_call` | v1.2.0 用診断版では `owner=0` の場合、所有ウィンドウを取得できず、メニュー API の呼び出しを見送った |
| `tip.button.popup_return` | `item_selected=0` はキャンセルや表示失敗でも返る |
| `tip.mode.focus` / `tip.mode.context` / `tip.mode.edit_request` / `tip.mode.edit_session` | 左クリック後の入力先取得、編集要求、編集処理 |
| `windows-tsf-ui` の 213～215 | Windows のメニュー要求、選択、キャンセル |

記録するキーは IME の切り替え候補に限ります。Alt 修飾が落ち、バッククォートだけが届いた場合はキーの行が出ません。
`open` と `A`・`あ` は IME の開閉です。かな入力とローマ字入力の切り替えは別に確かめてください。

`tip.mode.left_click_result` の `scheduled=1` には、入力先の文書がなく処理不要と判断した場合も含まれます。
`tip.mode.focus` の `document` と、編集要求・編集処理の結果を照合してください。

### 記録するデータ

診断版はセキュアモードや、TSF が返すプライベート、パスワード、PIN の入力スコープに応じてイベントを抑えます。
入力スコープはフォーカス移動後に更新されます。入力した文字列、ウィンドウのタイトル、選んだメニュー項目は記録しません。
Windows プロバイダーから CSV に出すのはメタデータのみです。

## 隔離テストの実行ファイルを再ビルドする

Visual Studio の x64 開発者コマンドプロンプトまたは開発者 PowerShell で、このリポジトリのルートから実行します。

```text
cl /nologo /std:c++23 /utf-8 /EHsc /MT /W4 Mozkey472Emulation.cpp interop\TsfEmulation.cpp /link ole32.lib oleaut32.lib user32.lib uuid.lib dbghelp.lib
```

デコーダーと診断版 Mozkey の再ビルドは[開発手順](AGENTS.md#build-test-and-development-commands)を参照してください。

## 参照

隔離テストの元は `focus_control.cc` と `fix/windows-tsf-context-initialization` の回帰テストです。
ブランチ側のテストは `src/win32/tip/tsf_context_initialization_smoke.cc` にあります。
復帰を模擬した3ケース (キー、左クリック、Windows が変換した切り替えキー) は、修正前に失敗し、修正後に成功しました。

- [Mozkey Issue #472](https://github.com/koyasi777/mozkey/issues/472)
- [付属の隔離テスト用 DLL の v1.1.0 診断パッチ](https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/e794d44ad22659eb7281ab516ef62f015c4f9b5d658e3feb2fd558d8b3a04b17/Mozkey-v1.1.0-diagnostics.patch)
