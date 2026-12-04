# Mozkey #472 の検証とログ採取

## PowerShell を開く

スタートメニューから Windows PowerShell を開き、次の1行を貼り付けて `Enter` を押します。
別の場所に展開した場合は、引用符の中のパスを書き換えてください。

```powershell
Set-Location -LiteralPath 'C:\prog\mozkey-diagnostics'
```

## 隔離テストを実行する

x64 版 Windows に日本語キーボードを追加し、Mozkey をインストールします。
サインイン中のユーザーが入力方法に Mozkey を選べることを確かめ、64 ビットの Windows PowerShell で次の1行を実行してください。
管理者権限は不要です。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Invoke-Mozkey472Emulation.ps1
```

テストは付属の x64 診断用 DLL を別プロセスに読み込み、元の入力コンテキストに戻った状態を模擬します。
自動で終了するまでキーボードやマウスの操作を控えてください。

Alt＋バッククォートと IME ボタンの左クリックで入力が切り替わるかを調べます。
ツールチップは文言の取得まで、右クリックはメニュー表示 API（`TrackPopupMenu`）への到達まで確認します。
ツールチップやメニューが実際に表示されるかは、[ロック解除後の操作](#同じ入力欄で4項目を確認する)で確かめてください。

結果は `captures\emulation-*` の `summary.txt` に残ります。
測定値は `*.stdout.txt`、エラーの詳細は `*.stderr.txt` にあります。

| 画面の結果 | 意味 |
| --- | --- |
| 想定した隔離動作を確認しました | 最初から入力欄にフォーカスがある対照では、キーと左クリックの両方で切り替わった。復帰を模擬するとどちらも切り替わらず、ツールチップ文言を取得でき、メニュー表示 API に到達した |
| 測定結果が想定した隔離動作と異なりました | 測定できた。想定と異なる値を `summary.txt` で確認する |
| 判定に必要な隔離ログを採取できませんでした | 準備や測定に失敗したか、対照で切り替えられず比較できなかった。画面の案内を読み、保存先が表示されたら詳細ログも確認する |

## ロック解除後の症状を採取する

### ロック前に採取を始める

採取に必要な `interop` フォルダーは `Collect-MozkeyTrace.ps1` と同じ場所に置いてください。

Windows のイベント（ETW）を採るには、Windows PowerShell を「管理者として実行」で開きます。
[作業フォルダーに移動](#powershell-を開く)して、次の1行を実行してください。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -Minutes 20
```

管理者権限がなければ、通常の Windows PowerShell で次の1行を実行してください。
操作結果と、その時点で入力を受けていたアプリなどの状態（スナップショット）を保存します。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Record -FocusSafe -SnapshotsOnly -Minutes 20
```

画面に出た保存先を控え、採取キーの案内が出たら対象アプリに移ります。
ETW の開始に失敗しても、採取キーの案内が出れば操作結果とスナップショットは記録できます。
採取キーの登録に失敗したら、同じキーを使うアプリを閉じて記録を始め直してください。

記録は20分で自動停止します。
PC が起きていればロック中も時間に含まれます。スリープや休止の時間は含みません。
長く待つ場合は、開始コマンドの `-Minutes 20` を変更してください。

通常版の Mozkey でも Windows のイベントと操作結果を照合できます。
Mozkey がキーやクリックを受信した記録も必要なら、再発前に[診断版を導入](#診断版-mozkey-を導入する)してください。

### 同じ入力欄で4項目を確認する

1. 普段症状が出るアプリで、文字のない普通の入力欄にカーソルを置きます。
   パスワード、URL、メールアドレス、数値専用の欄は避けてください。
   Mozkey が選ばれていることを確認します。操作するのは、タスクバーで入力状態を示す `A` または `あ` のボタンです。
1. ロック前に下の4項目を試し、切り替え前後の `A` と `あ`、ツールチップとメニューの有無を紙や別の端末に控えます。
   切り替えを試す前とロック前は `A` に戻します。開いたメニューは `Esc` で閉じます。
   入力欄にカーソルを置いたまま `Ctrl`＋`Shift`＋`F8` でロック前の状態を採取します。
1. `Windows` キー＋`L` でロックし、解除時刻を控えます。
   解除後は元の入力欄にカーソルがあることを確認します。
   PowerShell に切り替えず、その欄で同じ4項目を試してください。
1. 入力欄にカーソルを置いたまま、4つとも表のとおりなら `Ctrl`＋`Shift`＋`F9` を押します。
   4項目をすべて試し、1つでも表と違えば `Ctrl`＋`Shift`＋`F10` を押します。
   試せない項目があったり、途中で別の欄に移ったりしたら、判定を保留して確認できた項目だけを控えます。

| 操作 | 症状が出たとき |
| --- | --- |
| 左 `Alt` を押しながらバッククォートを1回押す。US 配列では `1` の左のキーを `Shift` なしで押す | `A` のまま |
| IME ボタンを左クリックする | `A` のまま |
| 同じボタンにマウスポインターを置き、クリックせず数秒待つ | ツールチップが出る |
| 同じボタンを右クリックする | メニューが開かない |

解除後に Alt＋バッククォートで `あ` になったら、同じ欄でもう一度押して `A` に戻してから左クリックを試します。
`A` に戻せなければ左クリックは未確認とします。
メニューが開いたら `Esc` で閉じ、元の入力欄にカーソルがあることを確かめて結果を記録してください。

結果を保存すると、Windows の設定に応じて確認音が鳴ります。
IME の選び直し、再ロック、アプリの再起動は、解除後の結果を記録してから試してください。
比較する場合は、最初の採取後に新しいメモ帳の空欄で4項目を試し、結果を控えます。
元の欄に戻ると、フォーカスを移しただけで動作が戻ったかも確認できます。

### 採取を止める

`Ctrl`＋`Shift`＋`F11` で採取を止めます。
完了の表示を待ち、エクスプローラーで保存先の `captures\capture-*` を開いてください。

停止キーが効かなければ、観察を終えてから別の Windows PowerShell を開きます。
ETW を使った場合は管理者として開いてください。
[作業フォルダーに移動](#powershell-を開く)し、次の1行を実行します。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Stop
```

