# goonmux

goonmux は、どの端末からでも同じ開発環境に戻るための独立した C++20 製 CLI です。Ghostty やターミナル.app の設定変更、プラグイン、自動起動の登録は不要です。現行版のセッション管理には tmux を使います。

**開発版です。** Ghostty とターミナル.app から同じペインに同時接続し、日本語入力とサイズ変更の反映を確認しました。macOS ゲストの再起動後には、保存した配置と登録したテスト処理を復元できました。初めは一時的な作業環境で試してください。

## ビルド

C++20 コンパイラ、Make、pkg-config、simdjson、tmux 3.3 以降を想定しています。macOS では Xcode Command Line Tools を用意し、依存ツールがなければ Homebrew で導入します。

```sh
brew install pkgconf simdjson tmux
make -j4
make test
```

SSH 機能とそのテストには手元の OpenSSH クライアント（`/usr/bin/ssh`）を使います。Linux 向けには OpenSSL の開発用ファイルと libutil も必要です。Linux での動作は未検証です。

## 最初の接続

tmux の外で、ビルドしたディレクトリから実行します。

```sh
export GOONMUX_HOME="$(mktemp -d)"
echo "$GOONMUX_HOME"
./goonmux status
./goonmux
```

1. 初回は現在地にシェルが開きます。`Ctrl-b` を押して離し、`%` で左右分割、`"` で上下分割、`c` で新規ウィンドウを作れます。
2. `Ctrl-b` の後に `d` を押して切断します。同じ `GOONMUX_HOME` で再び `./goonmux` を実行すると、生きているセッションに接続します。別端末で試す場合も、先ほど表示したディレクトリを指定してください。
3. `open` の間に起動した watcher は切断後も約30秒ごとに保存を試みます。重要な変更後は `./goonmux save` で手動保存できます。変更がなければファイルは更新しません。
4. サーバー終了後の `./goonmux` は、保存済みのウィンドウ、分割、作業場所、選択位置を新しいプロセスで復元します。`./goonmux prepare` は接続と watcher 起動を省きます。新規復元時のプロセス設定は適用されます。

普段の保存先は `~/.local/state/goonmux` です。`GOONMUX_HOME` には自分だけが管理するディレクトリを使い、権限を 0700 にします。専用ソケットを使うため通常の `tmux ls` には表示されません。接続中に `TMUX_TMPDIR` を変更しないでください。

### 2つの端末で同期を試す

Ghostty とターミナル.app など、2つの端末で同じプロジェクトのルートを開き、それぞれ tmux の外から `make terminal-test` を実行します。両方に同じ PID と `Clients: 2` が出ます。片方で「日本語」と入力して Enter を押すと、両方のカウンターが増えます。ペインの幅が狭い方では行の右端が隠れることがあります。

テストは `build/terminal-test-state/` に専用の設定と保存データを作ります。どちらかで `q` と Enter を押すか、開始から5分経つと終了します。普段のワークスペースと端末の設定は変更しません。

## SSH で接続する

**goonmux は手元にだけ入れます。** 接続先で通常の tmux を使っていれば、あとから作ったセッションも追跡できます。手元の goonmux のペイン内で実行してください。

```sh
./goonmux ssh alice@lab
```

初回の接続先はホスト名か OpenSSH の別名で指定します。`processes.json` は不要です。

| 接続先の状態 | 動作 |
| --- | --- |
| 前回使った tmux セッションが残っている | 改名されていてもそのセッションに戻る |
| 前回の記録がなく、セッションが1つ | 自動で接続する |
| 候補が複数ある、または前回のセッションが消えて別の候補がある | 番号で選ぶ。`n` で新規作成、Enter でシェルを開く |
| セッションがない | 作成するか確認する。`y` で作成、Enter でシェルを開く |
| tmux が見つからない | シェルを開く。実行中の処理を引き継ぐには接続先で tmux が必要 |

### 手元の電源が切れたら

例えば初回に Enter でシェルを開き、そこで `tmux new-session -s train` を実行して計算を始めます。手元の電源が切れても、接続先で tmux と計算が動き続けていれば、**同じ保存先で `./goonmux` を開く**と、元のペインから計算の最新画面に戻れます。起動時にセッション名を指定し直す必要はありません。

- 保存先は既定の `~/.local/state/goonmux` など、再起動後にも残る場所を使います。OS ログイン時の自動起動は登録しません。
- 接続に成功したペインは手元の tmux を作り直すときに自動で SSH を起動します。OpenSSH が求める認証やホスト鍵の確認は通常どおりです。すでに動いているペインでは二重起動しません。
- 接続中はリモートで一時的なシェル処理を実行し、約1秒ごとにその端末が使う tmux のセッションを調べます。既定の tmux ソケットが対象です。切り替え直後に電源が切れると、直前の記録が使われる場合があります。接続先にファイルや常駐サービスを追加しません。
- 通信が切れて `Reconnect` が出た場合は `y` と Enter で再試行します。認証失敗でも出るため、直前のエラーを確認してください。正常なログアウトやデタッチでは再試行しません。

### 接続方法を選ぶ

| 目的 | 手元のペインで実行するコマンド |
| --- | --- |
| tmux を自動追跡する | `./goonmux ssh alice@lab` |
| リモートコマンドを送らずにログインする | `./goonmux ssh alice@lab --plain` |
| 既存の tmux セッション名に固定する | `./goonmux ssh alice@lab --session dev` |
| 同じペインで再度接続する | `./goonmux run` |
| 登録と追跡記録を外す | `./goonmux unbind` |

`--plain` と `--session` は復元時に接続の確認を待ちます。従来の通常ログインの登録はそのまま使えます。同じペインで再び `./goonmux ssh alice@lab` を実行すると追跡を有効にできます。別の接続先や方式に変える場合は先に登録を外してください。

