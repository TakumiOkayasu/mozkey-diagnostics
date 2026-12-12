# Mozkey #472 の検証とログの取り方

配布ファイルを同じフォルダーに展開し、Windows の PowerShell 7 でそのフォルダーを開いてください。
次のコマンドを実行すると「いま起きている症状は？」と表示されます。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1
```

| 選択 | 症状 | 記録するもの | 準備 |
| --- | --- | --- | --- |
| `1` | `A` のまま切り替わらない | [切り替え操作の前後の内部状態](#切り替え操作の前後を採る) | 管理者の PowerShell、採取要求に応答する診断 DLL |
| `2` | `×` が表示される | [IME の表示と入力先の状態](#ime-の表示を記録する) | 通常版の Mozkey |

## ロック解除後の症状を記録する

### ロック前に準備する

通常版の Mozkey で、症状に気づいた時点の入力先の状態を1回記録します。
採取まで同じ入力欄にフォーカスを置いたままにできます。

1. 配布ファイルを同じフォルダーに展開します。Windows の PowerShell 7 以降 (`pwsh`) で、
   引用符の中をスクリプトのパスに変えて実行してください。

   ```powershell
   pwsh -NoProfile -ExecutionPolicy Bypass -File 'C:\path\to\mozkey-diagnostics\Collect-MozkeyTrace.ps1' -Action Watch -SnapshotsOnly
   ```

2. 「待機を開始しました」と表示されたら、PowerShell を開いたまま普段どおりに作業します。
3. 入力切り替えなどの不具合に気づいたら、その入力欄で `Ctrl+Shift+F9` を押してください。
   キー入力を受け取った時刻と入力先の状態を保存し、自動で終了します。

ショートカットを登録できない場合は、同じキーを使うアプリを閉じてやり直してください。

発生前からの Windows のイベント (ETW) も必要なら、PowerShell を「管理者として実行」で開き、
引用符の中をスクリプトのパスに変えて次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File 'C:\path\to\mozkey-diagnostics\Collect-MozkeyTrace.ps1' -Action Watch
```

待機中の Windows イベントを ETW で記録し、`Ctrl+Shift+F9` で記録を止めるとログを CSV に変換します。
ETW を開始できなくても、待機の案内が出れば症状に気づいた時刻と入力先の状態を記録できます。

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

