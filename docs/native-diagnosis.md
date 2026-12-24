# 「A」のまま切り替わらない試行を調べる

ロック解除後、同じ入力欄で切り替えを1回試したとき、Mozkey に届いたか、
内部コンテキストを取得したか、利用者がどう答えたかを分けて報告する。
診断のために入力先を変更したり、復旧処理を呼んだりしない。

## 移行時に守る契約

| 条件 | 保持する事実 |
| --- | --- |
| 前後の問い合わせだけ成功 | 応答は確認済み。キーの到達や復旧経路は未確認 |
| 集計の欠落、重複、試行の不一致 | 対応を示せない部分だけ判定を保留。利用者の回答は残す |
| 事前判定で補い、押下時に再利用 | 最初の補完と後続の再利用を区別する |
| 未実施、観測不能、観測範囲で0件 | 区別して報告する。0件だけで未到達と断定しない |
| 内部状態の問い合わせに応答がない | GUI は回答を残す。CLI で明示的に -TipSnapshot を指定した場合は操作前に中止する |
| ZIP の保存に失敗 | 再試行は保存だけ。入力の再採取や二重停止をしない |

機密情報を含み得る区間は観測しない。共有対象から生の ETL、入力文字、
アプリ名、照合用の内部識別子を除く。常駐中の合図は操作の前後を区切るために使う。
同じ PID・TID に戻っても、対象の変更やロックをまたいで根拠をつなげない。

## C++ の契約をテストする

リポジトリ直下から CMake 3.24 以降と C++23 コンパイラで実行する。
Windows では x64 を使う。架空の試行だけを使用する。

```sh
cmake -S . -B ../mozkey-build -DCMAKE_BUILD_TYPE=Release
cmake --build ../mozkey-build --config Release --parallel
ctest --test-dir ../mozkey-build -C Release --output-on-failure
```

Windows ではデコーダーと単体 EXE のテストも動く。上流ソースに依存する試験には
`-DMOZKEY_SOURCE=固定版のチェックアウト先` を指定する。
一時 ETW セッションを開始できる Windows の検証環境では `-DMOZKEY_ETW_PROBE=ON` を追加する。
記録の切り替え、未保存の記録、構造化イベントの読み取りを実際の ETL で検査する。
このテストだけで Windows のロック解除や実際の切り替えが成功したとは判断できない。
移行中の配布用 EXE は既存のビルド手順で作成する。

## Windows の検証版を使う

[Native helpers](../.github/workflows/native-helpers.yml) の成果物 `MozkeyDiagnostics-native-preview-x64` を展開する。
検証版 EXE は PowerShell や .NET を使わずに起動する。正式配布版と診断版の IME は変更しない。
記録を始める前に、空のメモ帳を用意する。入力中の業務画面やパスワード欄は使わない。

1. `MozkeyDiagnosticsNative.exe` を通常権限で起動する。ロックの有無と ZIP 暗号化を選び「今すぐ試す」を押す。ETW 制御用の同じ EXE だけが昇格する。
2. 案内が出たら、10 秒以内に空の入力欄に移る。ロックを選んだ場合は指示を待って Win + L を押し、解除する。
3. 操作の案内後に切り替えを1回だけ試す。次の画面が出るまで別の入力欄に移らない。操作後の表示を回答する。
4. 保存先の `diagnostics.zip` を確認する。ZIP の中身は申告と観測結果をまとめた `capture.json` だけ。ETL を共有しない。

コマンドから開始した場合も案内と回答には画面を使う。-TipSnapshot を付けると、診断版の初回応答がない場合は切り替え操作の前に中止する。

```bat
MozkeyDiagnosticsNative.exe -Action Diagnose -Symptom A -NoLock -RequireEtw -TipSnapshot -Encrypt
MozkeyDiagnosticsNative.exe -ProtectZip "captures\対象のフォルダー\diagnostics.zip"
```

対象は標準の Edit と一部の RichEdit に限る。機密入力かどうかを特定できない欄は対象にしない。
旧版の問い合わせで確認できるのは区間内の通知まで。特定のキーが補完処理を実行した証拠にはならない。
`--self-test` は画面リソースの存在を調べる。実際の切り替えや保存の検証は別途必要。

## 検証版の操作と制限

手元で試すときは書き込み可能な空のフォルダーを使う。検証版と正式版で記録先を共有しない。
最初に次のコマンドを実行すると、ロックや診断版 IME の導入なしで保存を試せる。

