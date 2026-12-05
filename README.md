# Mozkey #472 の検証とログ採取

症状が出る PC で、ロックする前に[ログ採取を始めてください](#ロック前に採取を始める)。
採取中は[押すキーと判定条件](#同じ入力欄で4項目を確認する)を確認できます。
フォーカスが元の入力欄に戻るときの動作を自動で調べる場合は、[隔離テスト](#隔離テストを実行する)を使います。

## PowerShell を開く

Windows で PowerShell 7 以降 (`pwsh`) を開きます。
次のパスをファイルの展開先に変え、貼り付けて `Enter` を押してください。

```powershell
Set-Location -LiteralPath 'C:\prog\mozkey-diagnostics'
```

## ロック解除後の症状を採取する

### ロック前に採取を始める

`Collect-MozkeyTrace.ps1` と同じ場所に `interop` を置きます。
通常版の Mozkey でも Windows のイベントと操作結果を照合できます。
Mozkey がキーやクリックを受信した記録も必要なら、再発前に[診断版を導入](#診断版-mozkey-を導入する)してください。

**Windows のイベント (ETW) も採る**場合は、PowerShell を「管理者として実行」で開き、
[作業フォルダーに移動](#powershell-を開く)して次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -Minutes 20
```

**管理者権限がない**場合は、通常の PowerShell で[作業フォルダーに移動](#powershell-を開く)し、次を実行します。
操作結果と、その時点で入力を受けていたアプリなどの状態 (スナップショット) を採ります。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -SnapshotsOnly -Minutes 20
```

保存先を控え、採取キーの案内が出たら普段症状が出るアプリに移ってください。
ETW の開始に失敗しても、案内が出れば操作結果とスナップショットを記録できます。
採取キーを登録できない場合は、同じキーを使うアプリを閉じてやり直します。

採取は20分で自動停止します。ロック中も PC が起きていれば時間に含み、スリープと休止の時間は除きます。
長く待つ場合は `-Minutes 20` の値を変えてください。

### 同じ入力欄で4項目を確認する

普段症状が出るアプリの空欄にカーソルを置き、Mozkey を選びます。
パスワード、URL、メールアドレス、数値専用の欄は避けてください。IME ボタンはタスクバーの `A` または `あ` です。

| 操作 | 症状が出たとき |
| --- | --- |
| 左 `Alt` を押しながらバッククォートを1回押す。US 配列では `1` の左のキーを `Shift` なしで押す | `A` のまま |
| IME ボタンを左クリック | `A` のまま |
| IME ボタンにポインターを置き、クリックせず数秒待つ | ツールチップが出る |
| IME ボタンを右クリック | メニューが開かない |

1. **ロック前**に4項目を試します。切り替えを試す前は `A` に戻し、開いたメニューは `Esc` で閉じます。
   切り替え前後の `A` と `あ`、ツールチップとメニューの有無を紙や別の端末に控えてください。
2. `A` に戻し、同じ欄にカーソルを置いたまま `Ctrl+Shift+F8` を押します。
3. `Windows+L` でロックします。解除時刻を控え、元の欄にカーソルがあることを確認します。
4. **解除直後**は PowerShell に切り替えず、同じ欄で4項目を試してください。
   Alt+バッククォートで `あ` になったらもう一度押し、`A` に戻してから左クリックします。
   `A` に戻せなければ左クリックは未確認です。開いたメニューは `Esc` で閉じます。
5. 元の欄にカーソルがあることを確かめ、次の表で結果を記録します。

| 解除後の結果 | 記録 |
| --- | --- |
| 4項目とも表の症状と一致した | `Ctrl+Shift+F9` |
| 4項目をすべて試し、1つでも表と違った | `Ctrl+Shift+F10` |
| 試せない項目があった、または途中で別の欄に移った | 判定を保留し、確認できたことだけ手元に控える |

保存時は Windows の設定に応じて確認音が鳴ります。IME の選び直し、再ロック、アプリ再起動は結果を記録してから試してください。
比較する場合は、最初の採取後に新しいメモ帳の空欄で4項目を試して控えます。
元の欄に戻ると、フォーカスを移しただけで動作が戻ったかも確認できます。

### 採取を止める

`Ctrl+Shift+F11` を押し、完了が表示されたらエクスプローラーで `captures\capture-*` を開きます。
停止キーが効かない場合は観察を終え、別の PowerShell を開きます。
ETW を使った場合は「管理者として実行」で開いてください。
[作業フォルダーに移動](#powershell-を開く)して次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Stop
```

保存先を再表示するには次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Status
```

### 結果と採取状況を確認する

操作結果と取得できたスナップショットは `marks-*.json` に入ります。

| 押したキー | `Step` | `OperatorResult` |
| --- | --- | --- |
| `Ctrl+Shift+F8` | `baseline-after` | `Observed` |
| `Ctrl+Shift+F9` | `unlock-symptom` | `SymptomConfirmed` |
| `Ctrl+Shift+F10` | `unlock-no-symptom` | `SymptomNotObserved` |

`SnapshotStatus` が `Unavailable` や `Pending` でも、保存済みの操作結果は読めます。
採取を始められなかった、解除後の記録がない、状態を取得できなかった場合は、目視結果と採れなかったログを別々に控えます。

対象アプリを照合するときは次の値を確認してください。カーソル位置は画面で確かめます。

- `ForegroundApplication` が対象アプリと一致
- `GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` がともに `true`

| ファイル | 内容 |
| --- | --- |
| `events.etl` | 採取した ETW。Windows プロバイダーのペイロードを含むため端末内に保管 |
| `events.csv` | 変換できた ETW のイベント |
| `etw-start.txt` / `etw-stop.txt` | ETW の開始 / 停止の詳細 |
| `decoder.txt` | ETL から CSV への変換の詳細 |

### ほかの採取コマンド

PowerShell に切り替えられるときは、次の引数を使えます。

| 用途 | 引数 |
| --- | --- |
| 質問に答えながら採取 | `-Action Guided` |
| 採取中に操作時刻を指定して記録 | `-Action Mark` と `-ObservedAt` |
| 状態だけを採取 | `-Action Snapshot` |

## 隔離テストを実行する

1. x64 版 Windows に日本語キーボードを追加し、Mozkey をインストールします。
2. サインイン中のユーザーが入力方法に Mozkey を選べることを確認します。
3. [作業フォルダー](#powershell-を開く)から、64 ビット版 PowerShell で次を実行します。管理者権限は不要です。

   ```powershell
   pwsh -NoProfile -ExecutionPolicy Bypass -File .\Invoke-Mozkey472Emulation.ps1
   ```

付属の x64 診断用 DLL を別プロセスで読み込み、元の入力コンテキストに戻った状態を模擬します。
自動で終了するまでキーボードやマウスの操作を控えてください。

Alt+バッククォートと左クリックによる切り替え、ツールチップ文言の取得、右クリック処理の `TrackPopupMenu` への到達を測ります。
実際の表示は[ロック解除後の操作](#同じ入力欄で4項目を確認する)で確かめてください。

| 画面の結果 | 読み方 |
| --- | --- |
| 想定した隔離動作を確認しました | 最初から入力欄にフォーカスがあると、キーと左クリックの両方で切り替わった。復帰の模擬ではどちらも切り替わらず、ツールチップの文言を取得しメニュー API に到達した |
| 測定結果が想定した隔離動作と異なりました | 測定はできた。違った値は `summary.txt` で確認 |
| 判定に必要な隔離ログを採取できませんでした | 準備や測定に失敗したか、対照で切り替わらず比較できなかった。画面の案内と、保存先が表示された場合は詳細ログを確認 |

結果は `captures\emulation-*` の `summary.txt` です。
測定値は `*.stdout.txt`、エラーの詳細は `*.stderr.txt` で確認できます。

## 診断版 Mozkey を導入する

公式 Mozkey の v1.1.0 を別の作業ツリーに用意し、依存ツールを準備します。
[Mozkey の Windows ビルド手順](https://github.com/koyasi777/mozkey/blob/v1.1.0/docs/build_mozc_in_windows.md)

パッチの基点は `7f8af6b852907aab93d1551530407a434c6f044c` です。[診断パッチ](Mozkey-v1.1.0-diagnostics.patch)
隔離テスト用のビルド済み DLL は `diagnostic-tip` にあります。

1. Mozkey の作業ツリーのルートで、`$bundle` を診断リポジトリのパスに変更して実行します。

   ```powershell
   $bundle = 'C:\prog\mozkey-diagnostics'
   git apply --check "$bundle\Mozkey-v1.1.0-diagnostics.patch"
   ```

2. 確認が通ったら、同じ PowerShell でビルドします。

   ```powershell
   git apply "$bundle\Mozkey-v1.1.0-diagnostics.patch"
   Set-Location src
   python build_tools/update_deps.py
   python build_tools/build_qt.py --release --confirm_license
   bazelisk build package --config release_build --platforms=//:windows-x86_64
   ```

3. ビルドしたインストーラーで導入します。次の採取ではロック前に対象欄で正常な操作を試してください。

## ETW ログを照合する

### 時刻を合わせる

`events.csv` の時刻は UTC です。JST に直すには9時間を足し、操作時刻は手元のメモと照合します。

| フィールド | 時刻 |
| --- | --- |
| `MarkerUtc` | 結果を記録した時刻。採取キーを使った場合はキーを受け取った時刻 |
| `SnapshotUtc` | 前面のアプリの状態を採り始めた時刻 |
| `OperationUtc` | `-ObservedAt` で指定した操作時刻。指定しなければ空欄 |

### キーやクリックの受信を確かめる

Windows のイベントとタスクバーのツールチップは Windows 側の観測です。
Mozkey の受信は診断版のイベントで確認します。`mozkey_enable=0` は ETW が設定を受理したことを示します。

受信イベントが見当たらない場合は、次の項目を確認してください。

1. 正常時に対象アプリで同じ操作の受信イベントが出たか。
2. `decoder.txt` の `Decoded UTC range` と CSV で、操作時刻のイベントが残っているか。
3. `etw-start.txt` のプロバイダーごとの開始結果と、`etw-stop.txt`・`decoder.txt` の欠落件数や読み取り結果に問題がないか。

ETL は 16 MB の循環形式です。上書きが起きても欠落件数が0の場合があります。
上の項目を確認できない場合は、配送の有無を判定できません。

| 観測 | 次に確認する箇所 |
| --- | --- |
| 診断版が対象プロセスでキーを受信 | 入力コンテキスト、キー処理の結果、IME の開閉 |
| Windows のメニュー要求と Mozkey の右クリック受信がある | メニューを開く条件、所有ウィンドウ、ポップアップの結果 |
| Windows の要求はあるが Mozkey の受信が見当たらない | 対象アプリでの診断版の動作、正常時の受信、TSF のイベント配送 |
| 元の入力欄だけで失敗 | 元のアプリの TSF 入力コンテキストや変換クライアント |
| 新しいメモ帳でも失敗 | Windows セッションで共有する TSF や IME プロファイル |

### イベント名の目安

| イベント | 読み方 |
| --- | --- |
| `tip.lifecycle.activated` | 対象プロセスで診断版の入力サービスが有効になった |
| `tip.keyboard.preserved` | Mozkey の予約キー処理に到達 |
| `tip.keyboard.test_down` / `tip.keyboard.down` | キーの事前判定と処理。結果は `*_result` の `eaten` と `open` |
| `tip.button.left` / `tip.button.right` | Mozkey の IME ボタンが左 / 右クリックを受信 |
| `tip.button.popup_call` | `owner=0` は所有ウィンドウを取得できなかった場合 |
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
復帰を模擬した場合のキー、左クリック、Windows が変換した切り替えキーの3ケースは、修正前に失敗し、修正後に通りました。

[Mozkey Issue #472](https://github.com/koyasi777/mozkey/issues/472)