症状の選択画面で `2` を選びます。コマンドで直接始める場合は、展開先で次を実行してください。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action WatchImeX -SnapshotsOnly
```

対象アプリの入力欄にカーソルを置きます。
その欄からフォーカスを移さず、タスクバーの IME 表示に合うキーを押してください。

| 目的 | キー | `Step` |
| --- | --- | --- |
| `×` が出ていない | `Ctrl+Shift+F8` | `ime-x-absent` |
| `×` が出ている | `Ctrl+Shift+F9` | `ime-x-present` |
| 採取を終了して保存する | `Ctrl+Shift+F11` | |

F8 と F9 を押すたびに、目視した結果と前面ウィンドウの状態を同じ `captures\capture-*` の `marks-*.json` に保存します。
どちらの目視結果も `OperatorResult` は `Observed` です。押さなかった側は未観察です。
`SnapshotStatus` が `Unavailable` の場合も、目視結果は残ります。
保存先に `complete.txt` ができたら採取は完了です。

左 Alt 単独の前後や `Win+L` でのロック前後を比べるときも、同じ欄で表示に合うキーを押します。
`GuiMenuActive` は前面ウィンドウを所有するスレッドが Win32 のメニューモードに入っているか、
`GuiMenuOwnerPresent` はメニューを所有するウィンドウがあるかどうかを示します。
`null` は GUI スレッドの状態を取得できなかったことを示します。

## 切り替え操作の前後を採る

ロック解除後、左 Alt+バッククォートを押す前に、同じ入力欄の内部状態をタイマーで採ります。
[Mozkey PR #545] ではキーの事前判定や IME を開く要求で内部コンテキストを作るため、
採取ショートカットの修飾キーも Mozkey に届けば状態を変える可能性があります。

対象アプリに内部状態の採取要求に応答する診断 DLL を読み込ませます。
PR #545 の本体差分と下記の v1.2.0 用パッチには、この受信処理が含まれていません。
最初はロックを省いて手順を通し、正常時の `tip.focus.snapshot` と切り替えキーの受信が記録されるか確認します。

1. 対象アプリと管理者の PowerShell 7 を並べ、症状の選択画面で `1` を選びます。
   コマンドで直接始める場合は、展開先で次を実行してください。

   ```powershell
   pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -RequireEtw -TipSnapshot
   ```

2. `1/2 操作前の採取` が出たら、対象アプリの空の入力欄で IME の表示を `A` にします。
   症状を再現する回は30秒以内に `Win+L` でロックして解除します。
   次の案内が出るまで、元の入力欄でキーやマウスを操作せずに待ってください。
3. `2/2 操作後の採取` が出たら、同じ欄で左 Alt+バッククォートを1回だけ押します。
   操作時刻と IME の表示を控え、10秒後の採取が終わるまで同じ欄で待ってください。
4. `記録を終了しました` が出たら、表示された `captures\capture-*` を開きます。
   `unlock-before` と `unlock-after-alt` のマークを `events.csv` と照合します。

最初の採取に失敗すると、記録を保存して終了します。対象の入力欄と診断 DLL を確かめてから取り直してください。
解除や切り替えが採取時刻に間に合わなかった回も取り直します。

30秒を超えるロック、左右クリック、左 Alt 単独、操作なしの比較では、`-Action Record -RequireEtw` で記録を始めます。
別の PowerShell で `-Action Mark -TipSnapshot` を2回続けて実行するブロックを用意してください。
`-Step` で前後の目印を、`-DelaySeconds` で各採取までの待機時間を指定します。
ロック時間が長い回はブロックの先頭に `Start-Sleep` を入れ、解除後に最初の採取が行われるようにしてください。
採取が終わるまで同じ入力欄にフォーカスを置き、最後に `-Action Stop` で保存します。

### 操作前後のログを照合する

両マークで `ForegroundProcessId` と `FocusThreadId` が一致することを確認します。
`GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` は、どちらのマークでも `true` が必要です。
入力欄が同じかは目視でも確認してください。記録した PID と TID はスレッドまでの識別情報です。
両方の `TipSnapshotStatus` が `Acknowledged` なら、同じ `pid` と `tid` で各 `TipSnapshotUtc` と同じミリ秒か、その直後にある
`tip.focus.snapshot` を `events.csv` の `utc` 列で探します。タイマーで採取した場合、`MarkerUtc` は待機開始前の時刻です。
応答や対応するイベントが欠けた回は、内部状態の比較を保留します。

`hr` と `top_hr` で読み取り結果を確認し、`document`、`context`、`managed` を比べます。
順に、TSF の文書、スタック先頭の TSF コンテキスト、その Mozkey 内部コンテキストの有無です。
左クリックによる IME の切り替えではスタック底のコンテキストを使うため、`tip.mode.context` の値も照合します。

| 目視とログ | 読み方 |
| --- | --- |
| 操作前は `document=1 context=1 managed=0`。切り替えの受信を挟み `managed=1` | 採取の間に内部コンテキストが作られた。操作との因果は、間のフォーカス通知や操作を挟まない回も見て判断する |
| 切り替え後も `A` で操作に対応する `tip.keyboard.preserved` または `tip.keyboard.test_down` がある | 操作が Mozkey の処理に到達した。`*_result` の `eaten` と `open` で処理結果を確認する |
| 切り替え後も `A` で受信イベントが見つからない | 正常時の受信と ETW の欠落を確かめる。Alt 修飾が落ちて対象外のキーとして届いた可能性も残る |
| `×` が出ている | `document`、`context` と `GuiMenuActive` を照合する。文書とコンテキストを取得できる場合も、TSF の `GUID_COMPARTMENT_KEYBOARD_DISABLED` や表示更新は別途調べる |

左右クリックの到達は `tip.button.left` / `tip.button.right`、右クリックのメニュー呼び出しは `tip.button.popup_call` で確認します。
通常版でも、IME の表示と Win32 のメニュー状態を照合できます。[IME の表示を記録する](#ime-の表示を記録する)

[Mozkey PR #545]: https://github.com/koyasi777/mozkey/pull/545

## ロック前後の動作を比較する

ロック前と解除直後に同じ操作を試して比べる場合は、`Record -FocusSafe` を使います。
解除直後の初回操作より前に内部状態を採る場合は、[切り替え操作の前後を採る](#切り替え操作の前後を採る)を参照してください。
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
| ETW 記録中にタイマーで Mozkey の内部状態を採る | `-Action Mark -TipSnapshot -DelaySeconds 30` |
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
