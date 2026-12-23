# Mozkey のロック解除後の入力を調べる

IME の不調は、まず同じ入力欄でロックの有無を比べます。
[診断用 EXE を準備](README.md#exe-1本で診断する-windows-x64) し、引数なしで起動します。

| 目的 | 手順 |
| --- | --- |
| 画面の案内で再現する | [診断画面で比較する](#診断画面で比較する) |
| 症状がいつ出るか分からない | [常駐で記録する](README.md#症状が出るまで待つ) |
| コマンドを使って記録条件を指定する | [CLI を使う](#cli-を使う) |
| 保存した ZIP を調べる | [ログの読み方](#ログの読み方) |
| [Mozkey #545](https://github.com/koyasi777/mozkey/pull/545) の効果を比べる | [診断版の導入と復元](#診断版-mozkey-を導入する) |
| ソースから検証する | [開発用の一式を準備する](#開発用の一式を準備する) |

## 診断画面で比較する

1. 「今すぐ試す」で症状、キーボード、Windows の配列設定、入力先を選びます。
   キーボードと配列設定は申告値です。配列が分からなくても、実際に試した方法を後で選べます。
2. 「診断を開始」を押し、Windows の権限確認に応じます。必要な昇格は ETW の制御だけで、
   診断画面は通常権限のままです。権限確認は診断 1 回につき原則 1 回です。
3. 診断画面の空欄、またはメモ帳や Zed の空欄で Mozkey を選びます。
   ロックなしの試行を行い、観測が終わったら結果を選びます。
4. 同じ欄と開始状態に戻り、案内が出たら入力欄にフォーカスを置いたまま Win+L を押します。
   **解除後は次の案内までキーやマウスに触れないでください。**
   解除直後の状態を取得してから、ロックなしのときと同じ操作を行います。

| 症状 | 操作 |
| --- | --- |
| 切り替わらない | IME を「A」に戻す。US は左 Alt と「1」の左のキーを Shift なしで、JIS は半角/全角を 1 回押して離す |
| 「×」が出る | キーやマウスを操作せず 10 秒間見る |
| IME ボタンが反応しない | 左クリック、数秒のホバー、右クリックを別々の試行で行う。開いたメニューは Esc で閉じる |

症状を複数選ぶと、操作ごとに試行を分けます。IME ボタンにポインターを移す試行も、
ロックの前後で同じ入力欄を使います。元の欄に戻るよう案内されたら 10 秒以内に戻ってください。
案内後に戻った試行は、案内前に復帰した場合と分けて比較します。

通常診断は Mozkey、Windows TSF、Windows TSF UI の 3 系統すべての ETW を有効にして開始します。
権限確認を取り消した場合や他の記録と競合した場合は、画面の理由を確認してください。
停止失敗、欠落件数が不明、イベントやバッファの欠落がある場合は、完全な記録として扱いません。
有効な系統で 0 件だった場合は、イベント件数と利用者が選んだ結果を別々に確認できます。
通常版 Mozkey で実行でき、診断版を導入している場合は対応する応答も調べます。

## CLI を使う

EXE のフォルダーで PowerShell を開きます。CLI で使える引数は `--help` で確認できます。
常駐を直接起動するには `.\MozkeyDiagnostics.exe --tray` を実行します。
必要なときだけ Windows の権限確認が表示されます。

「今すぐ試す」、CLI の手動診断、ZIP の暗号化には PowerShell 7.5 以降 (x64) が必要です。
EXE は `%ProgramFiles%\PowerShell\7\pwsh.exe` を優先し、なければ登録済みの x64 MSIX 版を探します。
診断画面の表示と常駐は PowerShell なしで使えます。

CLI の通常記録も ETW が必須です。`-RequireEtw` は既存コマンドとの互換用に受け付けます。
`-SnapshotsOnly` と単発の `-Action Snapshot` は、入力先の状態だけを調べたいときに使います。

`sudo` で始まるコマンドは [Sudo for Windows] を有効にして実行します (Windows 11 24H2 以降)。
対話入力には既定の「新しいウィンドウ」を使ってください。
`sudo` が使えない場合は、管理者として PowerShell を開き、先頭の `sudo` を外します。

[Sudo for Windows]: https://learn.microsoft.com/ja-jp/windows/advanced-settings/sudo/

## ロック解除の前後を記録する

メモ帳の空の文書で Mozkey を選びます。
パスワード欄や PIN 欄では試さないでください。

1 回目はロックなしで試します。

```powershell
sudo .\MozkeyDiagnostics.exe -Symptom A -TargetProcess notepad -NoLock
```

2 回目はロックありで試します。

```powershell
sudo .\MozkeyDiagnostics.exe -Symptom A -TargetProcess notepad
```

「×」を調べる場合は `-Symptom A` を `-Symptom X` に変えます。
[診断版 Mozkey](#診断版-mozkey-を導入する) の内部状態も調べる場合だけ、`-TipSnapshot` を付けます。

1. 実行後 5 秒以内にメモ帳の同じ空欄に戻ります。症状 A では IME を「A」にします。
2. ロックありの回は「比較対象」がメモ帳であることを確認し、案内が出たら Win+L でロックして解除します。
   **解除後は次の案内までキーやマウスに触れないでください。** 先に操作すると入力先の状態が変わることがあります。
3. 案内が出たら下の操作を行い、10 秒間の IME 表示を控えます。画面の表示は自動では記録されません。

| 症状 | 操作 |
| --- | --- |
| A | US は左 Alt と「1」の左のキーを Shift なしで、JIS は半角/全角キーを 1 回押して離す |
| X | キーやマウスを操作せず「×」が出るかを見る |

US と JIS は別々に記録し、実際に試したキーを控えます。
Windows の配列設定は

- `-HardwareLayout US`
- `-HardwareLayout JIS`

外付け・内蔵の区別は

- `-Keyboard External`
- `-Keyboard Internal`

で指定します。いずれも**申告値**です。

## 症状が出るまで待つ

表からコマンドを 1 つ選んで実行します。入力欄を離れずに Ctrl+Shift と表のキーを同時に押します。

| コマンド | 記録 | 終了 |
| --- | --- | --- |
| `.\MozkeyDiagnostics.exe -Action Watch -SnapshotsOnly` | 症状が出た瞬間の状態 | F9 で保存して終了。中止は F11 |
| `sudo .\MozkeyDiagnostics.exe -Action Watch` | 発生前の Windows イベント (ETW) も記録 | F9 で保存して終了。中止は F11 |
| `.\MozkeyDiagnostics.exe -Action WatchImeX -SnapshotsOnly` | 「×」なしは F8、ありは F9。何度でも記録可能 | F11 で保存 |

`-Minutes 20` で待機を 20 分に制限できます。ロック中も時間に含み、スリープ・休止中は除きます。
診断画面で「症状が出るまで待つ」を選んだ場合や `--tray` のキー割り当ては、
[常駐時の操作](README.md#症状が出るまで待つ)を参照してください。

- その場で 1 回だけ保存するには `-Action Snapshot` を使います。ZIP の中身は `snapshot-*.json` 1 件です。
- 質問に答えながら ETW も記録するには `sudo .\MozkeyDiagnostics.exe -Action Guided` を実行します。
- 手動で時刻を残す場合は記録中に `-Action Mark` と `-ObservedAt` を使います。

## キーとクリックを記録する

操作する前の状態も必要なら、先に [ロック解除の前後を記録](#ロック解除の前後を記録する) してください。

### 4 項目をまとめて比較する

```powershell
sudo .\MozkeyDiagnostics.exe -Action Record -FocusSafe -RequireEtw -Minutes 20
```

1. ロック前に下の 4 項目を試し、結果を控えます。各切り替えの前は「A」に戻し、メニューは Esc で閉じます。
2. 同じ空欄で「A」に戻して Ctrl+Shift+F8 を押し、Win+L でロックします。
3. 解除後は PowerShell に切り替えず、同じ欄で 4 項目を再確認します。

| 操作 | [#472](https://github.com/koyasi777/mozkey/issues/472) で調べる症状 |
| --- | --- |
| 左 Alt + バッククォート | 「A」のまま |
| IME ボタンを左クリック | 「A」のまま |
| ボタン上で数秒待つ | ツールチップが出る |
| 右クリック | メニューが開かない |

4 項目とも一致したら Ctrl+Shift+F9、すべて試して違いがあれば Ctrl+Shift+F10 を押します。
試せない項目があればどちらも押さず、確認した結果だけを控えてください。最後に Ctrl+Shift+F11 で保存します。

### 診断版でキーとクリックの受信を追う

```powershell
sudo .\MozkeyDiagnostics.exe -Action Record -FocusSafe -RequireEtw -TipSnapshot -Minutes 20
```

このモードでは **キー操作の結果を記録してから** クリックを試します。

1. 左 Alt + バッククォートで切り替わることを確認し、「A」に戻して Ctrl+Shift+F8 を押します。
2. 「診断 DLL が応答しました」と出たらロックし、解除後に同じキー操作を 1 回試します。
3. 「A」のままなら Ctrl+Shift+F9、切り替わったら Ctrl+Shift+F10 を押します。
4. IME ボタンを左、右の順に 1 回ずつクリックし、Ctrl+Shift+F11 で保存します。

## 記録を止める

診断画面では「中止」、常駐では Ctrl+Shift+F11 を使います。
診断画面で ZIP の保存に失敗した場合は、画面の案内から停止済みの記録を再保存できます。

CLI で停止キーが効かない場合は、同じ EXE のフォルダーで別の PowerShell を開きます。

- ETW を記録中なら `sudo .\MozkeyDiagnostics.exe -Action Stop`
- `-SnapshotsOnly` で開始した場合は `.\MozkeyDiagnostics.exe -Action Stop`

保存結果は記録を開始した画面で確認します。
画面が閉じた場合は `.\MozkeyDiagnostics.exe -Action Status` で保存先を確認してください。
CLI で ZIP の保存に失敗した場合は、次の記録を始める前に `-Action Stop` で再保存してください。
既存の ZIP、`-KeepFiles`、単発の `Snapshot` は再保存の対象外です。

## ZIP を暗号化する

診断画面では「診断 ZIP を暗号化する」を選びます。CLI で保存と同時に暗号化するには、
記録開始コマンドに `-Encrypt` を付けます。`-KeepFiles` とは併用できません。
保存済みの `diagnostics.zip` は `-ProtectZip` で暗号化できます。

```powershell
.\MozkeyDiagnostics.exe -ProtectZip .\diagnostics.zip
```

保存先の `diagnostics.zip` を指定し、12 文字以上のパスワードを 2 回入力します。
`-ProtectZip` は元の ZIP を残します。共有するなら、同じフォルダーに作った
`diagnostics.encrypted.zip` を選んでください。展開には AES 対応の ZIP ソフトが必要です。
ファイル名は暗号化されず、作業用のログは端末に平文で残る場合があります。

## 端末内で即時診断の結果を調べる

PowerShell 7.5 以降 (x64) で、[今すぐ試す] の暗号化していない ZIP を指定します。管理者権限は不要です。

```powershell
.\MozkeyDiagnostics.exe -AnalyzeZip .\diagnostics.zip
```

ZIP は展開せず、結果を JSON で表示します。ファイルの送信や新しい記録は行いません。
常駐 ZIP には従来の `-Action Compare` を使います。

1. `quality` が `Paired` の試行だけ、診断版の応答と内部状態を比較できます。
   `IncompleteTrace` は記録不完全、`Unconfirmed` は応答や版の照合ができなかった状態です。
2. `recovery` は従来版で 0、#545 適用版で 1 です。`before` と `after` は操作前後の内部コンテキストの有無を表し、未確認は `null` です。
3. `evidence` の `row` は `trial-<id>/timeline.csv` のヘッダーを 1 とした行番号です。
   `UnmanagedTest` は事前判定時、`UnmanagedKey` は押下処理時に内部コンテキストがなかったことを表します。
   `NotConsumed` はキーを消費しなかった記録です。画面表示は本人の回答 `answer` で確認します。

通知の順序だけでは因果関係を確定できません。`manualReturn` が true の試行は手動復帰を案内したため、自動復帰と分けて扱います。

### #545 の適用前後を比較する

従来版と [#545](https://github.com/koyasi777/mozkey/pull/545) 適用版で、同じアプリ、配列、キーボードを使って記録します。
各版でロックなしとありの両方が必要です。外部アプリの名前は ZIP に残らないため、同じアプリかは手元で確認してください。

```powershell
.\MozkeyDiagnostics.exe -AnalyzeZip .\stock\diagnostics.zip -RecoveryZip .\patched\diagnostics.zip
```

キー切り替えと左クリックを別々に比較します。版はファイル名から推定せず、操作前後の診断 DLL の応答で確認します。

| `comparisons` の結果 | 読み方 |
| --- | --- |
| `RecoveryObserved` | 両版で未登録の入力先を確認し、適用版で復旧処理、内部状態の変化、利用者の回答の改善を観測 |
| `AnswerChanged` | 回答に違いあり。復旧処理との関係は未確認 |
| `SameAnswer` | 回答は同じ。内部状態は `stock` と `patched` で別途確認 |
| `Inconclusive` | 版、試行の組、条件、ロックなしの成功などを確認できず比較を保留 |

「×」や右クリックの原因は、この比較では判定しません。

### Codex CLI でソースと照合する

開発者向けの任意の手順です。PowerShell 7.5 以降と Git を使います。
このリポジトリのルートで実行し、`..\mozkey` には v1.4.0 を取得済みの Mozkey リポジトリを指定します。

```powershell
$case = .\New-AnalysisWorkspace.ps1 -MozkeyRoot ..\mozkey -AnalyzeZip .\stock\diagnostics.zip -RecoveryZip .\patched\diagnostics.zip
Get-Content -LiteralPath "$case/analysis.json"
```

1 件だけの解析では `-RecoveryZip` を省きます。ここまでの処理はローカルで完結します。
一時フォルダーには解析結果、手順、固定版に各パッチを適用した関連ソースが入ります。ZIP や生ログはコピーしません。

**外部のモデルに解析結果と参照コードを送ってよい場合だけ**、内容を確認してから次を実行します。
[Codex CLI のオプション](https://developers.openai.com/codex/cli/reference/) が手元の版で使えるかは `codex exec --help` で確認できます。

```powershell
codex exec -C $case --sandbox read-only --ephemeral --skip-git-repo-check "INSTRUCTIONS.md に従って解析してください"
```

読み取り専用の指定はファイルの送信を防ぎません。解析後は `$case` が指す一時フォルダーを確認して削除してください。

## ログの読み方

`diagnostics.zip` を別のフォルダーに展開します。[暗号化した ZIP](#zip-を暗号化する)には
AES 対応のソフトが必要です。

診断画面の「今すぐ試す」で保存した ZIP は、`capture.json` に申告値、症状、試行 ID、
ロックの有無、利用者の回答、観測の状況を収めています。同じ `pairId` の試行を比較し、
試行 ID に対応する `trial-<ID>` 内の `win32.csv`、`events.csv`、`timeline.csv` を確認します。
`events` の各系統の値が `0` なら、対象に絞り込んだ記録でそのイベントを観測していません。
`events` が `null` の場合は `eventsUnavailableReason` を確認します。`NotAttempted` は未実施です。
`traceComplete` が `false` の場合は、通常どおり終了した記録として扱えません。

常駐の ZIP は `report.json` と `timeline.csv` で構成します。合図とイベントの関連を
比較するには、常駐で記録した異常時と復旧時の ZIP を指定します。

```powershell
.\MozkeyDiagnostics.exe -Action Compare -FailureZip .\stuck\diagnostics.zip -RecoveryZip .\recovered\diagnostics.zip
```

CLI の各試行では、次のファイルから調べます。

| 見たいこと | 最初に開くファイル |
| --- | --- |
| ロック解除後の変化 | `timeline.csv` で `baseline` → `unlock` → `before` → `after` の順に `focus`、`menu`、`layout` を比較 |
| キーの押下と解放 | `win32.csv` の `toggle.down` と `toggle.up` |
| 手動で合図した時点の状態 | `marks-*.json` の `Step`、`OperatorResult`、`SnapshotStatus` |
| Mozkey が受け取った通知 | `events.csv` の `jst` と、合図の `MarkerJst`、状態取得開始の `SnapshotJst` を照合 |

**共有するのは内容を確認した ZIP だけです。** `captures\private\<記録ID>\events.etl` と
`-KeepFiles` で残したファイルは端末内に保管してください。`-KeepFiles` を付けると ZIP は作られず、生ログも記録先に残ります。

共有 ZIP からはアプリ名、入力サービス一覧、電源履歴を除きます。対象のプロセス ID (PID)・スレッド ID (TID)、時刻、指定したステップ名は残ります。
ETW の行は比較開始時か合図の時点で安定していた入力先の PID・TID に絞ります。
診断画面の ZIP は該当試行の観測時間でも絞ります。
対象を特定できない試行の `events.csv` は省略されます。CLI の場合はヘッダーだけです。
診断版はセキュアモードやパスワード・PIN などの入力スコープに応じてイベントを抑えます。

### 入力先に戻れないとき

解除後 5 秒以内に元の入力先に戻らないと `target.retry` が残ります。
案内が出た場合だけ、10 秒以内に同じ空欄をクリックしてください。
クリックで状態が変わることがあるため、クリックした回は分けて比較します。

`target.unavailable` で中止したら `details` の `reason` を確認します。

| 値 | 確認できなかったこと |
| --- | --- |
| `ForegroundUnstable` | 前面ウィンドウがない、または取得中に変わった |
| `GuiQueryFailed` | Windows がフォーカス情報を返さなかった。エラーは `guiError` |
| `FocusMissing` | フォーカス先のウィンドウまたはスレッドを取得できなかった |
| `FocusProcessMismatch` | 前面とフォーカス先のプロセスが異なる |
| `ProcessChanged` / `FocusThreadChanged` | 元の PID またはフォーカス先の TID と一致しない |
| `WindowChanged` / `FocusWindowChanged` | 前面またはフォーカス先のウィンドウが変わった |

`layout` は入力先の照合に使いません。`-KeepFiles` の `scope=context` は別の入力先の参考情報です。

### キーを押しても「A」のままのとき

症状 A では Windows の Raw Input で最初の 1 操作 (最大 2 キー) を記録します。別のキーを先に押したらやり直します。
入力文字を保存しなくてもキーコードから操作を推測できるため、空欄で指定の操作だけを試してください。

| US 配列の例 | 仮想キーコード `vk` | スキャンコード `scan` |
| --- | --- | --- |
| 左 Alt | `0x12` または `0xA4` | `0x38` |
| バッククォート | `0xC0` | `0x29` |

手動診断では `vk=0x19 scan=0x1A` など表と異なる値もそのまま残します。
[flags](https://learn.microsoft.com/windows/win32/api/winuser/ns-winuser-rawkeyboard)

| number | value |
| --- | --- |
| `0x01` | 解放 |
| `0x02` | E0 |
| `0x04` | E1 |

です。

診断版で `-Symptom A -TipSnapshot` を使った場合は、
`after` から `tip.reply` までの `tip.keyboard.observation` を確認します。

各値は問い合わせの間に一度でも観測すると `1` になります。

| 項目 | 観測したこと |
| --- | --- |
| `tested` | キーの事前判定 |
| `down` | 押下処理。事前判定を通らない場合もある |
| `preserved` | Windows のテキストサービス (TSF) からの予約キー通知 |
| `toggle` | 切り替え候補。実際の開閉は `eaten`、`open` と画面で確認 |

通常の押下では修飾キーを除き、解放は集計しません。集計と Raw Input の各行は 1 対 1 で対応しません。
全項目が `0` なら対象の通知を観測していません。「判定不能」なら、問い合わせ失敗、15 秒の期限超過、ETW の欠落や重複を確認します。

### 「×」が出るとき

`change` と `after` の `menu`、`owner` を見ます。`WatchImeX` では `marks-*.json` の
`GuiMenuActive`、`GuiMenuOwnerPresent` に対応します。`null` は状態を取得できなかった場合です。

F8 の記録は `ime-x-absent`、F9 は `ime-x-present` です。
`SnapshotStatus` が `Pending` や `Unavailable` でも目視結果は残ります。押さなかった側の結果は分かりません。

### ETW ログを照合する

各記録で対象の PID・TID を確認し、正常時と症状発生時を比べます。`tip.reply` の `Acknowledged` は問い合わせへの応答です。
操作前後に `tip.focus.snapshot` が 1 件ずつあるか確認します。`hr` または `top_hr` が負なら取得失敗です。

| イベント | 確認する値 |
| --- | --- |
| `tip.focus.thread_return` | 復帰時に文書を取得できたか (`hr`、`document`) |
| `tip.focus.snapshot` | 文書 `document`、TSF の入力先 `context`、Mozkey 内部の入力先 `managed` の有無 |
| `tip.keyboard.preserved` / `tip.keyboard.test_down` / `tip.keyboard.down` | 予約キー、事前判定、押下処理のどこまで届いたか |
| `tip.mode.open_change` | IME の開閉状態 `open` |
| `tip.button.left` / `tip.button.right` | 左右のクリックが Mozkey に届いたか |
| `tip.button.popup_call` / `tip.button.popup_return` | `owner=0` ならメニュー呼び出しを見送った。`item_selected=0` にはキャンセルも含む |

`context=1` のまま `managed` が 0 から 1 に変われば、途中で Mozkey が内部の入力先を作り直した可能性があります。
`hr=0` や `scheduled=1` だけでは切り替えの成功を判定できません。

通知が見つからない場合は、次の順に確認します。

1. 正常時に同じ操作でイベントが残るか。`service=MozcCompatible` だけでは DLL のバージョンは分かりません。
2. `events.csv` に操作時刻の行が残っているか。16 MB の循環ログは欠落件数が 0 でも古い行を上書きします。
3. CLI では `etw-start.txt`、`etw-stop.txt`、`decoder.txt` に開始・停止・変換エラーや欠落がないか。
   `mozkey_enable=0` は ETW が設定を受理したことだけを示します。

## 診断版 Mozkey を導入する

内部状態の問い合わせには [Mozkey v1.4.0](https://github.com/koyasi777/mozkey/releases/tag/v1.4.0)
 に[診断パッチ](Mozkey-v1.4.0-diagnostics.patch) を適用した非公式の Windows x64 版を使います。

### 導入前の準備

1. 検証環境を復元できるようにし、別の入力方法でサインインできることを確かめます。
2. Mozkey のバージョン、既定の IME、キーマップを控え、設定とユーザー辞書を端末内にバックアップします。
3. [元のインストーラー](https://github.com/koyasi777/mozkey/releases) を確保します。独自ビルドは元の配布元から入手します。
   **元に戻せるまで診断版を入れないでください。**

### CI で診断版 MSI を取得する

[Diagnostic MSI](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/diagnostic-msi.yml)
 の成功した実行から、試す版を選びます。

| 版 | 成果物 | 実行後の表示 |
| --- | --- | --- |
| 従来版 | `Mozkey-diagnostic-v1.4.0-x64` | `recovery=0` |
| [#545 適用版](https://github.com/koyasi777/mozkey/pull/545/commits/5d32c3b30ebe6b7a03ce4954f639b3cba1d7357a) | `Mozkey-diagnostic-v1.4.0-545-x64` | `recovery=1` |

1. 成果物を個別に展開し、各フォルダーで `Get-FileHash .\*.msi` の結果を `SHA256SUMS` と照合します。
2. 一致したら MSI 名、ハッシュ、導入日時を控え、1 つだけインストールします。対象アプリを起動し直します。
3. [ロックなし・ありの比較](#ロック解除の前後を記録する) に `-TipSnapshot` を付けます。
   終了時の表示が表と違う場合や「診断版は未確認」と出た場合は、版の比較から外します。
   結果を確認する前に画面が閉じる場合は、管理者として PowerShell を開き、`sudo` を外してやり直します。
4. [導入前の状態に戻して](#診断後に通常版へ戻す)、もう一方も同じ配列・アプリ・操作で試します。

版の判定には操作前後の `tip.diagnostic.build` を使います。
Actions の手動実行では Qt OSS ライセンスを確認し、
`focus_recovery` を従来版ではオフ、#545 適用版ではオンにします。
CI は MSI 内の診断 DLL の存在を確認します。インストール、実入力、通常版への復元は実機未検証です。

### 診断後に通常版へ戻す

EXE で記録しただけなら再インストールは不要です。診断版 MSI を入れたときだけ次を行います。

1. 記録を止め、作業を保存して別の IME に切り替え、対象アプリを閉じます。
2. 「設定」→「アプリ」→「インストールされているアプリ」で導入記録と照合し、診断版だけを削除します。
   製品名だけで判断できなければ削除を中止します。
3. Windows を再起動し、元の Mozkey を入れ直します。導入前に Mozkey がなければ再導入は不要です。
4. メモ帳で英数・日本語の切り替えと変換を確認します。必要に応じて設定と辞書を戻します。

復元に失敗したら別の IME を使い、エラーを控えます。DLL は直接上書きしないでください。

## 開発用の一式を準備する

[Native helpers](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml)
 の`mozkey-diagnostics-<コミットSHA>` を新しいフォルダーに展開します。
`native-build.json` で照合するため、ソースも残してください。

ソースからビルドする場合は **Visual Studio の x64 開発者 PowerShell 7 以降**を開き、リポジトリのルートから
`.\Build-NativeHelpers.ps1` を実行します。

### 隔離テストを実行する

Windows x64 で日本語キーボードと Mozkey を選べる状態にし、通常権限の 64 ビット版 PowerShell で実行します。
終了までキーボードとマウスを操作しないでください。

```powershell
pwsh -NoProfile -File .\Invoke-Mozkey472Emulation.ps1
```

付属の `diagnostic-tip` は v1.1.0 系の隔離テスト専用です。結果は `captures\emulation-*\summary.txt`、
測定値は `*.stdout.txt`、エラーは `*.stderr.txt` に残ります。
メニュー API への到達は確認できますが、実際の表示は [手動で確認](#キーとクリックを記録する) してください。

### 診断 DLL または MSI をビルドする

- Windows x64
- PowerShell 7
- Git
- Python 3.12 以降
- Bazelisk
- Visual Studio の x64 C++ ツール
- ATL
- Windows SDK

が必要です。

MSI を作る場合は [上流のビルド手順](https://github.com/koyasi777/mozkey/blob/v1.4.0/docs/build_mozc_in_windows.md)
 も確認してください。

チェックアウト先には空白や日本語を含まない短いパスを使います。
このリポジトリのルートで、目的に合わせて 2 行目に引数を付けて実行します。

| 目的 | 2 行目に追加する引数 |
| --- | --- |
| DLL のビルドと回帰テスト | なし |
| 従来版 MSI | `-Installer` |
| #545 適用版 MSI | `-Installer -FocusRecovery` |

```powershell
git clone --branch v1.4.0 --depth 1 https://github.com/koyasi777/mozkey.git ../mozkey-1.4.0-check
.\Build-DiagnosticTip.ps1 -MozkeyRoot ../mozkey-1.4.0-check
```

[ビルドスクリプト](Build-DiagnosticTip.ps1) が診断パッチを適用するため、再実行には新しいチェックアウトを使います。
MSI の場合は Qt のライセンスを確認してください。
出力先はチェックアウト先の `src\bazel-bin\win32\installer\Mozc64.msi` です。自動ではインストールしません。

診断版の導入後に応答を検証するには、次を実行します。
案内から 10 秒以内にメモ帳の空欄へ戻り、操作せずに待ちます。

```powershell
sudo pwsh -NoProfile -File .\tests\Test-CollectMozkeyTrace.ps1 -NativeTip
```
