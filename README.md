# Mozkey の入力トラブルを記録する

Windows のロック解除後に「A」から「あ」に切り替わらない、または入力欄にカーソルがあるのに IME に「×」が出る症状を調べます。

ref) [Mozkey #472](https://github.com/koyasi777/mozkey/issues/472)

## EXE 1本で診断する (Windows x64)

[Native helpers](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml) の成果物 `MozkeyDiagnostics-x64` を展開します。書き込み可能なフォルダーに `MozkeyDiagnostics.exe` だけを置いてください。

- 引数なしで起動すると通知領域に常駐します。管理者権限が必要です。
- 手動診断では、通常のインストール先 `%ProgramFiles%\PowerShell\7` にある x64 版 PowerShell 7.5 以降を使います。PS1 ファイルや別の診断 EXE は不要です。
- 手動診断の記録は EXE と同じフォルダーの `captures` に保存します。共有する場合は中の `diagnostics.zip` だけを選び、`events.etl` は手元に残してください。

```powershell
.\MozkeyDiagnostics.exe --help
.\MozkeyDiagnostics.exe -Action Watch -SnapshotsOnly
.\MozkeyDiagnostics.exe -Symptom A -Keyboard External -HardwareLayout US
```

2行目は症状が出たときの状態を Ctrl+Shift+F9 で保存します。3行目はロック解除前後を比較する別の診断です。ETW も記録する場合は管理者として起動します。引数なしで起動すると常駐するため、対話式の診断には `-Action Diagnose` を指定します。`-Action Status` と `-Action Stop` は手動診断用です。

## 作業中の異常と復旧を記録する (Windows x64)

Native helpers の配布物から `MozkeyDiagnostics.exe` を取り出し、管理者として起動します。PowerShell は不要です。通知領域に待機中と表示されたら、入力欄を離れずに下記の合図を送ります。自動起動の登録はありません。

| Ctrl + Shift と同時に押すキー | 記録する結果 |
| --- | --- |
| F8 | IME が「×」になった |
| F9 | 切り替えを試しても「A」のまま |
| F10 | 「あ」に切り替わった |
| F11 | すぐ保存して終了。通知領域の右クリックでも終了できます |

例えば Zed で切り替わらなければ F9 の合図を送り、ロック解除後に切り替わったら F10 の合図を送ります。各合図は利用者の申告です。最後の合図から10秒後 (最初の合図から最大60秒) に保存し、待機を続けます。

保存先は `%LOCALAPPDATA%\MozkeyDiagnostics\<記録ID>` です。`diagnostics.zip` の `timeline.csv` に時系列、`report.json` に件数と欠損情報が入ります。生ログは `%LOCALAPPDATA%\MozkeyDiagnostics\private\<記録ID>\events.etl` に保存します。共有しないでください。保存ごとにフォルダーが増えます。

- この EXE は複数のアプリにまたがって Windows TSF のイベントと前面の PID、TID、HKL、フォーカスの有無を記録します。
- Raw Input で記録するのは、最初の押下を処理した時点で Alt が押されていた切り替え候補と、その解放だけです。スキャンコード `0x29` では VK `0xC0`、`0x19`、`0xF3`、`0xF4` を、`0x1A` では VK `0x19` だけを対象にします。長押しの繰り返しは記録しません。
- `raw` が空でも、キーが届かなかったとは限りません。上記の組み合わせに該当しない場合や、JIS 配列で半角/全角キーを単独で押した場合も記録されません。実際のコードは[ロック解除の前後を比べる](#ロック解除の前後を比べる)の症状 `1` で、個人情報を含まない空の入力欄を使って確認してください。
- 合図の前は直近約60秒が目安です。ETW は16 MB で循環し、端末側の記録は最大8192行です。ETW の切り替え中に空白が生じる場合があります。異常終了時は直近の合図を保存できないことがあります。
- `hklVsOpposite` は同じ起動中に直近の反対の結果と PID・TID が一致した場合の HKL 比較です。`changed` は変化あり、`same` は同じ、`unknown` は比較不能です。これだけで IME の開閉状態は判定できません。

### 障害時と復旧時の記録を比較する

常駐で保存した ZIP を指定します。比較の上限は ZIP 64 MiB、展開後の CSV 32 MiB、JSON 2 MiB です。同じ ZIP に両方の合図があれば、両方に同じパスを指定してください。管理者権限は不要です。

```powershell
.\MozkeyDiagnostics.exe -Action Compare -FailureZip .\failure\diagnostics.zip -RecoveryZip .\recovery\diagnostics.zip
```

入力欄にフォーカスがある最後の F8 または F9 と、その後の同じ PID・TID の最初の F10 について、合図の行番号、HKL、プロバイダーの登録状況、各イベントの件数を表示します。PID・TID は再利用されるため、同じアプリを起動したまま採った記録を使ってください。
0 件はその通知を確認できなかったことを示します。欠落の表示がある場合や時刻が重なる場合は、CSV も確認してください。

### 切り替えが失敗した箇所を絞る

1. 切り替わらなかった直後、ロックする前に Ctrl+Shift+F9 を押します。復旧後も同じ入力欄で試し、切り替わったら Ctrl+Shift+F10 を押してください。
2. `report.json` の `evidence` には、合図ごとに `timeline.csv` の行番号が入っています。ヘッダーが1行目です。`markerLine` は合図、`raw` は切り替え候補の押下、`profile` は Windows の入力プロファイル変更、`service` は Mozc 互換サービスの有効化・無効化に関する行です。
3. 合図の行の `provider` を確認します。`registered` は対象プロセスで診断用 ETW プロバイダーの登録を確認できた場合、`notObserved` は確認できなかった場合、`unknown` は照会できなかった場合です。登録だけではその入力欄で Mozkey が選択されていたかは分かりません。
4. `keyboard` で Mozkey のキー処理 (`key`、`eaten` など)、`openChange` で開閉通知 (`open`) を比較します。例えば `raw` に押下があっても `keyboard` が空なら、Mozkey への到達は未確認です。

対象は保存範囲内で、前回の合図、ロック、フォーカス喪失、PID・TID の変更を観測した後から今回の合図までです。複数の操作が含まれるため、各行が同じ操作に由来する保証はありません。同じミリ秒の前後関係や、合図後の遅延通知は CSV でも確認してください。共有用 ZIP は合図の対象外の PID・TID の ETW イベントを省き、別の入力先への切り替えは匿名の境界として残します。`tipObserved` は共有対象に残ったイベントについての値です。

Diagnostic TIP の配布物には v1.4.0 用の診断 DLL を同梱します。同梱版を `--export-tip` 付きで起動すると`%LOCALAPPDATA%\MozkeyDiagnostics\mozc_tip64.dll` を書き出します。既存ファイルは上書きしません。どちらの EXE も DLL をインストール・登録しません。内部イベントを取得するには[診断版の導入](DIAGNOSTICS.md#診断版-mozkey-を導入する)が別途必要です。

## 手動診断の準備

EXE を置いたフォルダーで PowerShell を開きます。ETW を記録する場合は管理者として開いてください。
隔離テストや診断版 Mozkey のビルドには[開発用の一式](DIAGNOSTICS.md#開発用の一式を準備する)を使います。

## ロック解除の前後を比べる

対象アプリと PowerShell を並べます。対象アプリで Mozkey を選び、個人情報を含まない空の入力欄を用意してください。パスワード欄や PIN 欄は使わないでください。

```powershell
.\MozkeyDiagnostics.exe -Action Diagnose
```

1. 「A」の場合は外付けなら `1E`、内蔵なら `1I`、未指定なら `1` を選びます。「×」の場合は `2` を選びます。
   選んだ番号を入力して Enter を押し、5秒以内に入力欄にカーソルを置きます。症状 `1` (`1E`、`1I` を含む) では IME を「A」にします。
2. 「比較対象」のアプリ名を確認します。対象が正しければ、案内に従って `Win+L` でロックし、解除します。**解除後は次の案内が出るまで、キーやマウスに触れないでください。**
3. 入力欄に戻るよう案内が出た場合だけ、10秒以内にロック前と同じ空の入力欄をクリックします。
   文字を入力せず、次の案内を待ってください。

| # | 選んだ症状 | 案内が出たら |
| :---: | --- | --- |
| `1` | 「A」→「あ」に切り替わらない | 左 Alt を押したまま「~」のキー (US 配列で 1 の左) を Shift なしで1回押し、両方を離します。 |
| `2` | IME に「×」が出る | 何も操作せず、「×」が出るか確認します。 |

症状 `1` では、キーを押すたび、離すたびに PowerShell に実測値が表示されます。
`vk` は仮想キーコード、`scan` はスキャンコード、`flags` は Raw Input のフラグです。
記録するのは最初の1操作 (最大2キー) です。

案内した操作以外のキーは押さず、IME の表示を確認してください。10秒後にログを自動保存します。
IME の表示は自動で記録できないため、保存が終わったら、操作中の表示をメモしてください。
同じ入力先を確認できなかった場合は、`timeline.csv` の `target.unavailable` 行に理由が残ります。
`scope=context` は別の入力先で記録した参考情報です。`service=MozcCompatible` は Mozkey と同じテキストサービス識別子を検出したことを示します。

このパッチを使った診断版 Mozkey では、管理者の PowerShell で `-Symptom A -TipSnapshot` を指定すると、Mozkey が受け取ったキー通知の種類も終了時に表示します。公式版と付属の隔離テスト用 DLL はこの機能に対応していません。

## 共有用 ZIP にパスワードを設定する

単一 EXE の手動診断には `-Encrypt` を追加できます。記録終了時に 12 文字以上のパスワードを 2 回入力します。引数には書きません。

```powershell
.\MozkeyDiagnostics.exe -Action Watch -SnapshotsOnly -Encrypt
```

AES-256 対応の ZIP として `diagnostics.zip` に保存します。ファイル名は暗号化されません。
`-KeepFiles` とは併用できません。失敗時は平文 ZIP へ切り替えません。作業中のログは平文で端末に残る場合があります。

常駐で保存した ZIP は次のコマンドで丸ごと暗号化できます。元の ZIP は残ります。共有するのは `diagnostics.encrypted.zip` だけです。

```powershell
.\MozkeyDiagnostics.exe -ProtectZip .\diagnostics.zip
```

パスワードはファイルと別の経路で渡してください。展開には AES 対応の ZIP ソフトを使います。
書き出しには EXE に同梱した [SharpZipLib 1.4.2](https://www.nuget.org/packages/SharpZipLib/1.4.2) を使います。ビルド時に NuGet から取得し、固定した SHA-256 と照合します。

## 症状が出るまで待つ

発生のタイミングが分からない場合は、EXE を置いたフォルダーの PowerShell で次を実行します。

```powershell
.\MozkeyDiagnostics.exe -Action Watch -SnapshotsOnly
```

「待機を開始しました」と表示されたら、PowerShell を開いたまま作業します。

症状が出たら、その入力欄で **`Ctrl+Shift+F9`** を押してください。
入力先の状態を保存して終了します。

症状を記録せずに終了するには `Ctrl+Shift+F11` を押します。

## ログを確認する

ZIP の作成や後片付けが失敗した場合、記録を担当したコマンドは終了コード 0 以外を返します。
停止を要求した別の画面では保存結果を確認できません。記録を開始した画面で終了コードと保存先を確認してください。

手動記録が停止し、ZIP の保存に失敗した場合は、次の記録を始める前に `.\MozkeyDiagnostics.exe -Action Stop` を実行してください。元の記録から ZIP の保存だけをやり直します。暗号化を選んだ場合はパスワードを再入力します。既存の ZIP、`-KeepFiles`、単発の `Snapshot` は対象外です。

終了時に表示された `captures\capture-*` の `diagnostics.zip` を別のフォルダーに展開します。
ZIP には採取条件や操作記録が入ります。生ログは `captures\private\<記録ID>\events.etl` に分けて保存します。
従来どおり個別ファイルを残すには、採取開始時に `-KeepFiles` を付けてください。

外付けキーボードで Windows の配列設定が英語 (101/102 キー) の場合は、次のように条件を記録できます。

```powershell
.\MozkeyDiagnostics.exe -Symptom A -Keyboard External -HardwareLayout US
```

アプリの切り替えが間に合わないと、別の入力先が比較対象になります。`-TargetProcess` でプロセス名を指定すると、最初の待ち時間の後に指定したアプリの入力欄を最大10秒待ちます。確認できなければロックを案内せずに終了します。

```powershell
.\MozkeyDiagnostics.exe -TargetProcess notepad -Symptom A -Keyboard External -HardwareLayout US
```

キーボードと配列は自己申告です。画面と `capture.json` で確認してください。
入力先の HKL はスレッドの入力言語・レイアウトを示し、物理配列とは別です。

- ロック解除前後の変化は `timeline.csv` で確認できます。
- 症状 `1` では `toggle.down` (押したとき) と `toggle.up` (離したとき) の行を見ます。
  `details` に仮想キーコード `vk`、スキャンコード `scan`、フラグ `flags` が残ります。
  例えば左 Alt の押下は `vk=0x12 scan=0x38 flags=0x00` です。
  `device` は採取ごとの入力元番号、`model` は取得できた機種 ID (VID/PID) です。
  `unknown` は取得できなかった項目です。番号だけでは外付けか内蔵かは分かりません。
  両方のコードが想定と違っても、最初の1操作分 (最大2キー) を記録します。
  キーの行がなくても操作前後の比較は続きます。
- `Ctrl+Shift+F9` を押したときの記録は `marks-*.json` にあります。

`events.etl` は端末内に保管し、**共有しないでください。**

[ログの読み方・その他の記録方法・診断版のビルド手順](https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/main/DIAGNOSTICS.md)

## 配布用の下書きを作る

管理者は Actions の `Native helpers` で `Run workflow` を選び、`main` と未使用のタグ名 (例 `v1.2.3`) を指定します。
タグ名を空にすればビルドとテストだけを実行します。マージ時には実行しません。

Windows のテストに成功すると、同じ実行の `MozkeyDiagnostics.exe` を検証し、`SHA256SUMS` と一緒に Releases の下書きに添付します。
公開前に対象コミットと添付ファイル、`Get-FileHash .\MozkeyDiagnostics.exe` の結果を確認してください。
処理が途中で止まった場合は、再実行前に下書きが残っていないか確認してください。既存のタグやリリースは上書きしません。