保存先をもう一度表示するには、次の1行を実行します。

```powershell
powershell.exe -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Status
```

### 結果と採取状況を確認する

操作結果は `marks-*.json` で確認します。スナップショットが採れた場合は同じファイルに入ります。

| 結果 | 確認する内容 |
| --- | --- |
| 症状を確認した | 解除直後の同じ入力欄で4つの症状がそろった。`Step` は `unlock-symptom`、`OperatorResult` は `SymptomConfirmed` |
| 症状が出なかった | 同じ入力欄で4項目を試し、1つ以上が表と違った。`Step` は `unlock-no-symptom`、`OperatorResult` は `SymptomNotObserved` |
| ログを採取できなかった | 採取が始まらなかった、解除後のマーカーがない、入力欄の状態を取得できなかったなど。目視の結果と採れなかったログをそれぞれ控える |

ロック前の `Step` は `baseline-after` です。
`SnapshotStatus` が `Unavailable` または `Pending` でも、保存済みの操作結果は読めます。
入力欄のカーソル位置は画面で確かめてください。

対象アプリの状態と照合するには、次の値を確認します。

- `GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` がともに `true`
- `ForegroundApplication` が対象アプリと一致

ETW を採取できた場合は `events.etl` が残り、変換に成功すると `events.csv` ができます。
エラーの詳細は開始が `etw-start.txt`、停止が `etw-stop.txt`、変換が `decoder.txt` です。
生の ETL は Windows プロバイダーのペイロードを含むため、端末内に保管してください。

端末に切り替えられるときは、`-Action Guided` で質問に答えながら採取できます。
操作時刻は `-Action Mark` と `-ObservedAt` で指定します。
状態だけを採る場合は `-Action Snapshot` を使います。

## 診断版 Mozkey を導入する

Mozkey 側の受信イベントも採るには、診断版のインストーラーを作って導入します。
基点は `7f8af6b852907aab93d1551530407a434c6f044c` です。[診断パッチ](Mozkey-v1.1.0-diagnostics.patch)
隔離テスト用のビルド済み DLL は `diagnostic-tip` にあります。

