# このフォークについて

このリポジトリは [System Informer](https://github.com/winsiderss/systeminformer)（Winsider Seminars & Solutions, Inc.）の**非公式フォーク**です。本家の配布物とは別物で、本家のサポート対象外です。このフォークでの不具合は本家に報告しないでください。

ライセンスは本家と同じ MIT です（[LICENSE.txt](LICENSE.txt)）。

## 追加した機能

### Apps タブ

タスクマネージャーの「プロセス」タブに近い形で、プロセスをアプリ単位にまとめて表示するタブです。

- 「Apps」「Background processes」「Windows processes」の 3 つに分類し、同じ実行ファイルのプロセスを 1 つのグループにまとめます。
- グループごとに次の値を合計して表示します。
  - Private WS（物理メモリ）、Working set、Private bytes
  - CPU、I/O
  - GPU 使用率、GPU dedicated（VRAM）、GPU shared（初期状態では非表示）
- 列の見出しには、システム全体の値（CPU 使用率、メモリ使用量、VRAM の使用量と容量など）を表示します。
- 右クリックメニューから、グループ内の全プロセスの終了、プロセスタブへの移動、ファイルの場所を開く操作ができます。
- GPU と VRAM の値は ExtendedTools プラグインから取得します。このプラグインが無効だと、その列は空欄になります。

### System Information の GPU グラフに VRAM の線を追加

- GPU（全体）と GPU ごと（GPU 0、GPU 1 など）のグラフで、使用率の塗りに VRAM 使用率（使用量 ÷ 容量）を茶色の線で重ねて表示します。VRAM のない GPU では、共有 GPU メモリの使用率を表示します。
- 左のパネルにある VRAM の数字も同じ色にし、グラフにマウスを乗せたときの表示にも VRAM 使用量を加えました。
- グラフ部品（phlib）の `PH_GRAPH_OVERLAY_LINE_2` は本家では定義だけで描画されていなかったので、2 本目の線を積み上げずに重ねて描く処理を実装しました。

### System Information の小型化とコンパクトモード

- グラフ一覧の画面は、各グラフのタイトルが入る大きさまで縮められます。グラフをクリックして詳細画面に入ると必要な大きさまで自動で広がり、一覧に戻ると元の大きさに戻ります。
- グラフを右クリックして「Compact mode (always on top)」を選ぶと、タイトルバーのない、常に手前に表示される小さな窓になります。
  - グラフをドラッグすると移動し、窓の端をドラッグするとサイズを変えられます。
  - ダブルクリックするか F11 を押すと、通常の窓に戻ります。

## 修正した不具合

- コマンドラインが極端に長いプロセスがあると、Apps タブでグループを展開したときに画面が固まる問題を修正しました。
- 表示専用の仮想ディスプレイ（Meta Virtual Monitor などの IddCx アダプタ）が、描画を担当する GPU と同じ VRAM 容量を報告するため、GPU 全体の VRAM 容量が二重に数えられていた問題を修正しました（ExtendedTools）。

## 削除したもの

- **テレメトリー**：起動時のカーネルサポート確認で、ビルドとプラットフォームの情報を `systeminformer.io` に送る処理を削除しました。ClientId（利用者ごとの ID）も生成しません。
- **Updater プラグイン**：自動更新はしません。更新するときは、本家の変更を取り込んでからビルドし直してください。
- **OnlineChecks プラグイン**：VirusTotal などへファイルを送る機能です。

古い DLL が残っていても読み込まないよう、本体側でもこの 2 つのプラグインをブロックしています。

## ビルドと導入

Visual Studio 2022（または Build Tools）が必要です。リポジトリのルートで PowerShell から実行します。

```powershell
# 本体・SDK・全プラグインをビルドして C:\Program Files\SystemInformer-Fork にコピーする
.\build\deploy_fork.ps1 -BuildAll

# ビルド済みのものをコピーするだけ
.\build\deploy_fork.ps1

# 本体だけビルドしてコピーし、起動する
.\build\deploy_fork.ps1 -Build -Launch
```

- コピーの工程だけ UAC で管理者に昇格します（ビルドは通常の権限で行います）。
- コピー先で起動中のフォーク版は停止してから上書きし、コピーが終わると再起動します。本家（`C:\Program Files\SystemInformer`）には触れません。
- コピー先を変えるときは `-Destination "C:\Program Files\別のフォルダ"` を指定します。

### Ctrl+Shift+Esc でフォーク版を開く

1. 上の手順で `C:\Program Files\SystemInformer-Fork` に導入します。
2. そこにある `SystemInformer.exe` を管理者として起動します。
3. Options → General の「Make default...」を押します。

`Program Files` の外にある実行ファイルで設定しようとすると、安全でない場所だという警告が出ます。ビルド先（`bin\Release64`）からではなく、導入先から設定してください。

## 本家の更新を取り込む

```powershell
git fetch upstream
git merge upstream/master
```

README.md への変更は冒頭の数行だけにしてあるので、本家の README が更新されても衝突は起きにくくなっています。
