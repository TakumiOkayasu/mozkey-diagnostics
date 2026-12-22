# Mozkey の入力トラブルを記録する

Windows のロック解除後に「A」から「あ」に切り替わらない、または IME に「×」が出る症状を調べます。
[Mozkey #472](https://github.com/koyasi777/mozkey/issues/472)

## EXE 1本で診断する (Windows x64)

1. [Native helpers] で成功した実行を開き、`MozkeyDiagnostics-x64` をダウンロードします。
2. 書き込み可能なフォルダーに `MozkeyDiagnostics.exe` を展開します。

- [症状が出た瞬間だけ保存する](#症状が出るまで待つ)
- [常駐させて異常と復旧を記録する](#作業中の異常と復旧を記録する-windows-x64)
- [メモ帳でロックの有無を比べる][lock]

手動診断と ZIP の暗号化には PowerShell 7.5 以降 (x64) が必要です。
EXE は `%ProgramFiles%\PowerShell\7` を優先し、そこに `pwsh.exe` がなければ
`%ProgramFiles%\WindowsApps` にある MSIX 版を使います。
起動を確認するには、通常権限で `.\MozkeyDiagnostics.exe -Action Status` を実行してください。

`sudo` で始まるコマンドを使う場合は [Sudo for Windows] を有効にします (Windows 11 24H2 以降)。
対話入力には既定の「新しいウィンドウ」を使ってください。
`sudo` が使えない場合は、管理者としてターミナルを開き、先頭の `sudo` を外します。

## 症状が出るまで待つ

EXE のフォルダーで PowerShell を開きます。管理者権限は不要です。

```powershell
.\MozkeyDiagnostics.exe -Action Watch -SnapshotsOnly
```

「待機を開始しました」と表示されたら、そのまま作業します。
症状が出たら入力欄を離れずに **Ctrl+Shift+F9** を押すと、保存して終了します。
症状を記録せずに終了する場合は Ctrl+Shift+F11 を押してください。

## 作業中の異常と復旧を記録する (Windows x64)

常駐中は複数のアプリにわたって Windows の入力イベントと入力先の情報を記録します。
Raw Input で記録するのは Alt を押しながら操作した切り替え候補のキーだけです。
JIS の半角/全角キーを単独で押しても記録されません。

EXE のフォルダーで次を実行します。PowerShell は不要です。

```powershell
sudo .\MozkeyDiagnostics.exe
```

「待機中です」と表示されたら、入力欄を離れずに次のキーを押します。

| 状況 | 操作 |
| --- | --- |
| IME に「×」が出た | Ctrl+Shift+F8 |
| 切り替えても「A」のまま | Ctrl+Shift+F9 |
| 「あ」に切り替わった | Ctrl+Shift+F10 |
| 残りの記録を保存して終了する | Ctrl+Shift+F11 |

最後の合図から 10 秒後 (最初の合図から最大 60 秒) に自動保存し、待機を続けます。

## ログを確認する

**共有するのは中身を確認した ZIP だけです。** `private` フォルダーや `events.etl` は共有しないでください。

| 記録方法 | `diagnostics.zip` の保存先 |
| --- | --- |
| 手動 | EXE と同じ場所にある `captures\capture-*` |
| 常駐 | `%LOCALAPPDATA%\MozkeyDiagnostics\<記録ID>` |

手動診断の停止後に ZIP の作成に失敗した場合は、次の記録を始める前に
`.\MozkeyDiagnostics.exe -Action Stop` で再保存します。
既存の ZIP、`-KeepFiles`、単発の `Snapshot` は対象外です。

[手動診断のログの読み方][logs] · [診断版 Mozkey の導入と復元][tip] · [ビルドとテスト][dev]

## 共有用 ZIP にパスワードを設定する

- 手動診断では記録開始コマンドの末尾に `-Encrypt` を付けます。`-KeepFiles` とは併用できません。
- 保存済みの ZIP を暗号化するには、EXE のフォルダーで PowerShell を開きます。
  次の例の `.\diagnostics.zip` を保存先のファイルパスに置き換えてください。
  元の ZIP は残るので、同じフォルダーにできる `diagnostics.encrypted.zip` だけを共有します。

```powershell
.\MozkeyDiagnostics.exe -ProtectZip .\diagnostics.zip
```

画面の案内に従い、12 文字以上のパスワードを 2 回入力します。パスワードは ZIP と別の経路で伝えてください。
展開には AES 対応の ZIP ソフトが必要です。ファイル名は暗号化されず、作業用のログが平文で残る場合があります。

[Native helpers]: https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml
[Sudo for Windows]: https://learn.microsoft.com/ja-jp/windows/advanced-settings/sudo/
[lock]: https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/main/DIAGNOSTICS.md#ロック解除の前後を記録する
[logs]: https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/main/DIAGNOSTICS.md#ログの読み方
[tip]: https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/main/DIAGNOSTICS.md#診断版-mozkey-を導入する
[dev]: https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/main/DIAGNOSTICS.md#開発用の一式を準備する
