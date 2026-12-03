# Mozkey issue #472 の再発時診断

同じ入力欄で正常時と再発時を比較し、Alt＋バッククォート、IME アイコンの左クリック、右クリックのうち、どの操作が応答しないかを確認します。

## 準備

- 入力欄を二つ用意します。普段症状が出るアプリでは空のプレーンテキスト欄を使い、対照にはメモ帳を使います。
  - **パスワード、URL、メールアドレス、数値専用の欄は対象から外します。**これらの欄ではアプリや Windows が IME を無効にすることがあります。
- タスクバーで Mozkey が選択されていることを確認します。各操作では、入力欄にキャレットがあり、押す直前の表示が「A」か「あ」かを確認します。
- Windows 側の ETW 採取には管理者権限が必要です。Mozkey がキーやクリックを受け取った記録を採るには、再発する前に診断用の Mozkey をビルドして使用します。
  通常版のままでも、Windows のフォーカス遷移、プロファイル、右クリックメニューの要求、手元で確認した操作結果は比較できます。

## Mozkey 側の受信を記録する準備

Mozkey 1.1.0 の診断パッチは [Mozkey-v1.1.0-diagnostics.patch](Mozkey-v1.1.0-diagnostics.patch) です。
基点は `7f8af6b852907aab93d1551530407a434c6f044c` です。ビルド済み DLL は `diagnostic-tip` にあります。

**DLL 単体はインストーラーではありません。**

**普段使う環境の入れ替えは採取スクリプトから行いません。**

診断版をインストーラーにする場合は、公式 Mozkey の v1.1.0 を新しい作業ツリーに用意して、以下を実行します。

