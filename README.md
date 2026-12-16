# Mozkey の入力トラブルを記録する

Windows のロック解除後に「A」から「あ」に切り替わらない、または入力欄にカーソルがあるのに IME に「×」が出る症状を調べます。

ref) [Mozkey #472](https://github.com/koyasi777/mozkey/issues/472)

## 準備

1. [Native helpers](https://github.com/TakumiOkayasu/mozkey-diagnostics/actions/workflows/native-helpers.yml)
  で成功した実行を開き、`mozkey-diagnostics-<コミットSHA>` をダウンロードして、新しいフォルダーにすべて展開します。
2. 展開先で PowerShell 7 以降を開きます。ETW イベントも記録する場合は、管理者として開いてください。

## ロック解除の前後を比べる

対象アプリと PowerShell を並べます。対象アプリで Mozkey を選び、個人情報を含まない空の入力欄を用意してください。パスワード欄や PIN 欄は使わないでください。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1
```

1. 症状の番号を入力して Enter を押し、5秒以内に入力欄にカーソルを置きます。`1` を選んだ場合は IME を「A」にします。
   症状 `1` では、操作の案内が出た後に最初に押したキーのコードを記録します。
2. 案内が出たら `Win+L` でロックし、解除します。**解除後は次の案内が出るまで、キーやマウスに触れないでください。**
3. 入力欄に戻るよう案内が出た場合だけ、10秒以内にロック前と同じ空の入力欄をクリックします。
   文字を入力せず、次の案内を待ってください。

| # | 選んだ症状 | 案内が出たら |
| :---: | --- | --- |
| `1` | 「A」→「あ」に切り替わらない | 左 Alt を押したまま「~」のキー (US 配列で 1 の左) を Shift なしで1回押し、両方を離します。 |
| `2` | IME に「×」が出る | 何も操作せず、「×」が出るか確認します。 |

案内した操作以外のキーは押さず、IME の表示を確認してください。10秒後にログを自動保存します。
IME の表示は自動で記録できないため、保存が終わったら、操作中の表示をメモしてください。
同じ入力先を確認できなかった場合は、`timeline.csv` の `target.unavailable` 行に理由が残ります。

## 症状が出るまで待つ

発生のタイミングが分からない場合は、展開先の PowerShell で次を実行します。

```powershell
pwsh -NoProfile -ExecutionPolicy Bypass -File .\Collect-MozkeyTrace.ps1 -Action Watch -SnapshotsOnly
```

「待機を開始しました」と表示されたら、PowerShell を開いたまま作業します。

症状が出たら、その入力欄で **`Ctrl+Shift+F9`** を押してください。
入力先の状態を保存して終了します。

症状を記録せずに終了するには `Ctrl+Shift+F11` を押します。

## ログを確認する

画面に表示された `captures\capture-*` フォルダーを開きます。

- ロック解除前後の変化は `timeline.csv` で確認できます。
- 症状 `1` では `toggle.down` (押したとき) と `toggle.up` (離したとき) の行を見ます。
  `details` に仮想キーコード `vk`、スキャンコード `scan`、フラグ `flags` が残ります。
  例えば左 Alt の押下は `vk=0x12 scan=0x38 flags=0x00` です。
  両方のコードが想定と違っても、最初の1操作分 (最大2キー) を記録します。
  キーの行がなくても操作前後の比較は続きます。
- `Ctrl+Shift+F9` を押したときの記録は `marks-*.json` にあります。

`events.etl` は端末内に保管し、**共有しないでください。**

[ログの読み方・その他の記録方法・診断版のビルド手順](https://github.com/TakumiOkayasu/mozkey-diagnostics/blob/main/DIAGNOSTICS.md)
