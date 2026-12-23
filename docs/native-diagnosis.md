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

## ネイティブテスト

リポジトリ直下から CMake 3.24 以降と C++23 コンパイラで実行する。
Windows では x64 を使う。架空の試行だけを使用する。

```sh
cmake -S . -B ../mozkey-build -DCMAKE_BUILD_TYPE=Release
cmake --build ../mozkey-build --config Release --parallel
ctest --test-dir ../mozkey-build -C Release --output-on-failure
```

Windows ではデコーダーの自己テストも動く。
このテストだけで Windows のロック解除や実際の切り替えが成功したとは判断できない。
移行中の配布用 EXE は既存のビルド手順で作成する。

## Windows の検証版を使う

Native helpers の成果物 `MozkeyDiagnostics-native-preview-x64` を展開する。
検証版の起動に PowerShell や .NET は不要。正式配布版と診断版の IME は変更しない。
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
