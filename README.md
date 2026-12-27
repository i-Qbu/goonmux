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

**goonmux は手元にだけ入れます。** goonmux のペイン内で、目的に合うコマンドを1つ実行してください。`lab` は接続先のホスト名や SSH の別名です。`processes.json` は不要です。

| 目的 | 手元で実行するコマンド | 接続先で必要なもの |
| --- | --- | --- |
| ログインする | `./goonmux ssh alice@lab` | SSH でログインできること |
| 切断前の作業に戻る | `./goonmux ssh alice@lab --session dev` | SSH と、実行中の tmux セッション `dev` |

通常の SSH では再接続のたびに新しいシェルが開きます。作業を残したい場合は、あらかじめ接続先で `tmux new-session -d -s dev` を実行し、`--session dev` でその中に入って作業します。名前が完全に一致するセッションがなければ接続を終了します。接続先の再起動などで失われたプロセスは復元できません。

- **通信が切れたとき**　`Reconnect` の確認で `y` と Enter を押すと同じ接続先に戻ります。Enter のみ、`n`、Ctrl+C で中止します。認証失敗でも同じ確認が出るため、直前の SSH のエラーを確認してください。通常のログアウトやリモート tmux のデタッチでは再試行しません。
- **手元の端末を閉じたとき**　同じ保存先で `./goonmux` を開きます。手元の tmux が生きていれば SSH を二重に起動しません。手元の tmux が終了していた場合は、復元したペインで接続先を確認してから `y` と Enter で接続します。再起動をまたぐには一時ディレクトリを避け、永続的な保存先を使います。
- **再度つなぐとき**　同じペインで `./goonmux run` を実行します。接続先を変えるときは先に `./goonmux unbind` で登録を外してください。`ssh` は接続前に接続先とセッション名を `workspace.json` に保存するため、接続に失敗した場合も登録は残ります。

ポート、鍵、踏み台などは普段の OpenSSH の設定を使います。ユーザー名とホスト名はそれぞれ英数字で始まり、英数字と `_`、`.`、`-` で128文字以内です。IPv6 アドレスなどは SSH の別名を使ってください。セッション名には同じ制限があり、さらに `.` は使えません。接続先を保存ファイルに書きたくない場合は、次の `remote` のように設定 ID で登録します。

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

`ssh` を指定した設定では、`./goonmux bind remote` で通常のログイン、`./goonmux bind remote --resume-id dev` でリモート tmux への接続を登録します。`cwd` は手元の作業場所です。専用の OpenSSH 設定を使う場合は `ssh_config` に信頼できる設定ファイルの絶対パスを指定できます。`workspace.json` には設定 ID と、指定した場合のみリモートのセッション名を保存します。

`executable` と `argv` を使う従来の設定も引き続き利用できます。この形式では SSH を指定しても再接続の確認は出ません。`{resume_id}` は単独の引数として1個だけ指定できます。対応する ID は `bind` で渡します。設定 ID と再開 ID は英数字で始め、英数字と `_`、`.`、`-` のみで128文字以内にします。AI CLI は [Codex の再開コマンド](https://developers.openai.com/codex/cli/reference/#codex-resume) を利用する例です。

## 復元できないものと障害時の確認

- OS 再起動後に元の PID、メモリ、未保存の編集、スクロール履歴、Ghostty のタブは戻りません。計算の続きにはアプリ側のチェックポイントが必要です。
- `status` で tmux の接続エラーが出たら、作成時と同じユーザー、同じ `TMUX_TMPDIR`、ソケットに接続できる端末で再確認してください。セッションの有無が分からない間は新規復元を開始しません。
- 見つからない作業場所はホームに退避し、元のパスを保持します。登録した処理の `cwd` がなければ、その処理は起動しません。
- `workspace.json` が破損していると、保存と新規復元を停止します。自動保存のエラーは `watch.log` に残ります。元ファイルを保全し、`workspace.json.bak` に前世代の保存があるか確認してください。復旧を試すときは別の非公開ディレクトリにバックアップを `workspace.json` としてコピーしてください。プロセス登録がある場合は `processes.json` の内容と起動設定も確認してください。

[設計](DESIGN.md) · [開発とテスト](CONTRIBUTING.md) · [課題一覧](https://github.com/i-Qbu/goonmux/issues)

## macOS の再起動試験

Apple silicon の Mac では `make vm-check` で標準の仮想化機能が使えるか確認できます。ゲストだけを再起動する手順は [macOS VM 試験](tests/macos/README.md) を参照してください。
