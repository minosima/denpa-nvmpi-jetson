# 簡易作業手順

作業の流れとコマンドだけを抜き出した手順です。まずこの流れで進めて、
理由や詳しい中身が知りたいとき、うまく進まないときは、各ステップの
「参照」先（00〜03 の該当する節）を読んでください。

対象は Jetson Nano 4GB（JetPack 4.6.1 の SD イメージ）で、作業はすべて
Jetson Nano 上で行います。キットは `~/denpa-nvmpi/kit/` に置いてある前提です。

起動メディアは問いません。microSD だけの構成でも、ルートを別ディスクに
置く構成でも、この流れは同じです。ただし、カーネルを microSD から読み、
ルートだけ別ディスクにある構成では、OS のアップデート後にカーネルの版の
不整合が起きることがあります。その直し方はこの手順には含めていません。
症状が出たときだけ、`00-from-jetpack.md` の「カーネルの版の不整合を直す」を
参照してください。

> 検証状態は 00 と同じです。個別の詰まりどころと対処はすべて実機で確認済み
> ですが、まっさらな SD イメージからの通し検証はまだしていません。

## 流れは2つ

- **初回構築**（A1〜A14）: 土台 → denpa 導入 → GPU 化 → 本番切り替え
- **更新**（B1〜B6）: denpa の版を上げるとき

どちらも対話式のスクリプトがあります。開始時に必要な情報（版・LAN の
IP アドレスなど）をまとめて聞き、済んだ段階は記録して再実行で続きから
進みます。以下の手順は、その内訳と手作業で行う場合のものです。

- 初回構築: `scripts/install-denpa.sh`（素材の組み立てで libnvmpi が
  必要になったら、案内に従って `scripts/build-libnvmpi.sh` を実行し、
  その後 install-denpa.sh に戻ります）。未検証の参考です
- 更新: `scripts/update-denpa.sh`（2026-11-30 に本番更新で確認済み）

---

## 初回構築

### A1. Jetson Nano作業: OS をアップデートする

```bash
sudo apt update
sudo apt upgrade
```

参照: `00-from-jetpack.md` の「OS をアップデートする」

### A2. Jetson Nano作業: Docker Engine を確認する

```bash
docker --version
```

参照: `00-from-jetpack.md` の「Docker Engine を確認する」

### A3. Jetson Nano作業: Compose v2 を入れる

`docker compose version` が通らない場合だけ行います。

```bash
mkdir -p ~/.docker/cli-plugins
curl -fsSL -o ~/.docker/cli-plugins/docker-compose https://github.com/docker/compose/releases/download/v2.24.7/docker-compose-linux-aarch64
chmod +x ~/.docker/cli-plugins/docker-compose
docker compose version
```

参照: `00-from-jetpack.md` の「Compose v2 を入れる」

### A4. Jetson Nano作業: Docker を触る権限を付ける

```bash
sudo usermod -aG docker nano
newgrp docker
id -nG
```

完了の目印: 出力に `docker` が含まれている。

参照: `00-from-jetpack.md` の「Docker を触る権限を付ける」

### A5. Jetson Nano作業: veth モジュールを読み込む

```bash
sudo modprobe veth
lsmod | grep veth
echo veth | sudo tee /etc/modules-load.d/veth.conf
```

参照: `00-from-jetpack.md` の「veth モジュールを読み込む」

### A6. Jetson Nano作業: denpa を入れる

```bash
curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash
```

参照: `01-install.md` の「denpa の install.sh を実行する」

### A7. Jetson Nano作業: 起動を確認する

```bash
cd ~/denpa
docker compose ps
```

完了の目印: denpa と tuner-agent が `Up`。画面は
`http://<LAN の IP>:3000` で開きます（localhost では開きません）。

参照: `01-install.md` の「起動を確認する」

### A8. Jetson Nano作業: GPU 化の素材を用意する（初回だけ）

コマンドではなく材料作りです。詰まったら参照先の各節をそのまま
なぞってください。