`ssh` は接続前に接続先を `workspace.json` に保存します。追跡記録は保存先の `ssh-*.session` に分けて保存します。ポート、鍵、踏み台は OpenSSH の設定を使います。ユーザー名とホスト名はそれぞれ英数字で始まり、英数字と `_`、`.`、`-` で128文字以内です。IPv6 アドレスなどは SSH の別名を使ってください。`--session` に指定する名前にはさらに `.` が使えません。自動追跡では名前を入力する必要がありません。

## 開発プロセスを再開する

1. 保存先に `processes.json` を作り、所有者だけが読み書きできる 0600 にします。以下は設定例です。ディレクトリ、実行ファイル、ログ、接続先は自分の環境に合わせてください。認証情報を引数に含めないでください。

```json
{
  "version": 1,
  "processes": {
    "logs": {
      "cwd": "/path/to/project",
      "executable": "/usr/bin/tail",
      "argv": ["-f", "app.log"],
      "mode": "auto",
      "read_only": true
    },
    "review": {
      "cwd": "/path/to/project",
      "executable": "/opt/homebrew/bin/codex",
      "argv": ["resume", "{resume_id}"],
      "mode": "confirm"
    },
    "remote": {
      "cwd": "/path/to/project",
      "ssh": "alice@lab",
      "mode": "confirm"
    }
  }
}
```

2. 対象の goonmux ペインのシェルで、そのペインに対応するコマンドを **1つ** 実行します。現在地が変わった場合は `./goonmux` を実行ファイルの絶対パスに置き換えます。

```sh
./goonmux bind logs
./goonmux bind review --resume-id SESSION_ID
./goonmux bind remote --resume-id dev
```

3. `bind` は登録して保存します。今すぐ起動するには同じペインで `./goonmux run`、登録を外すには `./goonmux unbind` を実行します。1つの設定 ID を複数ペインへ同時登録することはできません。

| mode | サーバーが消えた後の新規復元 |
| --- | --- |
| `manual` または省略 | シェルを開き、`goonmux run` を待つ |
| `confirm` | そのペインで起動を確認する。Enter、n、Ctrl+C で取り消す |
| `auto` | `read_only: true` のときだけ確認せずに起動する |

`read_only` は利用者の申告です。書き込みをシステムが制限する機能はありません。省略時は前回の処理結果が不明なため、手動起動を含めて確認します。既存セッションへの再接続では何も起動し直しません。起動に失敗した場合や確認を取り消した場合はシェルに戻ります。

`ssh` を指定した設定では、`./goonmux bind remote` で通常のログイン、`./goonmux bind remote --resume-id dev` でリモート tmux への接続を登録します。自動追跡を使うには `"track_tmux": true` を追加し、`--resume-id` を省きます。設定 ID で登録する場合は上の起動モードと確認規則に従います。`cwd` は手元の作業場所です。専用の OpenSSH 設定を使う場合は `ssh_config` に信頼できる設定ファイルの絶対パスを指定できます。`workspace.json` には設定 ID と、指定した場合のみリモートのセッション名を保存します。

`executable` と `argv` を使う従来の設定も引き続き利用できます。この形式では SSH を指定しても再接続の確認は出ません。`{resume_id}` は単独の引数として1個だけ指定できます。対応する ID は `bind` で渡します。設定 ID と再開 ID は英数字で始め、英数字と `_`、`.`、`-` のみで128文字以内にします。AI CLI は [Codex の再開コマンド](https://developers.openai.com/codex/cli/reference/#codex-resume) を利用する例です。

## 復元できないものと障害時の確認

- OS 再起動後に元の PID、メモリ、未保存の編集、スクロール履歴、Ghostty のタブは戻りません。計算の続きにはアプリ側のチェックポイントが必要です。
- `status` で tmux の接続エラーが出たら、作成時と同じユーザー、同じ `TMUX_TMPDIR`、ソケットに接続できる端末で再確認してください。セッションの有無が分からない間は新規復元を開始しません。
- 見つからない作業場所はホームに退避し、元のパスを保持します。登録した処理の `cwd` がなければ、その処理は起動しません。
- `workspace.json` が破損していると、保存と新規復元を停止します。自動保存のエラーは `watch.log` に残ります。元ファイルを保全し、`workspace.json.bak` に前世代の保存があるか確認してください。復旧を試すときは別の非公開ディレクトリにバックアップを `workspace.json` としてコピーしてください。プロセス登録がある場合は `processes.json` の内容と起動設定も確認してください。

[設計](DESIGN.md) · [開発とテスト](CONTRIBUTING.md) · [課題一覧](https://github.com/i-Qbu/goonmux/issues) · [ライセンス](#ライセンス)

## macOS の再起動試験

Apple silicon の Mac では `make vm-check` で標準の仮想化機能が使えるか確認できます。ゲストだけを再起動する手順は [macOS VM 試験](tests/macos/README.md) を参照してください。

## ライセンス

Copyright © 2026 goonmux contributors

goonmux は [GNU Affero General Public License バージョン3](LICENSE)（`AGPL-3.0-only`）の下で提供します。適用するのはバージョン3のみです。

実行ファイルを配布する場合は、第6条に従ってその版に対応するソースコードを入手できるようにしてください。改変版をネットワーク経由で利用者が対話的に操作できるようにする場合は、第13条に従い、その利用者が改変版の対応するソースコードを無償で取得できる方法をわかりやすく提示してください。

[goonmux のソースコード](https://github.com/i-Qbu/goonmux) は GitHub で公開しています。tmux、OpenSSH、simdjson、OpenSSL などの外部ソフトウェアには、それぞれのライセンスが適用されます。