`$bundle` にはこのフォルダーを指定してください。
依存ツールとパッケージ: [Mozkey の Windows ビルド手順](https://github.com/koyasi777/mozkey/blob/v1.1.0/docs/build_mozc_in_windows.md)

```powershell
git apply --check "$bundle\Mozkey-v1.1.0-diagnostics.patch"
git apply "$bundle\Mozkey-v1.1.0-diagnostics.patch"
Set-Location src
python build_tools/update_deps.py
python build_tools/build_qt.py --release --confirm_license
bazelisk build package --config release_build --platforms=//:windows-x86_64
```

テスト環境に診断版を導入したら、ロック前に

- `tip.keyboard.preserved` または `tip.keyboard.down`
- `tip.button.left`、`tip.button.right`

が採れることを確認します。
`mozkey_enable=0` は ETW が設定を受理したことを示します。対象アプリで診断版が動いているかは、同じ入力欄で正常に操作したときの Mozkey イベントで確認します。

## ログの採取

管理者の PowerShell で、次の1コマンドを実行します。採取と操作結果の記録、停止まで同じ端末で進めます。

```powershell
powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Guided -Minutes 120
```

1. 対象の入力欄で、**左 Alt＋バッククォート、左クリック、右クリック** の順に試します。ロック解除後も、症状が出た欄で三つとも試してから端末へ戻ります。
2. 端末で `B`（正常時）、`S`（解除後の同じ欄）、`N`（新しいメモ帳）のどれかを押し、各質問に `Y`（成功）、`N`（失敗）、`U`（未実施）で答えます。最後の回答後、案内された秒数のうちに同じ欄へ戻ると、その時点の状態が記録されます。
3. 比較が終わったら `Q` で停止し、表示された採取フォルダーを開きます。制限時間でも自動停止します。ETW の権限がない場合は `-SnapshotsOnly` で入力欄の状態と操作結果を記録できます。

Alt・左右クリックのマーカーに操作結果が入り、段階ごとの `*-after` マーカーに、結果記録後に入力欄へ戻った時点の状態が入ります。`MarkerUtc` は端末に結果を入力した時刻です。個々の操作時刻も入れたい場合は、下記の `Mark -ObservedAt` を使います。

### 個別コマンドで採取する場合

1. このフォルダーで PowerShell を二つ開きます。ETW を採取する方は管理者として開きます。
2. 一つ目で記録を開始し、正常時の確認から始めます。稼働時間を基準に 20 分で自動終了します。スリープと休止は計測時間から除きます。ロックのまま PC が起きている時間は計測に含まれるため、必要に応じて `-Minutes` を調整します。

   ```powershell
   powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Record -Minutes 20
   ```

   プロバイダーの一部で開始に失敗した場合は警告が出ます。採取できるイベントは残るので、`etw-start.txt` で失敗したプロバイダーを確認してください。ETW を開始できない場合は `-SnapshotsOnly` で操作結果とフォアグラウンド状態を採取できます。

3. 二つ目で操作結果を記録します。操作時刻を控えていた場合は、UTC オフセットを含めて `-ObservedAt` に渡します。実行後 5 秒以内に対象の入力欄へ戻ると、戻った後のフォアグラウンド状態も記録できます。

   ```powershell
   powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Mark -Step stuck-alt -Result Fails -ObservedAt '2026-12-02T13:44:30+09:00' -DelaySeconds 5
   ```

   `-Step` は操作ごとに変えます。例は `baseline-alt`、`stuck-left`、`stuck-right`、`notepad-alt` です。`-Result` は `Works`、`Fails`、`MenuOpens`、`NoMenu`、`Observed` から選びます。再発時は、先に入力欄で三つの操作を試してから PowerShell に移ります。

4. 正常時の操作を記録したら、二つ目で停止して採取フォルダーを控えます。再発待ちを始める直前に、もう一度 `Record` で記録を開始します。再発時の比較を終えたら停止します。`Status` で現在の採取フォルダーを確認できます。

   ```powershell
   powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Stop
   powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Status
   ```

記録を開始していなかった場合でも、その場の状態を一度だけ採取できます。実行後 5 秒以内に対象の入力欄へ戻ってください。

```powershell
powershell.exe -NoProfile -File .\Collect-MozkeyTrace.ps1 -Action Snapshot -DelaySeconds 5
```

結果は `captures` 以下に保存されます。`marks-*.json` は操作結果を先に保存し、スナップショットが取れたら追記します。`SnapshotStatus` が `Unavailable` または `Pending` の場合も、保存済みの操作結果は読めます。`GuiFocusQuerySucceeded` と `ForegroundStableDuringRead` の両方を確認してから、フォアグラウンド情報を照合します。

ETL の変換に成功すると `events.csv` が作られます。停止に失敗した場合は適切な権限で `Stop` を再実行します。変換に失敗した場合は、`decoder.txt` を確認し、保存された `events.etl` をデコーダーで再処理できます。

ロック、解除、各操作の時刻は別端末や紙に控えます。`PowerEvents` はスリープや復帰の記録です。

## 確認手順

1. **正常時の基準を取る。** 普段使うアプリの空欄にキャレットを置きます。次の三つの操作を一つずつ試し、それぞれ時刻、操作前後の「A」または「あ」の表示、結果を記録します。右クリックメニューが開いたら `Esc` で閉じます。必要なら正常時に限り、次の試行の前に「A」に戻します。
   - US 配列の左 `Alt` を押しながら、`1` の左にあるバッククォートのキーを `Shift` なしで一度押します。
   - タスクバーの IME アイコンを左クリックします。
   - 同じアイコンを右クリックします。ツールチップが出るかと、メニューが開くかは別々に記録します。
2. **同じ入力欄で再発直後を取る。** `Win`＋`L` でロックしてから解除し、元の入力欄にキャレットを置きます。普段と同じ待ち時間で再発を確認できる場合は、その時間も記録します。再発したら、再ロック、IME の選び直し、アプリの再起動に先立ち、手順1の三つの操作と結果を同じ順で記録します。
3. **新しいメモ帳で比較する。** 初回の症状を記録し終えたら、メモ帳を新しく開いて空の文書で手順1の三つを試します。最後に元の入力欄でもう一度確認し、フォーカスを移しただけで復旧したかを記録します。メモ帳が既存プロセスを再利用することがあるため、別プロセスでの比較かどうかはログの ForegroundProcessId で確認できます。
4. **必要な場合は復旧操作を試す。** 上の比較を終えた後、`Win`＋`Space` で別の入力方法を選び、同じショートカットで Mozkey に戻して、元の入力欄で再確認します。再ロックで復旧を試す場合も、操作した時刻と復旧したかを記録します。

記録する項目はロック前後の時刻、利用アプリ、各操作、操作前後の「A」または「あ」とメニューの表示、メモ帳での結果です。例を示します。

| 時刻 | 場所 | 操作 | 結果 |
| --- | --- | --- | --- |
| 13:44:30 | ロック解除後の元の入力欄 | 左 Alt＋バッククォート | A のまま |
| 13:44:35 | 同じ入力欄 | IME を左クリック | A のまま |
| 13:44:40 | 同じ入力欄 | IME を右クリック | ホバー時の案内のみ、メニューは開かない |

## ログの読み方

| 観測 | 次に確認する箇所 |
| --- | --- |
| 診断版で対象プロセスのキー受信が記録される | 入力コンテキストの有無、キー処理結果、IME の開閉状態 |
| Windows の右クリックメニュー要求と Mozkey のクリック受信が記録される | メニューを開く条件、所有ウィンドウの有無、ポップアップ処理結果 |
| Windows の要求があるが Mozkey の受信を確認できない | 対象プロセスで診断版が動いているか、正常時に同じ受信ログが出るか、TSF のイベント配送 |
| 元の入力欄だけで失敗する | 元のアプリに残った TSF 入力コンテキストや変換クライアントの状態 |
| 新しく開いたメモ帳でも失敗する | Windows セッションで共有される TSF や IME プロファイルの状態 |

Windows のイベントとタスクバーのツールチップは Windows 側の観測です。キーやクリックが Mozkey に届いたことは、診断版の受信記録で確認します。受信記録が見つからない場合は、正常時に同じ操作の受信が記録されたか、採取できた時間帯に含まれているか、採取エラーやイベントの欠落がないかを確認します。ここを確認できない場合は、配送の有無は判定できません。

### イベント名の目安

| イベント | 読み取れること |
| --- | --- |
| `tip.lifecycle.activated` | 記録中に診断版の入力サービスが当該プロセスで有効化された |
| `tip.keyboard.preserved` | Mozkey の予約キー経路に到達した |
| `tip.keyboard.test_down` / `tip.keyboard.down` | Mozkey のキー判定／処理に到達した。それぞれの `*_result` の `eaten` と `open` で結果を確認できる |
| `tip.button.left` / `tip.button.right` | Mozkey のタスクバーアイコンのコールバックに到達した |
| `tip.button.popup_call` | `owner=0` ならメニューを表示するウィンドウを取得できなかった |
| `tip.button.popup_return` | `item_selected=0` はメニューのキャンセルや表示失敗のときに返る |
| `tip.mode.focus` / `tip.mode.context` / `tip.mode.edit_request` / `tip.mode.edit_session` | 左クリックから入力先、編集要求、編集処理へ進んだかを確認できる |
| `windows-tsf-ui` の 213～215 | Windows 側の右クリックメニュー要求、選択、キャンセル |

キーの記録は IME 切り替えに使われる候補コードに限っています。Alt 修飾が落ちてバックスクォートだけとして届いた場合、キーの行は出ません。`test_down` は TSF の事前判定です。`open` と「A」「あ」の表示は IME の開閉を示します。かな・ローマ字の入力方式は別途確認してください。

`tip.mode.left_click_result` の `scheduled=1` には、入力先の文書がなく処理不要と判断された場合も含まれます。`tip.mode.focus` の `document`、編集要求、編集処理の結果と合わせて確認します。

診断版はセキュアモードと、TSF から得たプライベート・パスワード・PIN の入力スコープに応じてイベントを抑えます。入力スコープはフォーカス移動後に更新されます。診断版は入力した文字列、ウィンドウのタイトル、メニューの選択項目を記録しません。CSV は Windows プロバイダーのメタデータだけを出力します。生の ETL には Windows プロバイダーのペイロードも残るため、端末内に保管してください。

`events.csv` の時刻は UTC です。JST に直すには 9 時間を足します。マーカーでは `OperationUtc` が申告した操作時刻、`MarkerUtc` がコマンド実行時刻、`SnapshotUtc` が遅延後の採取開始時刻です。指定を省くと `OperationUtc` は空欄になります。

`etw-start.txt` でプロバイダー別の開始結果、`etw-stop.txt` と `decoder.txt` で欠落件数や読み取り結果を確認します。ETL は 16 MB の循環形式で、先頭のイベントが上書きされても欠落件数が 0 の場合があります。`Decoded UTC range` は CSV に出力できたイベントの時刻範囲です。操作時刻に対応する実際の行を確認します。

ソースの変更を反映するには、[開発手順](AGENTS.md#build-test-and-development-commands)でデコーダーと診断版 Mozkey を再ビルドします。

## 参照

[Mozkey Issue #472](https://github.com/koyasi777/mozkey/issues/472)