- libnvmpi を**ホストで**ビルドする（jocover/jetson-ffmpeg の手順。
  コンテナ内では作らない）。成果物は `~/jetson-ffmpeg/install/`
- `~/denpa-nvmpi/full/nvmpi-prebuilt/` にまとめる
  （`include/nvmpi.h`、`lib/libnvmpi.so.1.0.0` と symlink、
  `lib/pkgconfig/nvmpi.pc` は `prefix=/opt/nvmpi`）
- リンク時用に `~/denpa-nvmpi/full/tegra-link/` を組む
  （`tegra`・`tegra-egl`・`egl` の3フォルダ。libv4l2 の symlink の直しあり）
- 実行時用に `~/denpa-nvmpi/app-image/tegra-runtime/` を組む
  （libv4l の nvargus の symlink を外すなど）
- CUDA 用に `~/denpa-nvmpi/full/cuda-toolkit/` と `~/denpa-nvmpi/full/gcc7/` を組む
  （nvcc がコンテナの新しいコンパイラを使えないための同梱。2026-11-29 追加）
- キット一式を `~/denpa-nvmpi/kit/` に置く

参照: `02-gpu-enable.md` の「初回だけ: 素材を用意する」の各節

### A9. Jetson Nano作業: 自前イメージを作る

```bash
~/denpa-nvmpi/kit/scripts/build-images.sh 2.61.0
```

引数は denpa の版（`v` は付けません）。所要は約45分〜1時間で、
大半は ffmpeg のビルド待ちです。本番には触りません。

参照: `02-gpu-enable.md` の「イメージを作る」

### A10. Jetson Nano作業: ffmpeg イメージを確かめる

docker build の中では確かめられないので、デバイスを渡したコンテナで見ます。

```bash
docker run --rm --device /dev/nvmap --device /dev/nvhost-msenc \
  -v ~/denpa-nvmpi/kit/scripts/verify-ffmpeg-image.sh:/verify.sh:ro \
  denpa-ffmpeg-nvmpi:2.61.0 bash /verify.sh
```

完了の目印: `h264_nvmpi` と `hevc_nvmpi` が表示され、ldd の不足が無い。

参照: `02-gpu-enable.md` の「ffmpeg イメージを確かめる」

### A11. Jetson Nano作業: 検証用スタックで denpa ごと確かめる

`docker/compose.verify.yml` を `~/denpa-nvmpi/stack/compose.yml` に置き、
image のタグを作った版に合わせてから起動します（ポート3001、本番と別です）。

```bash
cd ~/denpa-nvmpi/stack
docker compose up -d
docker logs denpa-nvmpi-denpa-1 | grep hwenc
```

完了の目印: 「[hwenc] デバイスが 1 個見つかり、1 個で GPU エンコードできます」
と出て、`http://<LAN の IP>:3001/settings/recording` に
「nvmap (Jetson): Jetson (nvmpi): H.265 / H.264」と表示される。
確認が済んだら止めます（ボリュームは残ります）。

```bash
docker compose down
```

参照: `02-gpu-enable.md` の「検証用スタックで denpa ごと確かめる」

### A12. Jetson Nano作業: 本番のバックアップを取る

本番のボリューム3つ（denpa_denpa-data、denpa_denpa-recorded、
denpa_denpa-library）と現在の `~/denpa/compose.override.yml` を
`~/denpa-nvmpi/backup/` にコピーします。

参照: `02-gpu-enable.md` の「バックアップを取る」

### A13. Jetson Nano作業: 本番を自前イメージに切り替える

`docker/compose.override.prod.yml` を `~/denpa/compose.override.yml` に
コピーし、image のタグを作った版に合わせます。

```bash
cd ~/denpa
docker compose config | grep -A12 "denpa:"
docker compose up -d denpa
docker logs denpa-denpa-1 | grep hwenc
curl -s -o /dev/null -w "%{http_code}\n" http://<LAN の IP>:3000/api/health
```

完了の目印: health が `200` で、hwenc のログが出ている。
戻し方: override の `image:` と `devices:` と `volumes:` を消して
`docker compose up -d denpa` を実行すると公式イメージに戻ります。

