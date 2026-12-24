# Mozkey の入力トラブルを記録する

Windows のロック解除後に「A」から「あ」に切り替わらない、IME に「×」が出る、
IME ボタンが反応しないといった症状を調べます。
[Mozkey #472](https://github.com/koyasi777/mozkey/issues/472)

PowerShell を使わずに動作を試す場合は、[Windows 向け検証版の手順と制限](docs/native-diagnosis.md) を参照してください。
以下は従来の配布版の手順です。

## EXE 1本で診断する (Windows x64)

1. [Native helpers] で成功した実行を開き、`MozkeyDiagnostics-x64` をダウンロードします。
2. 書き込み可能なフォルダーに `MozkeyDiagnostics.exe` を展開します。
3. EXE をダブルクリックするか、通常権限の PowerShell で `.\MozkeyDiagnostics.exe` を実行します。
4. 「今すぐ試す」を選び、症状とキーボードを選択して「診断を開始」を押します。
   Windows の権限確認が表示されたら応答し、画面の案内に従って操作します。
5. 記録が終わったら「保存先を開く」で `diagnostics.zip` を確認します。

同じ空の入力欄でロックなしとありを比べます。Win+L は案内が出てから押し、
**解除後は次の案内までキーやマウスに触れないでください。**
診断画面の入力欄やメモ帳などを使い、パスワードや PIN の入力欄は避けてください。

「今すぐ試す」と ZIP の暗号化には PowerShell 7.5 以降 (x64) が必要です。
診断画面の起動と、次の待機モードは PowerShell なしで使えます。
[診断画面での操作の詳細][gui]

## 症状が出るまで待つ

診断画面で「症状が出るまで待つ」と調べたい症状を選び、「診断を開始」を押します。
常駐中は複数のアプリにわたって Windows の入力イベントと入力先の情報を記録します。
Raw Input で記録するのは Alt を押しながら操作した切り替え候補のキーだけです。
JIS の半角/全角キーを単独で押しても記録されません。

「待機中です」と表示されたら、入力欄を離れずに次のキーを押します。

| 状況 | 操作 |
| --- | --- |
| IME に「×」が出た | Ctrl+Shift+F8 |
| 切り替えても「A」のまま | Ctrl+Shift+F9 |
| 「あ」に切り替わった | Ctrl+Shift+F10 |
| 残りの記録を保存して終了する | Ctrl+Shift+F11 |

最後の合図から 10 秒後 (最初の合図から最大 60 秒) に自動保存し、待機を続けます。
合図を付けなければ新規 ZIP は作りません。

## ログを確認する

**共有するのは中身を確認した ZIP だけです。** `private` フォルダーや `events.etl` は共有しないでください。

| 記録方法 | `diagnostics.zip` の保存先 |
| --- | --- |
| 今すぐ試す | EXE と同じ場所にある `captures\capture-*` |
| 症状が出るまで待つ | `%LOCALAPPDATA%\MozkeyDiagnostics\<記録ID>` |

ZIP の保存結果と、症状が再現したかどうかは画面で別々に確認します。
イベントが 0 件でも症状の有無は判断できません。

[CLI の使い方][cli] · [ログの読み方][logs] · [診断版 Mozkey の導入と復元][tip] · [ビルドとテスト][dev]

## 共有用 ZIP にパスワードを設定する

「今すぐ試す」の開始前に「診断 ZIP を暗号化する」を選び、
保存時に 12 文字以上のパスワードを 2 回入力します。
展開には AES 対応の ZIP ソフトが必要です。パスワードは ZIP と別の経路で伝えてください。
[保存済みの ZIP を暗号化する][encrypted]

[Native helpers]: https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml
[gui]: DIAGNOSTICS.md#診断画面で比較する
[cli]: DIAGNOSTICS.md#cli-を使う
[logs]: DIAGNOSTICS.md#ログの読み方
[tip]: DIAGNOSTICS.md#診断版-mozkey-を導入する
[dev]: DIAGNOSTICS.md#開発用の一式を準備する
[encrypted]: DIAGNOSTICS.md#zip-を暗号化する
