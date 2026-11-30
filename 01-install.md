# 1. denpa を Jetson Nano に入れる

2026-11-26 に実機で確認した手順です。公式の JetPack SD イメージから作った Jetson Nano では、
denpa の install.sh がそのままでは通りません。止まる場所は3つあり、どれも denpa 本体ではなく
土台（Docker と カーネル）の問題です。先に土台を整えてから install.sh を実行します。

## 前提（対象機の状態）

- Jetson Nano 4GB Developer Kit、JetPack 4.6.1（L4T 32.7.1）の SD イメージから作成
- 起動メディアは問いません（microSD だけの構成でも、ルートを別ディスクに
  置く構成でも同じです）
- この手順の最後の状態: カーネル 4.9.337-tegra、Docker Engine 20.10.21、Compose v2.24.7、
  denpa のコンテナが起動するところまで

土台を整える手順（OS のアップデート、カーネルの版合わせ、Compose の導入、権限、veth）は
別の手順書に詳しくまとめてあります: 同じ goals フォルダの `jetson-nano-docker-setup.md`。
ここでは流れと、止まる場所だけを書きます。

## 手順

この手順と 02 の手順は、対話式のスクリプト `scripts/install-denpa.sh` が
通して実行します（開始時に必要な情報をまとめて聞き、再起動や再ログインの
後は再実行で続きから進みます）。ただし、このスクリプトは未検証の参考です
（まっさらな状態からの通し実行はまだしていません）。以下は、その内訳と
手作業で行う場合の手順です。

### Jetson Nano作業: 土台を整える（詳細は jetson-nano-docker-setup.md）

1. OS をアップデートする（`sudo apt update && sudo apt upgrade`）。この時点では再起動しない
2. アップデート後に再起動し、動いているカーネルと `/lib/modules` の版が
   揃っていることを確認する。カーネルを microSD から読み、ルートだけ
   別ディスクにある構成では不整合が起きることがあり、その場合は 00 の
   「カーネルの版の不整合を直す」を行う
3. Docker Engine が入っていることを確認する（この実機では 20.10.21 が最初から入っていた）
4. Compose v2 を入れる。公式の単体バイナリ v2.24.7 を、ユーザー用のプラグインとして
   `~/.docker/cli-plugins/docker-compose` に置く（システムへのインストールはしない）
5. 自分のユーザーを docker グループに入れ、`newgrp docker` で今のシェルにも効かせる
6. `sudo modprobe veth` で veth を読み込み、`/etc/modules-load.d/veth.conf` にも書いて
   再起動後に自動で読み込まれるようにする
7. 再起動し、`uname -r` が `4.9.337-tegra` になることを確認する

### Jetson Nano作業: denpa の install.sh を実行する

```bash
curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash
```

install.sh がすること: `~/denpa` に compose.yml を置き、`.env`（エージェントとの合言葉
AGENT_PAIR_TOKEN）を新規に作り、イメージを取得してコンテナを起動する。

### Jetson Nano作業: 起動を確認する

```bash
cd ~/denpa
docker compose ps
```

denpa と tuner-agent が `Up` になれば起動しています。画面は
`http://<このマシンの LAN の IP>:3000` で開きます（localhost では開かないこと。
送信元が Docker のゲートウェイに見えて、アクセス制限に引っかかります）。

## エラーが出たときの切り分け

- install.sh が Compose の確認で止まる（`docker compose version` が通らない）
  → Compose v2 が入っていない。土台の手順4を行う
- install.sh が「Docker に触る権限がありません」で止まる
  → グループ登録が今のシェルに効いていない。`newgrp docker` を行う（土台の手順5）
- コンテナの起動で `failed to add the host (veth...) <=> sandbox (veth...) pair interfaces: operation not supported`
  → veth が読み込まれていない。`lsmod | grep veth` で確認する。`sudo modprobe veth` で
  読めない場合はカーネルの版の不整合が残っている（00 の「カーネルの版の不整合を直す」を参照）

## 次

GPU でエンコードできるようにするには `02-gpu-enable.md` へ進みます。
素の denpa は Jetson の GPU を使えません（対応する GPU の経路が denpa の想定に無いためで、
設定ではどうにもなりません）。