公式 Mozkey の v1.1.0 を別の作業ツリーに用意し、そのルートで実行してください。
`$bundle` はこの診断リポジトリのパスです。
依存ツールは公式の手順に従って準備します。[Mozkey の Windows ビルド手順](https://github.com/koyasi777/mozkey/blob/v1.1.0/docs/build_mozc_in_windows.md)

```powershell
$bundle = 'C:\prog\mozkey-diagnostics'
git apply --check "$bundle\Mozkey-v1.1.0-diagnostics.patch"
git apply "$bundle\Mozkey-v1.1.0-diagnostics.patch"
Set-Location src
python build_tools/update_deps.py
python build_tools/build_qt.py --release --confirm_license
bazelisk build package --config release_build --platforms=//:windows-x86_64
```

診断版を導入したら、ロック前に対象欄で正常な操作を試します。
採取後、キーの `tip.keyboard.preserved` または `tip.keyboard.down` を確認します。
左クリックと右クリックの受信は `tip.button.left` と `tip.button.right` に残ります。
`mozkey_enable=0` は ETW が設定を受理したことを示します。対象アプリで診断版が動いたことは、正常時の受信イベントで確認します。

## ETW ログを照合する

| 観測 | 次に確認する箇所 |
| --- | --- |
| 診断版が対象プロセスでキーを受信した | 入力コンテキストの有無、キー処理の結果、IME の開閉 |
| Windows のメニュー要求と Mozkey の右クリック受信がある | メニューを開く条件、所有ウィンドウの有無、ポップアップの結果 |
| Windows の要求はあるが Mozkey の受信が見当たらない | 対象アプリで診断版が動いているか、正常時の受信ログ、TSF のイベント配送 |
| 元の入力欄だけで失敗する | 元のアプリの TSF 入力コンテキストや変換クライアント |
| 新しいメモ帳でも失敗する | Windows セッションで共有する TSF や IME プロファイル |

Windows のイベントとタスクバーのツールチップは Windows 側の観測です。キーやクリックが Mozkey に届いたかは、診断版の受信イベントで確認します。
受信イベントが見当たらなければ、正常時に同じ操作が記録されたか、操作時刻が採取範囲内か、採取エラーや欠落がないかを確認してください。
確認できない場合は、配送の有無を判定できません。

### イベント名の目安

| イベント | 読み取れること |
| --- | --- |
| `tip.lifecycle.activated` | 記録中に対象プロセスで診断版の入力サービスが有効になった |
| `tip.keyboard.preserved` | Mozkey の予約キー処理に到達した |
| `tip.keyboard.test_down` / `tip.keyboard.down` | キーの事前判定と処理。対応する `*_result` の `eaten` と `open` に結果が出る |
| `tip.button.left` / `tip.button.right` | Mozkey の IME ボタンのコールバックに到達した |
| `tip.button.popup_call` | `owner=0` ならメニューの所有ウィンドウを取得できなかった |
| `tip.button.popup_return` | `item_selected=0` はキャンセルや表示失敗で返る |
| `tip.mode.focus` / `tip.mode.context` / `tip.mode.edit_request` / `tip.mode.edit_session` | 左クリック後に入力先の取得、編集要求、編集処理へ進んだか |
| `windows-tsf-ui` の 213～215 | Windows のメニュー要求、選択、キャンセル |

診断版が記録するキーは IME の切り替え候補に限ります。Alt 修飾が落ちてバッククォートだけが届くと、キーの行は出ません。
`open` と `A` や `あ` は IME の開閉を示します。かな入力とローマ字入力の切り替えは別に確認してください。

`tip.mode.left_click_result` の `scheduled=1` には、入力先の文書がなく処理不要と判断した場合も含まれます。
`tip.mode.focus` の `document` と、編集要求と編集処理の結果を照合してください。

診断版はセキュアモードや、TSF が返すプライベート、パスワード、PIN の入力スコープに応じてイベントを抑えます。
入力スコープはフォーカス移動後に更新されます。
診断版は、入力した文字列、ウィンドウのタイトル、選んだメニュー項目を記録しません。
Windows プロバイダーから CSV に出すのはメタデータのみです。

`events.csv` の時刻は UTC です。JST に直すには9時間を足します。
`MarkerUtc` は結果を記録した時刻です。採取キーを使った場合はキーを受け取った時刻が入ります。
`SnapshotUtc` は前面のアプリの状態を採り始めた時刻です。
`OperationUtc` には `-ObservedAt` で指定した操作時刻が入ります。指定しない場合は空欄です。
各操作そのものの時刻は手元のメモと照合してください。

`etw-start.txt` でプロバイダーごとの開始結果を確認します。
欠落件数と読み取り結果は `etw-stop.txt` と `decoder.txt` にあります。
ETL は 16 MB の循環形式です。古いイベントが上書きされても欠落件数が0の場合があります。
`Decoded UTC range` と CSV の行で、操作時刻のイベントが残っているか確かめてください。

デコーダーと診断版 Mozkey の再ビルドは [開発手順](AGENTS.md#build-test-and-development-commands) を参照してください。

## 隔離テストの実行ファイルを再ビルドする

Visual Studio の x64 開発者コマンドプロンプトまたは開発者 PowerShell で、このリポジトリのルートに移動して実行します。

```text
cl /nologo /std:c++23 /utf-8 /EHsc /MT /W4 Mozkey472Emulation.cpp interop\TsfEmulation.cpp /link ole32.lib oleaut32.lib user32.lib uuid.lib dbghelp.lib
```

## 参照

隔離テストは `focus_control.cc` と `fix/windows-tsf-context-initialization` の回帰テストが元です。
ブランチ側のテストは `src/win32/tip/tsf_context_initialization_smoke.cc` です。
ブランチの回帰テストでは、復帰を模擬した場合のキー、左クリック、Windows が変換した切り替えキーの3ケースが修正前に失敗し、修正後に通ることを確認しました。

[Mozkey Issue #472](https://github.com/koyasi777/mozkey/issues/472)
