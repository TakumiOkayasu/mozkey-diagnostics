# Mozkey #472 の詳しい検証手順

基本の記録方法は [README](README.md) を参照してください。

終了後は `diagnostics.zip` を別のフォルダーに展開してから、以下の CSV、JSON、テキストを確認してください。
手動診断の生ログは ZIP 作成時に `captures\private\<記録ID>\events.etl` へ移します。
`-KeepFiles` では移動しません。保存に失敗したときは記録先と `private` の両方を確認してください。
単発の `-Action Snapshot` も JSON 1 件を `diagnostics.zip` にまとめ、ZIP のパスを返します。JSON を直接使う場合は `-KeepFiles` を付けてください。

- [ロック解除前後のログの読み方](#ログの読み方)
- [手動での記録と停止](#症状が出た瞬間を手動で記録する)
- [隔離テスト](#隔離テストを実行する)
- [診断版のビルドと導入](#診断版-mozkey-を導入する)
- [ETW ログの照合](#etw-ログを照合する)

## 実行ファイルを準備する

[Native helpers](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml) の成功した実行から `MozkeyDiagnostics-x64` を展開します。
通常の診断には `MozkeyDiagnostics.exe` だけを使います。書き込み可能なフォルダーに置き、その場所で PowerShell を開いてください。

- 引数なしで起動すると常駐します。管理者権限が必要です。
- 手動診断では `%ProgramFiles%\PowerShell\7` の x64 版 PowerShell 7.5 以降を使います。PS1 の配置は不要です。
- 手動診断の記録先は EXE の隣の `captures` です。状態確認と停止には、開始時と同じ EXE を使ってください。

### 開発用の一式を準備する

隔離テスト、ソースからの検証や診断版のビルドを行う場合は、次のどちらかで準備します。

1. [Actions の `Native helpers`](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml)
  で成功した実行を開き、`mozkey-diagnostics-<コミットSHA>` をダウンロードします。
  新しいフォルダーに一式を展開し、ソースファイルも残してください。
2. 自分でビルドする場合は、Visual Studio の x64 開発者 PowerShell 7 以降で、リポジトリのルートから次を実行します。

   ```powershell
   pwsh -NoProfile -File .\Build-NativeHelpers.ps1
   ```

ビルドでは3つの EXE を一時フォルダーに生成し、新しいデコーダーの自己テストが成功してから配置します。
ソース、ヘッダー、ビルド手順、EXE の SHA-256 を `native-build.json` に記録します。
採取開始、CSV 変換、隔離テストの前に照合し、不一致なら再ビルドを案内して中止します。変換できない場合も `events.etl` は残します。
採取中にソースが変わっても、`-Action Stop` で ETW を停止できます。`-SnapshotsOnly` や状態の確認には EXE は不要です。

CI の配布物にある `diagnostic-tip` の DLL は従来の v1.1.0 系の隔離テスト専用です。
このビルドと照合では、Windows に導入済みの Mozkey のバージョンは確認できません。
内部状態を問い合わせるには、[v1.4.0 の診断版を別途ビルドして導入](#診断版-mozkey-を導入する)し、`-NativeTip` で確認してください。

## ロック解除の前後を記録する

**ロックを解除したら、案内が出るまでキーやマウスに触れないでください。**

[Mozkey #545](https://github.com/koyasi777/mozkey/pull/545) の修正を含む環境では、
キー入力や IME を開く要求で内部コンテキストが作り直されることがあります。
先に切り替えを試すと、解除直後の状態が変わるおそれがあります。

ロックしない場合と比べるには、[README のロック解除前後を比べる手順](README.md#ロック解除の前後を比べる)でコマンドの末尾に
`-NoLock` を付け、同じ入力欄で試します。

### Mozkey の内部状態も比較する場合

[v1.4.0 用の診断版をビルドして導入](#診断版-mozkey-を導入する)し、対象アプリを起動し直してください。
公式の配布版と、このリポジトリの `diagnostic-tip` にある隔離テスト用 DLL は、内部状態の問い合わせに対応していません。

管理者の PowerShell で次のコマンドを実行してください。操作の案内を出す前と、10秒後に内部状態を記録します。

```powershell
.\MozkeyDiagnostics.exe -TipSnapshot
```

### ログの読み方

保存先の `timeline.csv` を開いてください。Windows の記録と、最初の入力先と同じ PID・TID の ETW イベントが時刻順に並びます。
ETW が使えなかった場合は Windows 側の記録だけが残ります。

比較を中止した場合は、`target.retry` と `target.unavailable` に記録された別の PID・TID の組も確認します。該当する Windows TSF イベントには `scope=context` を付けます。これらは入力先の移動を追うための参考情報です。最初の入力先のキー通知や内部状態の判定には使いません。

`events.csv` と `timeline.csv` の `tip.activate.*` と `tip.deactivate.*` で、Mozkey と同じテキストサービス識別子を確認できると `service=MozcCompatible` が付きます。Mozc 系で共有する識別子のため、DLL の種類やバージョンは区別できません。`stop` は処理の終了を表し、成功したかどうかは分かりません。

| 確認したいこと | 見る箇所 |
| --- | --- |
| 解除後に入力先が戻ったか | ロック前の `baseline`、解除通知後の最初の記録 `unlock`、案内前の `before` で `focus` と `menu` を比べます。入力先を確認できなくなると `target.unavailable` で比較を打ち切ります。 |
| 「A」のときに各キーがどう届いたか | Windows 側の `toggle.down` と `toggle.up` のコードを確認し、同じ時間帯の Mozkey 側の `tip.keyboard.preserved` や `tip.keyboard.test_down` と照合します。 |
| 「×」とメニューの関係 | `change` と `after` の `menu`、`owner` を見ます。メニューモードだけでは、入力できない理由は分かりません。 |
| 内部状態が変わったか | `before` と `after` の直後にある `tip.focus.snapshot` の `document`、`context`、`managed` を比べます。順に文書、TSF コンテキスト、Mozkey 内部コンテキストの有無を示します。 |

#### ロック前に比較対象を確認する

画面の「比較対象」にアプリ名、プロセス ID、フォーカス先のスレッド ID、HKL を表示します。意図したアプリと違う場合はロックせず、別の PowerShell から `-Action Stop` で停止してください。

`-TargetProcess notepad` のようにプロセス名を指定すると、大文字と小文字、末尾の `.exe` の有無を区別せずに照合します。指定名は共有用 ZIP から除きます。判定は最初の待ち時間の後から最大10秒間です。解除後は同名の別プロセスや別ウィンドウに切り替えず、元の入力欄と比較します。

ETW の採取対象は限定されません。生ログと `-KeepFiles` で残した CSV は共有しないでください。
共有用 ZIP の ETW 行は比較開始時または安定したマークで確認した PID・TID に絞ります。対象が分からない場合はヘッダーだけを残します。
アプリ名、入力サービスの一覧と電源履歴も共有用 JSON から除きます。対象の PID・TID、操作時刻、指定したステップ名は残るため、共有前に確認してください。

#### ロック前の入力先に戻らない場合

解除後5秒以内に元の入力先を確認できないと、`target.retry` を記録し、同じ空の入力欄に戻るよう案内します。
その後10秒以内に元の入力先を確認できれば、`before` から比較を始めます。
クリックで IME の状態が変わることがあるため、`target.retry` の有無で記録を分けてください。

入力先が戻らなかった場合や比較中に変わった場合は、`target.unavailable` で終了します。
`target.retry` と `target.unavailable` の各行で `details` の `reason` を確認してください。
複数の条件が一致しない場合は、最初に検出した理由を記録します。

| `reason` | 入力先を確認できなかった理由 |
| --- | --- |
| `ForegroundUnstable` | 前面のウィンドウがない、または取得中に変わった |
| `GuiQueryFailed` | Windows がフォーカス情報を返さなかった。`guiError` がエラーコード |
| `FocusMissing` | フォーカスのあるウィンドウか、そのスレッドを取得できなかった |
| `FocusProcessMismatch` | 前面のウィンドウとフォーカス先のプロセスが異なる |
| `ProcessChanged` / `FocusThreadChanged` | 最初のプロセス ID またはフォーカス先のスレッド ID と一致しない |
| `WindowChanged` / `FocusWindowChanged` | 前面またはフォーカス先のウィンドウが最初と異なる |

入力先の照合に使うのは、プロセス ID、スレッド ID、前面とフォーカス先のウィンドウです。
入力言語などを示す `layout` は照合の対象外です。

#### 「A」の場合

症状 `1` または `-Symptom A` を選ぶと、Windows の `Raw Input` を登録し、入力先を再確認してから操作を案内します。
押下・解放ごとに、画面と `timeline.csv` の `details` に同じ実測値を出力します。
最初の1操作 (最大2キー) が対象です。
`-Keyboard External` (外付け) または `-Keyboard Internal` (内蔵) と、Windows の設定 `-HardwareLayout US` または `JIS` は申告値です。
指定しない項目は `Unknown` です。`capture.json` の `KeyboardRequested` と `HardwareLayoutRequested` に残ります。
`device` は同じ採取内でのみ比較できます。`model` はデバイス名から VID/PID だけを取り出した値です。
機種が同一のキーボードは同じ値になることがあります。デバイスパスやシリアル番号は保存しません。
別のキーを先に押した場合は、最初からやり直してください。
「×」ではキーを記録しません。

`win32.csv` と `timeline.csv` の `toggle.down` (押下) と `toggle.up` (解放) の行を見ます。
`details` の仮想キーコードとスキャンコードを次の表と比べてください。

| US 配列のキー | 仮想キーコード `vk` | スキャンコード `scan` |
| --- | --- | --- |
| 左 Alt | `0x12` または `0xA4` | `0x38` |
| バッククォート (「~」のキー、Shift なし) | `0xC0` | `0x29` |

この表は比較用です。両方のコードが表と異なる場合も、例えば `vk=0x19 scan=0x1A flags=0x00` のように実測値が残ります。
[Windows のフラグ](https://learn.microsoft.com/windows/win32/api/winuser/ns-winuser-rawkeyboard)
`flags` のうち、`0x01` は解放、`0x02` は E0、`0x04` は E1 を示すビットです。
例えば `flags=0x03` は E0 付きのキーを離したときの値です。

- 長押しで同じ押下が繰り返し届いた場合も、各行を残します。
- 1回の押下に対しては1回、複数回の押下に対しては最大2回の解放で受信を終えます。
  途中で3種類目の押下や、解放後に次の押下が届いた場合は、その押下を含めずに終了します。
- 入力先が変わった場合、停止を要求した場合、10秒を過ぎた場合は、読み取り中のキーは表示も保存もしません。
  同じウィンドウを複数の入力欄で共有するアプリでは、欄の移動を検出できない場合があります。

入力文字、デバイスパス、シリアル番号は保存しません。キーコードから押したキーを推測できるため、空の入力欄で指定した操作だけを行ってください。
時刻は Windows のメッセージ時刻から換算した目安です。

旧版の `toggle.chord` と `toggle.release` は同時押しの開始と終了を示していました。
今は同時押しを判定せず、キーの行がなくても `before` と `after` の比較を続けます。
切り替わったかどうかは操作時の IME の表示で確認してください。

#### 切り替え操作の通知が Mozkey に届いたか

この版の診断パッチを使うと、症状 `1` と `-TipSnapshot` を組み合わせた場合だけ、終了時に Mozkey が受け取った通知の種類を表示します。外付け US キーボードでの比較例です。最初はロックせず、次に同じアプリの同じ空欄でロックを挟みます。

```powershell
.\MozkeyDiagnostics.exe -Symptom A -Keyboard External -HardwareLayout US -TipSnapshot -NoLock
.\MozkeyDiagnostics.exe -Symptom A -Keyboard External -HardwareLayout US -TipSnapshot
```

`timeline.csv` の `after` から `tip.reply` までにある `tip.keyboard.observation` を確認します。各値は、操作前後の2回の問い合わせの間に、その通知や条件を一度でも確認したら `1` になります。

| 項目 | 観測したこと |
| --- | --- |
| `tested` | Mozkey がキーの事前判定を呼び出された |
| `down` | Mozkey が押下処理を呼び出された。アプリによっては事前判定を通らない |
| `preserved` | TSF が予約キーを通知した。通常の押下処理とは別経路 |
| `toggle` | 診断パッチが切り替え候補と判定した。実際に切り替わったかは `eaten`、`open` と画面で確認する |

- `tested=1 down=0 preserved=0 toggle=0` なら、事前判定の通知があり、切り替え候補は確認できませんでした。Raw Input の `vk` と Alt の押下順を正常時と比べます。
- 全項目が `0` なら、対象の押下・予約キー通知を観測していません。Windows 側の入力や TSF のフォーカスも調べます。
- 「判定不能」の場合は通知の有無を判断できません。旧版 DLL、フォーカスの移動、15秒の観測期限超過、ETW の欠落や重複、問い合わせ失敗などを確認します。

通常の押下では Alt、Ctrl、Shift、Windows キーを集計から除きます。キーの解放も集計しません。集計期間には操作案内の準備と操作後の待ち時間も含まれます。Raw Input の最初の1操作と各通知を個別に対応付けることはできません。

`tip.keyboard.test_down` や `tip.keyboard.down` に `context=1 managed=0` が残り、結果が `hr=0 eaten=0` なら、[v1.4.0 のキー処理](https://github.com/koyasi777/mozkey/blob/v1.4.0/src/win32/tip/tip_keyevent_handler.cc)が内部コンテキストを取得できずに戻る経路と整合します。`hr=0` だけでは切り替えの成功を判断できません。

#### 内部状態

各 `tip.reply` が `Acknowledged` でも、対応する `tip.focus.snapshot` が1件ずつあるか確認してください。
`hr` や `top_hr` が負のときは取得に失敗しています。

`context=1` で `managed` が 0 から 1 に変われば、2回の記録の間に Mozkey の内部コンテキストが作られた可能性があります。

## 症状が出た瞬間を手動で記録する

### 待機中に Windows のイベントも記録する

[README の待機手順](README.md#症状が出るまで待つ)で症状の発生前からの Windows のイベント (ETW) も必要なら、
PowerShell を「管理者として実行」で開き、EXE を置いたフォルダーで次を実行します。

```powershell
.\MozkeyDiagnostics.exe -Action Watch
```

待機中の Windows イベントは ETW に記録されます。症状が出たら `Ctrl+Shift+F9` で記録を止めてください。ログは自動で CSV に変換されます。
ETW の開始に失敗しても、待機の案内が出れば症状に気づいた時刻と入力先の状態を記録できます。

ショートカットを登録できない場合は、同じキーを使うアプリを閉じてやり直してください。

### 記録を止める

症状の記録を付けずに待機を終えるには `Ctrl+Shift+F11` を押します。
待機時間に上限を設ける場合は、開始コマンドに `-Minutes 20` などを付けてください。
PC が起きている間はロック中も時間に含み、スリープと休止の時間は除きます。

停止キーが効かない場合は、別の PowerShell を開きます。
ETW を使った場合は、別の PowerShell も管理者として開いてください。
[作業フォルダーに移動](#powershell-を開く)して次を実行します。

```powershell
.\MozkeyDiagnostics.exe -Action Stop
```

保存先を見直すには次を実行します。

```powershell
.\MozkeyDiagnostics.exe -Action Status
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

## Zed で IME の表示を記録する

EXE を置いたフォルダーで次を実行します。

```powershell
.\MozkeyDiagnostics.exe -Action WatchImeX -SnapshotsOnly
```

待機の案内が出たら、Zed の入力欄にカーソルを置きます。
その入力欄からフォーカスを移さず、タスクバーの IME 表示を見て次のキーを押してください。

| 目的 | キー | `Step` |
| --- | --- | --- |
| `Ｘ` が出ていない | `Ctrl+Shift+F8` | `ime-x-absent` |
| `Ｘ` が出ている | `Ctrl+Shift+F9` | `ime-x-present` |
| 採取を終了して保存する | `Ctrl+Shift+F11` | |

F8 と F9 を押すたびに、目視した結果と前面ウィンドウの状態を同じ `captures\capture-*` の `marks-*.json` に保存します。
どちらの目視結果も `OperatorResult` は `Observed` です。押さなかった側は未観察です。
`SnapshotStatus` が `Unavailable` の場合も、目視結果は残ります。
「記録を終了しました」と表示されたら採取は完了です。

左 Alt 単独の前後や、Win+L でロックする前と解除した直後を比べる場合も、同じ欄で表示に合うキーを押します。
`GuiMenuActive` と `GuiMenuOwnerPresent` で、前景ウィンドウを所有するスレッドの Win32 メニューモードと、メニューを所有するウィンドウの有無を確認できます。
`null` は GUI スレッドの状態を取得できなかった場合の値です。

## キーとクリックの結果を手動で記録する

この手順では、解除直後の内部状態は記録できません。切り替え前の状態も調べる場合は、[ロック解除の前後を記録する](#ロック解除の前後を記録する)を使ってください。
`tip.focus.snapshot` に対応した診断 DLL を読み込んだアプリを使い、管理者の PowerShell 7 で次を実行します。

```powershell
.\MozkeyDiagnostics.exe -Action Record -FocusSafe -RequireEtw -TipSnapshot -Minutes 20
```

1. 空の入力欄で Mozkey を選びます。Alt+バッククォートで切り替わることを確かめ、`A` に戻して `Ctrl+Shift+F8` を押します。
  「診断 DLL が応答しました」が出たら、同じ欄で Win+L を押して解除します。
2. 解除後、同じ欄で Alt＋バッククォートを1回試します。`A` のままなら `Ctrl+Shift+F9`、切り替わったら `Ctrl+Shift+F10`
   を押します。続けて IME ボタンを左クリック、右クリックの順に各1回試します。
3. `Ctrl+Shift+F11` で終了します。マークと `events.csv` は画面に表示された
  `C:\path\to\mozkey-diagnostics\captures\capture-*` に保存されます。

マークの `TipSnapshotStatus` が `Acknowledged` なら、同じ PID と入力欄の TID で
   `TipSnapshotUtc` 直後に出る `tip.focus.snapshot` を確認します。
   `document`、`context`、`managed` は、取得できた文書、TSF コンテキスト、Mozkey の内部コンテキストの有無です。
   `Acknowledged` 以外のときは、内部状態を取得できたか判断できません。

- キーの受信は `tip.keyboard.preserved` と `tip.keyboard.test_down` で確認します
- 左右クリックの受信は `tip.button.left` と `tip.button.right` で確認します
  - 右クリックが届いた場合は `tip.button.popup_call` も照合してください
- `full_context_menu_enabled=0` はコンテキスト依存のメニュー項目が使えない状態です。
  ポップアップ全体が無効という意味ではなく、辞書・設定などの管理ツールはこの制限の対象外です。旧ログの `popup_enabled` も引き続き読み取れます

## ロック前後の動作を比較する

ロック前と解除直後に同じ操作を試して比べる場合は、`Record -FocusSafe` を使います。
Mozkey 本体の状態を調べる場合は、[診断版](#診断版-mozkey-を導入する)を入れ、管理者の PowerShell を開いてください。
`-RequireEtw` を付けると、ETW の開始や Mozkey プロバイダーの有効化に失敗した時点で記録を終了し、`etw-start.txt` に結果を残します。
入力先の状態だけを記録する場合は `-RequireEtw` の代わりに `-SnapshotsOnly` を指定してください。
[作業フォルダーに移動](#powershell-を開く)してから実行します。

```powershell
.\MozkeyDiagnostics.exe -Action Record -FocusSafe -RequireEtw -Minutes 20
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
| 現在の入力先の状態だけを保存 | `-Action Snapshot` |

### PowerShell を開く

相対パスのコマンドを使う場合は、PowerShell 7 以降を開き、引用符の中を EXE の保存先に変えて実行します。隔離テストでは開発用一式の展開先を指定します。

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

**導入前に[通常版へ戻すための準備](#診断後に通常版へ戻す)を済ませてください。** 同じバージョンの診断版と通常版を、製品名だけで区別できるとは限りません。

対象は:

- [Mozkey v1.4.0](https://github.com/koyasi777/mozkey/releases/tag/v1.4.0) です。
- [診断パッチ](Mozkey-v1.4.0-diagnostics.patch) でログを追加します。
- 標準の診断版は復元処理を含みません。比較用に [#545](https://github.com/koyasi777/mozkey/pull/545) の復元処理を選べます。

v1.4.0 で追加された入力開始・再開時のインジケーター処理を残して、診断ログを追加しています。

- `Native helpers` CI は下記コミットへのパッチ適用可否を検証します。
- `Diagnostic TIP` CI は診断パッチとビルド手順に関係する PR の変更時、または手動で、x64 DLL のコンパイル・リンクとパッチ内で変更した既存テストを実行します。

### CI で診断版 MSI を取得する

[Diagnostic MSI](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/diagnostic-msi.yml) の成功した実行から
`Mozkey-diagnostic-v1.4.0-x64` を展開します。`Get-FileHash .\Mozkey-diagnostic-v1.4.0-x64.msi` が
同梱の `SHA256SUMS` と一致することを確認します。これは診断パッチを適用した非公式の Windows x64 版です。
CI は MSI のファイル表で TIP の存在を確認します。インストールや入力の検証は行いません。

管理者がこのリポジトリ内から対象ファイルの変更を PR にした場合、上流と同様に Qt OSS ライセンスの確認を明示してビルドします。
手動実行時はライセンスを確認して同意欄を選択してください。ローカルでの通常のビルドは対話式のままです。

### 復元処理を比較する

手動実行で `focus_recovery` をオフにすると従来版、オンにすると `Mozkey-diagnostic-v1.4.0-545-x64` を作成します。
対象 PR の CI では後者を検証します。ローカルでは `-Installer` に `-FocusRecovery` を追加します。
比較版は [#545 の固定コミット](https://github.com/koyasi777/mozkey/pull/545/commits/5d32c3b30ebe6b7a03ce4954f639b3cba1d7357a) から本体 4 ファイルの差分だけを適用します。
上流のテスト実行ファイルとビルド設定は含めていません。

1. 同一のテスト環境を復元できる状態にし、各版を別々に導入します。アプリを再起動し、`-TipSnapshot` で `recovery=0` と `recovery=1` を確認してください。
2. 同じ空欄でロックなし、ロックありの順に試し、キー切り替えと IME ボタンの左クリックは記録を分けます。US と JIS も個別に記録します。
3. `tip.focus.snapshot` の `managed`、キー通知、`tip.mode.open_change`、実際の表示を両版で照合します。「×」の症状は別に記録します。

### DLL のビルドだけを検証する

- Windows x64
- PowerShell 7
- Git
- Python 3.12 以降
- Bazelisk
- Visual Studio の x64 C++ ツール・ATL・Windows SDK

が必要です。

LLVM と MSYS2 は上流の `update_deps.py` が固定版を取得します。Qt、Ninja、WiX、日次辞書と同梱 LLM の準備は省きます。
上流のビルドツールに合わせて、チェックアウト先には空白・日本語などを含まない短いパスを使ってください。

このリポジトリで次を実行してください。`mozkey-1.4.0-check` は変更のない新しいチェックアウトを使います。

```powershell
git clone --branch v1.4.0 --depth 1 https://github.com/koyasi777/mozkey.git ../mozkey-1.4.0-check
pwsh -NoProfile -File .\Build-DiagnosticTip.ps1 -MozkeyRoot ../mozkey-1.4.0-check
```

スクリプトはコミットを照合して診断パッチを適用し、`src` から次を実行します。CI とローカルで同じスクリプトを使います。

```powershell
python build_tools/update_deps.py --noqt --noninja --nowix --nondk
bazelisk test //win32/tip:mozc_tip64 //win32/tip:tip_input_mode_manager_test --config=oss_windows --config=release_build --platforms=//:windows-x86_64 --build --nobuild_tests_only --test_output=errors --cxxopt=-Werror=nullability-completeness --host_cxxopt=-Werror=nullability-completeness --test_arg=--log_dir=.
```

診断 DLL とビルド用ツールのコンパイル時に、Clang の `-Wnullability-completeness` をエラーとして扱います。注釈が混在するヘッダーでは、引数や戻り値のポインターごとに null を許すか明示してください。COM の出力引数では、出力先が必要な場合でも、そこに格納する値は null になり得ます。

DLL だけの指定では、パッチに含まれる `tip_input_mode_manager_test.cc` はコンパイルされないため、このテストも対象にしています。
テストのログ先を明示し、初期化時に利用者の Mozkey プロファイル用フォルダーが作られることを避けます。
依存準備・コンパイル・リンク・テストのいずれかが失敗すれば処理を中止します。パッチ適用後の失敗では変更したソースを残し、自動で元に戻しません。
生成した DLL の登録や既存 Mozkey の置き換えは行いません。所要時間は成功時のログで確認できます。CI の45分は初回の実行上限で、ビルド時間の見積もりではありません。

### 1. ネイティブツールをビルドする

Visual Studio の x64 開発者 PowerShell 7.4 以降で、このリポジトリのルートから実行してください。以降は同じ画面で作業し、エラーが出たらそこで止めてください。

```powershell
$ErrorActionPreference = 'Stop'
$PSNativeCommandUseErrorActionPreference = $true
.\Build-NativeHelpers.ps1
```

### 2. 診断版の x64 インストーラーを作る

[公式の Windows ビルド手順](https://github.com/koyasi777/mozkey/blob/v1.4.0/docs/build_mozc_in_windows.md)
の準備を済ませ、手順 1 と同じ画面で次を実行します。Qt のライセンスは画面で確認してください。

```powershell
git clone --branch v1.4.0 --depth 1 https://github.com/koyasi777/mozkey.git ../mozkey-1.4.0-diag
.\Build-DiagnosticTip.ps1 -MozkeyRoot ../mozkey-1.4.0-diag -Installer
```

スクリプトがリビジョンと変更の有無を確認し、パッチ適用、依存ツールと辞書の準備、ランタイムの検証、Qt と MSI のビルドを順に実行します。
失敗後は変更が残るため、新しいチェックアウトでやり直してください。インストールは手動です。

### 3. ロックせずに動作を確認する

1. ビルド先の `src\bazel-bin\win32\installer\Mozc64.msi` で診断版を導入します。
2. メモ帳を起動し直し、空の文書で Mozkey を選びます。
3. このリポジトリのルートで、管理者の PowerShell から次を実行します。

   ```powershell
   pwsh -NoProfile -File .\tests\Test-CollectMozkeyTrace.ps1 -NativeTip
   ```

4. 秒数が表示されたら10秒以内にメモ帳に戻り、操作せずに待ってください。テストは「×」の手順で2回問い合わせ、応答と ETW の記録を確認します。「×」が出なくても検証できます。

### 単一 EXE で診断 TIP の応答を確認する

管理者の PowerShell で次を実行し、メモ帳の空欄に戻って操作せずに待ちます。

```powershell
.\MozkeyDiagnostics.exe -Symptom X -NoLock -TargetProcess notepad -TipSnapshot
```

同じ入力先で操作前後の応答と ETW の記録がそろうと、入力欄の取得結果を表示します。
「稼働は未確認」には ETW の欠落も含みます。この表示だけで未導入とは判断できません。

## ETW ログを照合する

### 応答した診断版を見分ける

手動診断で `-TipSnapshot` を指定すると、操作前後の応答が一致した場合に、終了時の画面に「従来版 (recovery=0)」または「#545 適用版 (recovery=1)」と表示します。「診断版は未確認です」と表示された記録は、版の比較から外してください。

`-TipSnapshot` で記録した `timeline.csv` のうち、同じ PID・TID で操作前後それぞれの問い合わせ中に出た
`tip.diagnostic.build` を確認します。`version=10400` は v1.4.0 ベース、`recovery=0` は従来版、
`recovery=1` は #545 のコンテキスト復元処理を含む版です。識別時に入力コンテキストを作り直す処理は呼びません。
行がない場合や前後で値が異なる場合は版を確定できません。識別にはこのイベントに対応したデコーダーが必要です。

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
| `tip.button.popup_call` | v1.4.0 用診断版では `owner=0` の場合、所有ウィンドウを取得できず、メニュー API の呼び出しを見送った |
| `tip.button.popup_return` | `item_selected=0` はキャンセルや表示失敗でも返る |
| `tip.mode.focus` / `tip.mode.context` / `tip.mode.edit_request` / `tip.mode.edit_session` | 左クリック後の入力先取得、編集要求、編集処理 |
| `windows-tsf-ui` の 213～215 | Windows のメニュー要求、選択、キャンセル |

診断 DLL が個別のキーコードを記録するのは IME の切り替え候補だけです。Alt 修飾が落ち、バッククォートだけが届いた場合でも、集計の対象なら通知の有無は `tip.keyboard.observation` に残ります。
`open` と `A`・`あ` は IME の開閉です。かな入力とローマ字入力の切り替えは別に確かめてください。

`tip.mode.left_click_result` の `scheduled=1` には、入力先の文書がなく処理不要と判断した場合も含まれます。
`tip.mode.focus` の `document` と、編集要求・編集処理の結果を照合してください。

### 記録するデータ

診断版はセキュアモードや、TSF が返すプライベート、パスワード、PIN の入力スコープに応じてイベントを抑えます。

入力スコープはフォーカス移動後に更新されます。入力した文字列、ウィンドウのタイトル、選んだメニュー項目は記録しません。

Windows プロバイダーから CSV に出すのはメタデータのみです。

## 診断後に通常版へ戻す

### 導入前の準備

1. 検証用 PC または復元可能な仮想環境を使います。サインインに使える別の入力方法に切り替えられることを確認します。
2. 現在の Mozkey の入手元、バージョン、既定の IME、キーマップを控えます。設定とユーザー辞書を端末内にバックアップします。診断 ZIP には入れません。
3. [公式リリース](https://github.com/koyasi777/mozkey/releases) から元の版とアーキテクチャに対応するインストーラーを確保します。独自ビルドの場合は元の配布元を使います。復元手段を確保できるまでは診断版を導入しません。
4. 診断版の MSI 名、ハッシュ、導入日時を控えます。比較する場合は同じ初期状態を復元してから各版を試してください。

### 検証後のロールバック

EXE で記録しただけの場合や DLL を書き出しただけの場合、IME の再導入は不要です。以下は診断版 MSI を導入した場合の手順です。

1. 記録を停止し、作業内容を保存してから別の IME に切り替えます。対象アプリを終了します。
2. Windows の「設定」→「アプリ」→「インストールされているアプリ」で製品と導入記録を照合し、検証用の Mozkey だけをアンインストールします。識別できない場合は削除を中止します。
3. Windows を再起動し、準備した元のインストーラーで通常版を再インストールします。再起動を求められた場合は指示に従います。導入前に Mozkey がなければ再インストールは不要です。
4. 通常の入力方法に戻し、メモ帳の新しい空欄で英数・日本語の切り替えと変換を確認します。設定とユーザー辞書に不足がある場合だけ、バックアップから戻します。

復元に失敗した場合は別の IME を使い、インストーラーが表示したエラーを控えます。DLL の直接上書きや強制再インストールは避けてください。
導入と復元は実機未検証です。[上流の導入・削除手順](https://github.com/koyasi777/mozkey/blob/v1.4.0/docs/build_mozc_in_windows.md#install-and-uninstall-optional) も参照してください。

## 参照

- 隔離テストの元は `focus_control.cc` と `fix/windows-tsf-context-initialization` の回帰テストです。
- ブランチ側のテストは `src/win32/tip/tsf_context_initialization_smoke.cc` にあります。
- 復帰を模擬した3ケース (キー、左クリック、Windows が変換した切り替えキー) は、修正前に失敗し、修正後に成功しました。

- [Mozkey Issue #472](https://github.com/koyasi777/mozkey/issues/472)
- [付属の隔離テスト用 DLL の v1.1.0 診断パッチ](https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/e794d44ad22659eb7281ab516ef62f015c4f9b5d658e3feb2fd558d8b3a04b17/Mozkey-v1.1.0-diagnostics.patch)
