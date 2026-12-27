# macOS ゲストでの再起動試験

Apple silicon の Mac で専用の macOS VM を用意し、ゲストの再起動前後で goonmux の保存内容を検査します。起動ツールだけが Objective-C++ で [Apple の Virtualization.framework](https://developer.apple.com/documentation/virtualization/installing-macos-on-a-virtual-machine) を呼び出します。goonmux 本体とゲスト内のテストコードは C++20 です。

## ホスト側

リポジトリのルートに移動して、最初に通常の端末で次を実行します。

```sh
make vm-check
```

仮想化用の権限を持つ実行ファイルをビルドし、署名と [VZVirtualMachine.isSupported](https://developer.apple.com/documentation/virtualization/vzvirtualmachine/issupported) を確認します。false ならここで停止します。OS の取得もディスク作成も行いません。

```sh
make vm-test
make vm
```

- `make vm-test` は同一の起動 ID や既存セッションを除外する判定をテストします。また、ゲストに持ち込むバイナリで通常試験をホスト上で実行します。VM へのログインは不要です。
- `make vm` の初回は Apple から対応する macOS 復元イメージを取得し、専用ディスクにインストールします。ダウンロードは大容量です。手元の復元イメージを使う場合は `make vm IPSW=/absolute/path/Restore.ipsw` を指定してください。
- 専用の `goonmux.vm/` に仮想ハードウェア情報、補助ストレージ、容量64 GiB のスパースディスクを保存します。原則4 vCPU・6 GiB メモリで、復元イメージの最低要件がこれを上回る場合はそちらに合わせます。ホストに空き容量を確保してください。
- 初回起動ではテスト用のローカルユーザーを作成します。ゲスト用ネットワーク機器は構成しません。ホストのホームやプロジェクト全体も共有しません。専用に作成したゲスト用ファイル一式だけを読み取り専用で共有します。

## ゲスト側

ゲストの Finder で「My Shared Files」を開き、`goonmux-check` をダブルクリックします。再起動後も同じ場所から開きます。テスト用バイナリとライブラリは同じ場所に置いてください。共有ボリュームを直接使わない場合は、初回だけゲストのターミナルで次を実行します。

```sh
ditto "/Volumes/My Shared Files" "$HOME/goonmux-kit"
"$HOME/goonmux-kit/goonmux-check"
```

1. `SAVED` が表示されたら、**ゲスト画面内の Apple メニューで「再起動」** を選びます。メニューバーが VM ウィンドウの内側にあることを確認します。
2. ゲストに再ログインして、同じ場所から `goonmux-check` を起動します。コピーを使った場合は `"$HOME/goonmux-kit/goonmux-check"` を実行します。
3. `PASS` が出た場合に限り、ゲスト再起動後の復元を確認できたと判定します。試験を終えるときはゲストの Apple メニューからシステム終了を選びます。

VM ウィンドウの **Restart Guest** も使えます。[停止要求](https://developer.apple.com/documentation/virtualization/vzvirtualmachine/requeststop%28%29)を送り、ゲストの正常終了を受け取ると同じディスクを起動します。タイトルバーが待機表示に変わったら、**ゲスト内の確認ダイアログで「システム終了」** を選びます。正常終了後にランチャーが自動的にゲストを起動します。停止要求が拒否されたとき、または60秒待ってもゲストが終了しないときは、自動での起動を取りやめ、タイトルバーにゲスト内で再起動する手順を表示します。ゲストを強制停止する処理はありません。停止したままならホストで `make vm` を実行します。

判定には `kern.bootsessionuuid` が変化し、復元直前の専用 tmux セッションが存在せず、保存ファイルが再起動をまたいで同一であることが必要です。ウィンドウ2個、ペイン4個、縦横の分割、選択位置、日本語と空白を含む cwd を照合します。テスト用プロセスは新しい起動 ID を記録します。もう一度 prepare しても重複起動せず、ペインの PID が維持されることも検査します。OS 再起動をまたぐ PID の一致・不一致は合否に使いません。

ゲスト内の `~/Library/Application Support/goonmux-reboot-test/` に before/after の起動 ID、PID、JSON を残します。合格後にゲストを改めて起動すると、同じユーザーで次の試験を開始できます。2回目からは同じフォルダの `run-2/`、`run-3/` へ順に保存します。`SAVED` と `PASS` に続く `Evidence` のパスが同じことを確認してください。未完了の試験があれば、その記録を引き継ぎます。同じ起動 ID での再実行は合格に数えません。`make clean` はホストの仮想ディスクを削除しません。

通常の実 tmux 統合試験もゲストで実行できます。コピーを作成していない場合は `cd "/Volumes/My Shared Files"` を使います。

```sh
cd "$HOME/goonmux-kit"
PATH="$PWD:$PATH" TERMINFO=/usr/share/terminfo ./build/goonmux-tests integration
```

この試験だけではホスト Mac の再起動や Ghostty の GUI 互換性は確認できません。
