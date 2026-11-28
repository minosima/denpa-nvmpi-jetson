# 00: 公式 JetPack イメージの初期状態から denpa の土台まで

JetPack 4.6.1（L4T 32.7.1）の SD イメージで起動した直後の状態から、
`01-install.md` に進める状態（Docker と Compose が使える状態）までの手順です。

**検証状態について（正直なところ）**: この文書は、実機で実際に行った作業の記録を
初期状態からの流れに並べ直したものです。まっさらな SD イメージから通しで
再実行しての検証はまだしていません。個別の詰まりどころ（Compose が無い、
権限が効かない、カーネルの版の不整合で veth が作れない）はすべて実機で
遭遇し、対処も確認済みです。

## 前提（記録した実機の状態）

- Jetson Nano 4GB Developer Kit、JetPack 4.6.1 の SD イメージから作成
  （4.6.6 が最終版ですが SD イメージは 4.6.1 が最後です）
- 起動メディアは問いません（microSD だけの構成でも、ルートを別ディスクに
  置く構成でも、この手順の流れは同じです）。ただし、カーネルを microSD から
  読み、ルートだけ別ディスクにある構成では、OS のアップデート後に
  カーネルの版の不整合が起きることがあります。その直し方は手順の流れには
  含めず、後ろの「カーネルの版の不整合を直す」に分けてあります
- 電源モードは 5W に設定済み

## 手順

### Jetson Nano作業: OS をアップデートする

```bash
sudo apt update
sudo apt upgrade
```

アップデート後に再起動し、動いているカーネルと `/lib/modules` の版が
揃っていることを確認します。

```bash
sudo reboot
uname -r
ls /lib/modules
```

`uname -r` の版が `/lib/modules` にあれば揃っています。食い違っている
場合は、先に後ろの「カーネルの版の不整合を直す」を行ってください
（カーネルを microSD から読み、ルートだけ別ディスクにある構成で
起きる症状です。通常の構成では再起動で揃います）。

### Jetson Nano作業: Docker Engine を確認する

この実機では Docker Engine 20.10.21 が最初から入っていました。

```bash
docker --version
```

### Jetson Nano作業: Compose v2 を入れる

`docker compose version` が `docker: 'compose' is not a docker command` になる
場合は Compose v2 が入っていません（denpa の install.sh はここで止まります）。
公式の単体バイナリをユーザー用のプラグインとして置きます。版は Engine 20.10 と
組み合わせて動作確認済みの v2.24.7 です。

```bash
mkdir -p ~/.docker/cli-plugins
curl -fsSL -o ~/.docker/cli-plugins/docker-compose https://github.com/docker/compose/releases/download/v2.24.7/docker-compose-linux-aarch64
chmod +x ~/.docker/cli-plugins/docker-compose
docker compose version
```

### Jetson Nano作業: Docker を触る権限を付ける

グループへの登録はログインし直したシェルから効くので、今開いているシェルでは
`newgrp` でその場で有効にします（denpa の install.sh の権限チェックを通すため）。

```bash
sudo usermod -aG docker nano
newgrp docker
id -nG
```

出力に `docker` が含まれていれば有効です。

### Jetson Nano作業: veth モジュールを読み込む

```bash
sudo modprobe veth
lsmod | grep veth
echo veth | sudo tee /etc/modules-load.d/veth.conf
```

ここまでで土台は完了です。続けて `01-install.md` へ進みます。

## カーネルの版の不整合を直す

この節は、カーネルを microSD から読み、ルートだけ別ディスクにある構成で、
OS のアップデート後にカーネルの版が食い違ったときだけ必要です。通常の
構成（起動とルートが同じディスク）では、アップデート後の再起動で版は
揃うので、この節は要りません。

アップデートはルート側（別ディスク）の `/boot` と `/lib/modules` を新しい
カーネル 4.9.337 に書き換えますが、実際に読み込まれるカーネルは microSD 側の
`/boot` のもので、古い 4.9.253 のまま残ります。動いているカーネルと
`/lib/modules` の版が食い違うとモジュールが読み込めず、Docker の仮想
ネットワーク（veth）が作れません。microSD 側の `/boot` にも新しいカーネルの
ファイルを入れます。

まず、版が食い違っていることを確認します（見るだけ）。

```bash
uname -r
ls /lib/modules
```

`uname -r` が `4.9.253-tegra` で、`/lib/modules` に `4.9.337-tegra` しか
無ければ不整合の状態です。コピー先が本当に microSD 側かを確認します。
デバイスはノード名 `/dev/mmcblk0p1` で指定します（PARTUUID は別ディスク側と
重複しているため、`by-partuuid` では指定しません）。

```bash
sudo mkdir -p /mnt/sdcard
sudo mount /dev/mmcblk0p1 /mnt/sdcard
grep "root=" /mnt/sdcard/boot/extlinux/extlinux.conf
```

`root=` が別ディスク（例: `/dev/sda1`）を指していれば microSD 側です。
コピー元が新しいカーネルかも確認します。

```bash
sudo strings /boot/Image | grep -m1 "Linux version"
```

microSD 側の今のカーネルファイルを、版の分かる名前で退避します。

```bash
sudo cp /mnt/sdcard/boot/Image /mnt/sdcard/boot/Image.4.9.253
sudo cp /mnt/sdcard/boot/initrd /mnt/sdcard/boot/initrd.4.9.253
```

実行中ルートの `/boot` から microSD の `/boot` へコピーします。コピーするのは
`Image`、`initrd`、`/boot` 直下の `.dtb` / `.dtbo` と `dtb` フォルダの中身です。
**`extlinux.conf` はコピーしません。**

```bash
sudo cp /boot/Image /mnt/sdcard/boot/Image
sudo cp /boot/initrd /mnt/sdcard/boot/initrd
sudo cp /boot/*.dtb /boot/*.dtbo /mnt/sdcard/boot/
sudo cp -a /boot/dtb/. /mnt/sdcard/boot/dtb/
sync
ls -la /mnt/sdcard/boot
```

`Image` の大きさがコピー元と一致していることを確認してから、
マウントを外して再起動し、起動後に版を確認します。

```bash
sudo umount /mnt/sdcard
sudo reboot
uname -r
```

`4.9.337-tegra` と出れば揃いました。

## エラーが出たときの切り分け

- `failed to add the host (veth...) <=> sandbox (veth...) pair interfaces: operation not supported`
  veth が読み込まれていません。`lsmod | grep veth` で確認し、読めない場合は
  カーネルの版の不整合に戻ります。カーネルに veth があるかは
  `zgrep -i "CONFIG_VETH" /proc/config.gz` で確認でき、`CONFIG_VETH=m` が
  このカーネルでの結果です
- Docker に触る権限がないというエラー（denpa の install.sh では
  「Docker に触る権限がありません」）: `newgrp docker` まで行います