参照: `02-gpu-enable.md` の「本番に切り替える」

### A14. Jetson Nano作業: GPU で処理されることを見る

ライブ視聴と、録画または変換を1本ずつ試します。ライブの再生中に
次のコマンドで、引数に `h264_nvmpi` / `hevc_nvmpi` があるかを見ます。

```bash
pgrep -af ffmpeg
```

参照: `02-gpu-enable.md` の「参考データ: ライブ視聴時の負荷（実測）」

---

## 更新

### B1. Jetson Nano作業: 公式の更新を入れる

```bash
curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash
```

途中で「pull access denied for denpa-nvmpi」と出て止まるのが正常です
（自前イメージは手元にしか無いため。本番のコンテナは止まりません）。

参照: `03-update.md` の「公式の更新を入れる」

### B2. Jetson Nano作業: エージェントだけ pull して仕上げる

```bash
cd ~/denpa
docker compose pull tuner-agent
docker compose up -d
```

この時点では本番の denpa は自前イメージのまま動き続けます。

参照: `03-update.md` の「公式の更新を入れる」

### B3. Jetson Nano作業: 新しい版の自前イメージを作る

```bash
~/denpa-nvmpi/kit/scripts/build-images.sh <新しい版>
```

参照: `03-update.md` の「新しい版の自前イメージを作る」

### B4. Jetson Nano作業: 検証用スタックで確かめる

`~/denpa-nvmpi/stack/compose.yml` の image を `denpa-nvmpi:<新しい版>` に
書き換えて、A11 と同じ確認をします。済んだら `docker compose down` で
止めます。

参照: `03-update.md` の「検証用スタックで確かめる」

### B5. Jetson Nano作業: 本番のバックアップを取る（必須）

A12 と同じバックアップを取ります。新しい版は DB のマイグレーションを
足すことがあり、適用後の DB では前の版が起動できなくなるため、
戻すときにボリュームの復元が要ります。

参照: `03-update.md` の「本番を切り替える」

### B6. Jetson Nano作業: 本番を切り替える

`~/denpa/compose.override.yml` の image のタグを新しい版に書き換えます。

```bash
cd ~/denpa
docker compose up -d denpa
docker logs denpa-denpa-1 | grep hwenc
curl -s -o /dev/null -w "%{http_code}\n" http://<LAN の IP>:3000/api/health
```

完了の目印と戻し方は A13 と同じです（戻すときはタグを前の版に戻します）。

> 注意: エージェントは 2.75.0 に固定し、`--instance` を差し込むラッパー
> （asicen-child-wrap）と併用します。v2.63.0 以降のエージェントは、そのまま
> では PX-W3U2 を開けません。参照: `03-update.md` の
> 「エージェントの版に注意」

参照: `03-update.md` の「本番を切り替える」

---

## うまく進まないときの早見表

| 症状 | 見る場所 |
|---|---|
| install.sh が Compose の確認で止まる | A3（Compose v2 が無い） |
| 「Docker に触る権限がありません」で止まる | A4（`newgrp docker`） |
| コンテナ起動で veth の pair が作れない（operation not supported） | A5（veth)、それでも駄目ならカーネルの版の不整合（`00-from-jetpack.md` の「カーネルの版の不整合を直す」） |
| 更新の install.sh が pull で止まる | 異常ではない。B2 へ進む |
| ライブだけ映らない（録画は映る） | `02-gpu-enable.md` の「ラッパー (ffmpeg-tee)」の節 |
| 起動時チェックでエンコーダが使えない（error -2） | NVENC ファームウェアのマウント。`02-gpu-enable.md` の「本番に切り替える」 |
| 選局できない | エージェントの版。`03-update.md` の「エージェントの版に注意」 |
| 更新でパッチが当たらない | `03-update.md` の「パッチが当たらないとき」 |
| 540p の H.265 が GPU でできない | 幅 714〜720 の制限。`02-gpu-enable.md` の「既知の制限」 |