```bat
MozkeyDiagnosticsNative.exe -Action Snapshot -Step preview -DelaySeconds 0
```

作業フォルダーの `captures` にできた ZIP を開き、マーカーが 1 件あることを確認する。
この操作で確認できるのは起動と保存まで。実際のキー操作は空のメモ帳で別途試す。

| 目的 | 操作 | 記録から分かること |
| --- | --- | --- |
| A のまま | `-Action Diagnose -Symptom A` | キー候補、入力欄への復帰、回答。診断版への照会は CLI では明示して選ぶ |
| × の表示 | `-Action Diagnose -Symptom X` | 目視した結果。キー操作から推定しない |
| IME ボタン | 起動画面から左クリック、ホバー、右クリックのどれかを選ぶ | 1 回につき 1 操作。回答と通知を分ける |
| 状態を 1 回記録 | `-Action Snapshot -Step before` | 取得時点の状態。キー履歴は含まない |
| 手動記録 | `-Action Record -SnapshotsOnly -Minutes 5` | 別の端末から付けた合図と状態 |
| 解除後の確認 | `-Action Guided -SnapshotsOnly` | 端末の質問に対する回答 |
| 入力欄から離れずに回答 | `-Action Record -FocusSafe -SnapshotsOnly` | Ctrl+Shift+F8 から F11 までの合図。常駐とは意味が違う |
| 症状を待つ | `-Action Watch -SnapshotsOnly` または `-Action WatchImeX -SnapshotsOnly` | 画面の案内に従って残した結果 |
| 常駐 | `--tray` | Ctrl+Shift+F8 で ×、F9 で A のまま、F10 で正常、F11 で保存して終了。どれも Ctrl+Shift を押したまま使う |
| 常駐記録を比較 | `-Action Compare -FailureZip fail.zip -RecoveryZip works.zip` | 合図の前後にあったこと。どの 1 キーが原因かは断定しない |

即時診断と常駐では ETW を使用する。通常権限から始め、必要なときに同じ EXE の ETW 制御だけを昇格する。
手動の Record、Watch、WatchImeX では `-SnapshotsOnly` と `-RequireEtw` のどちらかを指定する。
ETW が必要なら管理者権限の端末から実行する。Windows の sudo を有効にした環境では次の例も使える。

```bat
sudo MozkeyDiagnosticsNative.exe -Action Record -RequireEtw -Minutes 5
```

Record を開始したフォルダーで、もう 1 つの端末を同じ権限で開いて操作する。

```bat
MozkeyDiagnosticsNative.exe -Action Status
MozkeyDiagnosticsNative.exe -Action Mark -Step after -Result Fails
MozkeyDiagnosticsNative.exe -Action Stop
```

記録中の Stop は停止要求を出す。終了後の ZIP が未保存なら、Stop で保存をやり直す。
既存の ZIP の完了を確認できないときは、別の場所に退避してから再試行する。
所有者を特定できない ETW セッションは停止しない。旧版の生ログを検証版で自動的に共有用へ変換しない。

### 切り替え操作を調べる

```bat
MozkeyDiagnosticsNative.exe -Action Diagnose -Symptom A -Keyboard External -HardwareLayout US -NoLock
MozkeyDiagnosticsNative.exe -Action Diagnose -Symptom A -Keyboard External -HardwareLayout US
```

キーボードの種別は Internal、External、Unknown、物理配列は US、JIS、Unknown から選ぶ。
申告がなければ Unknown になる。配列だけでは実際に押したキーや切り替え方法は分からない。

| 照会方法 | 判定できる範囲 |
| --- | --- |
| GUI の通常操作 | 診断版から応答がなくても回答を保存する |
| CLI で照会指定なし | Windows 側の観測と回答を保存する |
| `-TipSnapshot` | 旧方式の前後照会。初回応答がなければ中止する |
| `-RecoveryProbe` | 試験用 TIP 専用。A の CLI だけで使用できる。旧方式と併用できず、応答がなくても旧方式に切り替えない |

試験用 TIP のビルド手順は [診断版 DLL の検証](../DIAGNOSTICS.md) を参照。
検証版 EXE に試験用 DLL は入っていない。通常版や既存の診断版のままでは補完の経路を確認できない。

