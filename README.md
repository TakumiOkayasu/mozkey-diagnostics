# Mozkey #472 の検証とログ採取

[PowerShell を開き](#powershell-を開く)、目的に合う手順に進んでください。

| やりたいこと | 手順 |
| --- | --- |
| 実際にロックを解除して症状を記録する | [ロック解除後の症状を採取する](#ロック解除後の症状を採取する) |
| 元の入力欄にフォーカスが戻った状態を模擬する | [隔離テストを実行する](#隔離テストを実行する) |

## PowerShell を開く

Windows で PowerShell 7 以降 (`pwsh`) を開きます。
引用符の中をファイルの展開先に変え、コマンドを貼り付けて `Enter` を押してください。

```powershell
Set-Location -LiteralPath 'C:\prog\mozkey-diagnostics'
```

## ロック解除後の症状を採取する

### ロック前に採取を始める

`interop` フォルダーは `Collect-MozkeyTrace.ps1` と同じ場所に置きます。
通常版の Mozkey でも Windows のイベントと操作結果を照合できます。
Mozkey がキーやクリックを受け取った記録も必要な場合は、再発前に[診断版を導入](#診断版-mozkey-を導入する)してください。

Windows のイベント (ETW) も採る場合は、PowerShell を「管理者として実行」で開き、次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -Minutes 20
```

管理者権限がない場合は、通常の PowerShell で操作結果とスナップショットを採ります。
スナップショットには、その時点で入力を受けていたアプリなどの状態が入ります。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -SnapshotsOnly -Minutes 20
```

1. 画面に出た保存先を控えます。
2. 採取キーの案内が出たら、普段症状が出るアプリに移ります。

ETW の開始に失敗しても、採取キーの案内が出ていれば操作結果とスナップショットを記録できます。
採取キーの登録に失敗した場合は、同じキーを使うアプリを閉じてから採取を始め直してください。

採取は20分で自動停止します。PC が起きている間は、ロック中も時間に含みます。
スリープと休止の時間は含めません。長く待つ場合は `-Minutes 20` の値を変えてください。

### 同じ入力欄で4項目を確認する

普段症状が出るアプリの空の入力欄にカーソルを置きます。パスワード、URL、メールアドレス、数値専用の欄は避けてください。
Mozkey を選び、タスクバーに `A` または `あ` と表示される IME ボタンを使います。

| 試す操作 | 症状が出たとき |
| --- | --- |
| 左 `Alt` を押しながらバッククォートを1回押す。US 配列では `1` の左のキーを `Shift` なしで押す | `A` のまま |
| IME ボタンを左クリックする | `A` のまま |
| IME ボタンにポインターを置き、クリックせず数秒待つ | ツールチップが出る |
| IME ボタンを右クリックする | メニューが開かない |

1. **ロック前**に4項目を試します。切り替えを試す前は `A` に戻します。
   切り替え前後の `A` と `あ`、ツールチップとメニューの有無を紙や別の端末に控えます。
   メニューが開いたら `Esc` で閉じます。
2. `A` に戻し、元の入力欄で `Ctrl+Shift+F8` を押して状態を保存します。
3. `Windows+L` でロックします。解除時刻を控え、元の入力欄にカーソルがあることを画面で確認します。
4. **解除直後**は PowerShell に切り替えず、同じ欄で4項目を試します。
   Alt+バッククォートで `あ` になったら、同じ欄でもう一度押して `A` に戻してから左クリックを試します。
   `A` に戻せなければ左クリックは未確認です。
   メニューが開いたら `Esc` で閉じ、記録する前に元の欄のカーソル位置を確かめます。

入力欄にカーソルを置いたまま、解除後の結果を記録します。

| 解除直後の結果 | 記録方法 |
| --- | --- |
| 4項目すべてが表の症状と一致した | `Ctrl+Shift+F9` |
| 4項目すべてを試し、1つ以上が表の症状と違った | `Ctrl+Shift+F10` |
| 試せない項目があった、または途中で別の入力欄に移った | 判定を保留し、確認できた項目だけを手元に控える |

結果を保存すると、Windows の設定によって確認音が鳴ります。
IME の選び直し、再ロック、アプリの再起動は解除後の結果を記録してから試してください。

比較する場合は、最初の採取後に新しいメモ帳の空欄で4項目を試し、結果を控えます。
元の欄に戻ると、フォーカスを移しただけで動作が戻ったかも確認できます。

### 採取を止める

`Ctrl+Shift+F11` で停止します。完了の表示が出たら、エクスプローラーで保存先の `captures\capture-*` を開いてください。

停止キーが効かない場合は、観察を終えてから別の PowerShell を開きます。
ETW を使った場合は管理者として開きます。[作業フォルダーに移動](#powershell-を開く)して次を実行してください。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Stop
```

保存先をもう一度表示するには、次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Status
```

### 結果と採取状況を確認する

`marks-*.json` に操作結果が入ります。スナップショットが採れた場合は同じファイルに入ります。

| 記録した結果 | `Step` | `OperatorResult` |
| --- | --- | --- |
| ロック前の状態 | `baseline-after` | `Observed` |
| 解除直後に4つの症状がそろった | `unlock-symptom` | `SymptomConfirmed` |
| 解除直後に4項目を試し、症状がそろわなかった | `unlock-no-symptom` | `SymptomNotObserved` |

採取が始まらなかった、解除後の記録がない、入力欄の状態を取得できなかった場合は、目で見た結果と採れなかったログを別々に控えます。
`SnapshotStatus` が `Unavailable` または `Pending` でも、保存済みの操作結果は読めます。

対象アプリの状態と照合するには、次の値を確認してください。カーソル位置は画面で確かめます。

- `GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` がともに `true`
- `ForegroundApplication` が対象アプリと一致

ETW を採取できた場合は `events.etl` が残り、変換に成功すると `events.csv` ができます。
生の ETL は Windows プロバイダーのペイロードを含むため、端末内に保管してください。

| 詳細を確認する処理 | ファイル |
| --- | --- |
| ETW の開始 | `etw-start.txt` |
| ETW の停止 | `etw-stop.txt` |
| CSV への変換 | `decoder.txt` |

### ほかの採取コマンド

対象アプリから PowerShell に切り替えられる場合は、次のコマンドも使えます。

| やりたいこと | 指定する引数 |
| --- | --- |
| 質問に答えながら採取する | `-Action Guided` |
| 採取中に操作した時刻を指定して記録する | `-Action Mark` と `-ObservedAt` |
| 状態だけを採る | `-Action Snapshot` |

## 隔離テストを実行する

1. x64 版 Windows に日本語キーボードを追加し、Mozkey をインストールします。
2. サインイン中のユーザーが入力方法に Mozkey を選べることを確認します。
3. 64 ビット版 PowerShell で次を実行します。管理者権限は不要です。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Invoke-Mozkey472Emulation.ps1
```

テストは付属の x64 診断用 DLL を別プロセスに読み込み、元の入力コンテキストに戻った状態を模擬します。
自動で終了するまで、キーボードやマウスの操作を控えてください。

| 操作 | 測定する内容 |
| --- | --- |
| Alt+バッククォートと IME ボタンの左クリック | 入力が切り替わるか |
| IME ボタンにポインターを置く | ツールチップの文言を取得できるか |
| IME ボタンの右クリック | メニュー表示 API `TrackPopupMenu` に到達するか |

ツールチップとメニューが実際に表示されるかは、[ロック解除後の操作](#同じ入力欄で4項目を確認する)で確かめてください。

| 画面の結果 | 意味 |
| --- | --- |
| 想定した隔離動作を確認しました | 最初から入力欄にフォーカスがある対照では、キーと左クリックの両方で切り替わった。復帰を模擬するとどちらも切り替わらず、ツールチップの文言を取得でき、メニュー表示 API に到達した |
| 測定結果が想定した隔離動作と異なりました | 測定できた。どの値が違ったかを `summary.txt` で確認する |
| 判定に必要な隔離ログを採取できませんでした | 準備や測定に失敗したか、対照で切り替わらず比較できなかった。画面の案内を読み、保存先が表示された場合は詳細ログも確認する |

結果は `captures\emulation-*` の `summary.txt` にあります。
測定値は `*.stdout.txt`、エラーの詳細は `*.stderr.txt` で確認できます。

## 診断版 Mozkey を導入する

Mozkey 側の受信イベントを採るには、診断版を導入します。
パッチの基点は `7f8af6b852907aab93d1551530407a434c6f044c` です。[診断パッチ](Mozkey-v1.1.0-diagnostics.patch)
隔離テスト用のビルド済み DLL は `diagnostic-tip` にあります。

1. 公式 Mozkey の v1.1.0 を別の作業ツリーに用意します。
2. 公式の手順に沿って依存ツールを準備します。[Mozkey の Windows ビルド手順](https://github.com/koyasi777/mozkey/blob/v1.1.0/docs/build_mozc_in_windows.md)
3. 公式 Mozkey の作業ツリーのルートで、パッチを適用できるか確認します。`$bundle` は診断リポジトリのパスです。

   ```powershell
   $bundle = 'C:\prog\mozkey-diagnostics'
   git apply --check "$bundle\Mozkey-v1.1.0-diagnostics.patch"
   ```

4. 確認が通ったら、同じ PowerShell で次を実行してインストーラーを作ります。

   ```powershell
   git apply "$bundle\Mozkey-v1.1.0-diagnostics.patch"
   Set-Location src
   python build_tools/update_deps.py
   python build_tools/build_qt.py --release --confirm_license
   bazelisk build package --config release_build --platforms=//:windows-x86_64
   ```

5. ビルドしたインストーラーを実行して診断版を導入します。

導入したら、ロック前に対象の入力欄で正常な操作を試してください。
採取後はキーの受信を `tip.keyboard.preserved` または `tip.keyboard.down` で確認します。
左クリックと右クリックの受信は `tip.button.left` と `tip.button.right` に残ります。
`mozkey_enable=0` は ETW が設定を受理したことを示します。対象アプリで診断版が動いたことは、正常時の受信イベントで確認してください。

## ETW ログを照合する

### 時刻を合わせる

`events.csv` の時刻は UTC です。JST に直すには9時間を足します。
各操作そのものの時刻は手元のメモと照合してください。

| フィールド | 入る時刻 |
| --- | --- |
| `MarkerUtc` | 結果を記録した時刻。採取キーを使った場合はキーを受け取った時刻 |
| `SnapshotUtc` | 前面のアプリの状態を採り始めた時刻 |
| `OperationUtc` | `-ObservedAt` で指定した操作時刻。指定しない場合は空欄 |

### キーやクリックの受信を確かめる

Windows のイベントと、タスクバーで見えたツールチップは Windows 側の観測です。
キーやクリックが Mozkey に届いたかは、診断版の受信イベントで確認します。
受信イベントが見当たらない場合は、次を確かめてください。

1. 正常時に同じ操作の受信イベントがあったか。
2. 操作時刻が採取範囲内か。`decoder.txt` の `Decoded UTC range` と CSV の行で確かめます。
3. `etw-start.txt` のプロバイダーごとの開始結果、`etw-stop.txt` と `decoder.txt` の欠落件数・読み取り結果に問題がないか。

ETL は 16 MB の循環形式です。古いイベントを上書きしても欠落件数が0の場合があります。
上の項目を確認できない場合は、配送の有無を判定できません。

| 観測 | 次に確認する箇所 |
| --- | --- |
| 診断版が対象プロセスでキーを受信した | 入力コンテキストの有無、キー処理の結果、IME の開閉 |
| Windows のメニュー要求と Mozkey の右クリック受信がある | メニューを開く条件、所有ウィンドウの有無、ポップアップの結果 |
| Windows の要求はあるが Mozkey の受信が見当たらない | 対象アプリで診断版が動いているか、正常時の受信ログ、TSF のイベント配送 |
| 元の入力欄だけで失敗する | 元のアプリの TSF 入力コンテキストや変換クライアント |
| 新しいメモ帳でも失敗する | Windows セッションで共有する TSF や IME プロファイル |

### イベント名の目安

| イベント | 読み取れること |
| --- | --- |
| `tip.lifecycle.activated` | 記録中に対象プロセスで診断版の入力サービスが有効になった |
| `tip.keyboard.preserved` | Mozkey の予約キー処理に到達した |
| `tip.keyboard.test_down` / `tip.keyboard.down` | キーの事前判定と処理。対応する `*_result` の `eaten` と `open` に結果が出る |
| `tip.button.left` / `tip.button.right` | Mozkey の IME ボタンのコールバックに到達した |
| `tip.button.popup_call` | `owner=0` ならメニューの所有ウィンドウを取得できなかった |
| `tip.button.popup_return` | `item_selected=0` はキャンセルや表示失敗でも返る |
| `tip.mode.focus` / `tip.mode.context` / `tip.mode.edit_request` / `tip.mode.edit_session` | 左クリック後に入力先の取得、編集要求、編集処理へ進んだか |
| `windows-tsf-ui` の 213～215 | Windows のメニュー要求、選択、キャンセル |

診断版が記録するキーは IME の切り替え候補に限ります。
Alt 修飾が落ちてバッククォートだけが届いた場合は、キーの行が出ません。
`open` と `A` や `あ` は IME の開閉を示します。かな入力とローマ字入力の切り替えは別に確認してください。

`tip.mode.left_click_result` の `scheduled=1` には、入力先の文書がなく処理不要と判断した場合も含まれます。
`tip.mode.focus` の `document` と、編集要求と編集処理の結果を照合してください。

### 記録するデータ

診断版はセキュアモードや、TSF が返すプライベート、パスワード、PIN の入力スコープに応じてイベントを抑えます。
入力スコープはフォーカス移動後に更新されます。
入力した文字列、ウィンドウのタイトル、選んだメニュー項目は記録対象外です。
Windows プロバイダーから CSV に出すのはメタデータのみです。

## 隔離テストの実行ファイルを再ビルドする

Visual Studio の x64 開発者コマンドプロンプトまたは開発者 PowerShell で、このリポジトリのルートに移動して実行します。

```text
cl /nologo /std:c++23 /utf-8 /EHsc /MT /W4 Mozkey472Emulation.cpp interop\TsfEmulation.cpp /link ole32.lib oleaut32.lib user32.lib uuid.lib dbghelp.lib
```

デコーダーと診断版 Mozkey の再ビルドは[開発手順](AGENTS.md#build-test-and-development-commands)を参照してください。

## 参照

隔離テストは `focus_control.cc` と `fix/windows-tsf-context-initialization` の回帰テストが元です。
ブランチ側のテストは `src/win32/tip/tsf_context_initialization_smoke.cc` です。
ブランチの回帰テストでは復帰を模擬し、キー、左クリック、Windows が変換した切り替えキーの3ケースが修正前に失敗し、修正後に通ることを確認しました。

[Mozkey Issue #472](https://github.com/koyasi777/mozkey/issues/472)