`BothAnswered` は前後の応答、`ToggleWithinInterval` は区間内での切り替え候補を表す。
`Paired` は照会との対応を確認できた状態で、切り替え成功を意味しない。
`RecoveredDuringTest` は事前判定で補完したこと、`ReusedOnPress` は押下処理で同じコンテキストを再利用したことを示す。
補完の要約は TraceLogging で書き、型・版・対象・試行番号・時刻・件数を検査する。
未受信、重複、欠落、Alt 単独などでは補完の成功を報告しない。
事前判定を通らない押下や予約キー、通知登録の成否はこの要約では判定できない。

### 共有と再解析

1. 即時診断の ZIP には `capture.json`、常駐の ZIP には `report.json` と `timeline.csv` が入る。常駐の保存先は `%LOCALAPPDATA%\MozkeyDiagnostics`。
2. 手動記録と常駐で残る `private` 内の ETL は端末外に出さない。共有前に ZIP の内容を確認する。保護には記録時の `-Encrypt` または既存 ZIP への `-ProtectZip` を使う。後者では元の平文 ZIP も残る。
3. 即時診断の再解析は `-AnalyzeZip capture.zip`、版間比較は `-AnalyzeZip baseline.zip -RecoveryZip patched.zip` を使う。暗号化 ZIP を直接解析する機能はない。
4. 旧形式の版間比較には、各版で条件が一致したロックなし・ありの組が必要。検証版は 1 回ずつ記録するため、別々の ZIP を渡しても組を推定しない。`Inconclusive` は改善・悪化のどちらも判断できないという意味。

## レビュー順と残る作業

PR は変更単位で積み上げている。先に取り込んだブランチを削除したり squash したりする前に、後続の差分と比較先を確認する。
[#79](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/79) は [#75](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/75) から分岐して [#93](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/93) に、[#85](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/85) は main から分岐して [#102](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/102) に合流する。既存の [#69](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/69)、[#70](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/70)、[#71](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/71)、[#72](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/72)、[#73](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/73) はこの系列の前提に含めない。

| Phase | 主な PR | 確認箇所 |
| --- | --- | --- |
| 0〜2 | [#75](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/75)、[#76](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/76)、[#77](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/77)、[#79](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/79) | 回帰テスト、試行の判定、入力欄とロックの境界 |
| 3〜4 | [#78](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/78)、[#80](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/80)、[#81](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/81)、[#82](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/82)、[#83](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/83)、[#84](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/84)、[#89](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/89) | ZIP、暗号化、ETL の読取、停止と保存の再試行、即時診断 |
| 5 | [#85](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/85)、[#86](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/86)、[#87](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/87)、[#88](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/88)、[#99](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/99)、[#100](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/100)、[#102](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/102)、[#103](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/103)、[#104](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/104)、[#106](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/106) | 従来版、#545 適用版、構造化イベントを追加した試験版の比較 |
| 6 | [#90](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/90)、[#91](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/91)、[#92](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/92)、[#94](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/94)、[#96](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/96)、[#97](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/97)、[#105](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/105)、[#109](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/109)、[#110](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/110) | 手動記録、待機、回答、旧 ZIP の再解析と比較 |
| 7 | [#93](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/93)、[#95](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/95)、[#107](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/107)、[#111](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/111)、[#112](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/112) | 単体起動、常駐の入力欄分離、記録切り替え、再保存 |
| 8 | [#85](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/85)、[#98](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/98)、[#101](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/101)、[#108](https://github.com/TakumiOkayasu/mozkey-diagnostics/pull/108) | 補助ツール、辞書の合成入力、テスト済み EXE と同梱物の照合 |

### 正式版の切り替え前に残る作業

1. Windows で PowerShell を起動できない状態にし、通常権限からの起動、昇格の取消、ロックと解除、US と JIS、空の入力欄と対象外の欄、常駐からの保存、暗号化と保存失敗を確認する。観測の合間に別の欄に移って戻った場合は、切り替えを見落とす可能性がある。
2. 旧版にしかない経路を整理する。`-KeepFiles`、手動記録の `-TipSnapshot`、従来の複数試行の自動対応付け、端末内の電源・入力サービス情報、DLL 同梱と取り出しは未移行。試験用の補完記録は旧診断イベントの一部だけを置き換えている。
3. 日次辞書の実データによる比較、MSI の作成、配布物とリリース手順の検証を終えてから旧経路を撤去する。正式版のビルド、互換性試験、配布処理は引き続き PowerShell を使う。検証を中止するときは記録を停止して検証版を閉じ、既存の正式版を使う。
