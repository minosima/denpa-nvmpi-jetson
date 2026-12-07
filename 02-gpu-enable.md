# 2. GPU（nvmpi）でエンコードできるようにする

denpa の標準イメージには Jetson の GPU エンコーダ（NVENC 相当のブロックを FFmpeg から
使う仕組み）が入っていません。この手順では、denpa の ffmpeg とアプリに nvmpi を足した
自前イメージ `denpa-nvmpi:<版>` を作り、本番をそれに切り替えます。

作るものは3つのイメージです。

- `denpa-ffmpeg-nvmpi:<版>` — denpa の ffmpeg 段に nvmpi を足したもの
- `denpa-app-nvmpi:<版>` — denpa のアプリに nvmpi の検出・選択を足したもの
- `denpa-nvmpi:<版>` — 公式イメージを土台に、上の2つと Tegra ライブラリを差し込んだもの

所要時間は約1時間で、大半は ffmpeg のビルド待ちです。本番には最後の切り替えまで触りません。

## 初回だけ: 素材を用意する

版が変わっても作り直さない素材です。`~/denpa-nvmpi/` の下に置きます。

### Jetson Nano作業: libnvmpi をホストで作り、nvmpi-prebuilt にまとめる

libnvmpi（FFmpeg から Jetson のエンコーダを使うための橋渡しライブラリ）は、
jocover/jetson-ffmpeg の手順でホスト（L4T）上でビルドします。できたものは
`~/jetson-ffmpeg/install/` に入ります（2026-11-26 に実績のあるビルド）。

このビルドと、下の nvmpi-prebuilt へのまとめは、`scripts/build-libnvmpi.sh`
がまとめて行います（install-denpa.sh の素材の組み立てで必要になったら、
案内に従って実行します）。

**コンテナの中で作らないこと。** コンテナの新しいコンパイラ（g++14）で作った libnvmpi は、
エンコード自体は完走するのに終了処理で落ちることが分かっています（原因は未解明）。
ホストで作ったものはこの問題が無く、実績があるので、そちらを使います。

`~/denpa-nvmpi/full/nvmpi-prebuilt/` に、次の形でまとめます。

- `include/nvmpi.h` — `~/jetson-ffmpeg/install/include/` からコピー
- `lib/libnvmpi.so.1.0.0` — `~/jetson-ffmpeg/install/lib/` からコピーし、
  `libnvmpi.so.1` と `libnvmpi.so` の symlink を同じ実体に向ける
- `lib/pkgconfig/nvmpi.pc` — `prefix=/opt/nvmpi` と書いたもの（ffmpeg の configure が
  pkg-config で探すため）

### Jetson Nano作業: リンク時用の Tegra ライブラリ（tegra-link）を用意する

ffmpeg のリンク時にだけ要るコピーです。出来上がりのライブラリには焼き込まれません。

- ホストの `/usr/lib/aarch64-linux-gnu/tegra` を `~/denpa-nvmpi/tegra` にコピーする。
  このコピーの中で、`libv4l2.so`・`libv4l2.so.0`・`libv4l2.so.0.0.999999` の symlink は
  同じフォルダの `libnvv4l2.so` を直接指すように直す（元の相対 symlink は、親フォルダが
  `/usr/lib/aarch64-linux-gnu` である前提で作られているため）
- ホストの `/usr/lib/aarch64-linux-gnu/tegra-egl` を `~/denpa-nvmpi/tegra-egl` にコピーする
- Debian trixie の `libegl1` と `libglvnd0` の .deb を取得し、`dpkg-deb -x` で
  `~/denpa-nvmpi/egl` に展開する（インストールはしない）。ホストの libEGL は L4T 側の
  事情でリンクに使えないため、こちらを使う
- 上の3つを `~/denpa-nvmpi/full/tegra-link/` の下に `tegra`・`tegra-egl`・`egl` の
  フォルダ名でコピーする

### Jetson Nano作業: 実行時用の Tegra ライブラリ（tegra-runtime）を用意する

派生イメージに、ホストと同じ絶対パスで同梱する一式です。
`~/denpa-nvmpi/app-image/tegra-runtime/` の下に組みます。

- `usr/lib/aarch64-linux-gnu/tegra` — `~/denpa-nvmpi/tegra` をコピー
- `usr/lib/aarch64-linux-gnu/tegra-egl` — `~/denpa-nvmpi/tegra-egl` をコピー
- `usr/lib/aarch64-linux-gnu/libv4l` — ホストの `/usr/lib/aarch64-linux-gnu/libv4l` をコピー。
  ただし `plugins/nv/libv4l2_nvargus.so` の symlink は外す（カメラ用のプラグインで、
  libX11 を要求し、エンコードには無関係なため。残すとログにエラーが出る）
- `usr/share/glvnd/egl_vendor.d/10_nvidia.json` — ホストの同ファイルをコピー
- `glvnd/libEGL.so.1` と `glvnd/libGLdispatch.so.0` — `~/denpa-nvmpi/egl` の展開物から、
  SONAME の名前で実体をコピー（派生イメージでは `/usr/local/lib` に入る）

### Jetson Nano作業: CUDA ツールキットと gcc 7.5 (cuda-toolkit / gcc7) を用意する

CUDA (yadif_cuda) を ffmpeg に組み込むための素材です。CUDA 10.2 の nvcc は
ビルダコンテナ (Debian trixie) の g++14 では動かないため (理由は後の
「CUDA でインタレ解除」の節)、ホストの CUDA ツールキットの必要分と、
ホスト (bionic) の gcc 7.5 一式を `~/denpa-nvmpi/full/` にまとめ、
ビルダに同梱します (libnvmpi をホストで組んで同梱するのと同じ考え方です)。

```bash
FULL=~/denpa-nvmpi/full
mkdir -p $FULL/cuda-toolkit/targets/aarch64-linux/lib/stubs $FULL/gcc7
cp -a /usr/local/cuda-10.2/bin $FULL/cuda-toolkit/bin
cp -a /usr/local/cuda-10.2/nvvm $FULL/cuda-toolkit/nvvm
cp -a /usr/local/cuda-10.2/targets/aarch64-linux/include $FULL/cuda-toolkit/targets/aarch64-linux/include
cp -a /usr/local/cuda-10.2/targets/aarch64-linux/lib/libcudart_static.a $FULL/cuda-toolkit/targets/aarch64-linux/lib/
cp -a /usr/local/cuda-10.2/targets/aarch64-linux/lib/libcudart.so* $FULL/cuda-toolkit/targets/aarch64-linux/lib/
cp -a /usr/local/cuda-10.2/targets/aarch64-linux/lib/stubs/libcuda.so $FULL/cuda-toolkit/targets/aarch64-linux/lib/stubs/
ln -s targets/aarch64-linux/include $FULL/cuda-toolkit/include
ln -s targets/aarch64-linux/lib $FULL/cuda-toolkit/lib64

mkdir -p $FULL/gcc7/usr/bin $FULL/gcc7/usr/lib/gcc/aarch64-linux-gnu $FULL/gcc7/usr/lib/aarch64-linux-gnu $FULL/gcc7/usr/include/c++
cp -a /usr/bin/gcc-7 /usr/bin/g++-7 /usr/bin/aarch64-linux-gnu-gcc-7 /usr/bin/aarch64-linux-gnu-g++-7 $FULL/gcc7/usr/bin/
cp -a /usr/lib/gcc/aarch64-linux-gnu/7 $FULL/gcc7/usr/lib/gcc/aarch64-linux-gnu/
cp -a /usr/include/c++/7 $FULL/gcc7/usr/include/c++/
for l in libisl.so.19 libmpc.so.3 libmpfr.so.6 libgmp.so.10; do cp -a /usr/lib/aarch64-linux-gnu/$l* $FULL/gcc7/usr/lib/aarch64-linux-gnu/; done
cp -a /usr/include $FULL/gcc7/bionic-include
rm -rf $FULL/gcc7/bionic-include/c++
```

詰まりやすい点 (2026-11-29 に実際に踏んだもの):

- `/usr/bin/gcc-7` は `aarch64-linux-gnu-gcc-7` への symlink です。実体も
  一緒に入れないと、コンテナの中で dangling になって起動できません
- libstdc++ のヘッダの置き先は `usr/include/c++/7` です
  (`usr/include/7` に置くと `<new>` が見つかりません)
- cc1plus の実行には libisl 等のライブラリが要ります。Dockerfile 側で
  `LD_LIBRARY_PATH=/opt/gcc7/usr/lib/aarch64-linux-gnu` を設定してあります
- `bionic-include` は、nvcc 経由で g++7 が読む C ヘッダ一式です
  (コンテナの新しい glibc のヘッダは g++7 が解釈できません)。`c++` の
  中身は `usr/include/c++/7` と重なるので外してあります

### Jetson Nano作業: キットを置く

このキット一式を `~/denpa-nvmpi/kit/` にコピーします。スクリプトはこの前提で書いてあります。

## イメージを作る

### Jetson Nano作業: ビルドスクリプトを実行する

```bash
~/denpa-nvmpi/kit/scripts/build-images.sh 2.61.0
```

引数は denpa の版です（git のタグは `v2.61.0` の形なので、v は付けません）。
スクリプトがすること: ソースをタグで取得 → アプリ側パッチを当てる → ffmpeg イメージ
（約45分）→ アプリイメージ → 派生イメージ。本番には触りません。

## 確かめる

### Jetson Nano作業: ffmpeg イメージを確かめる

**docker build の中では確かめられません。** Tegra のライブラリは読み込み時に
ハードウェアを触りに行くため、デバイスの無いビルド環境では ffmpeg がエンコーダ一覧を
出せません（2026-11-27 に実測。ビルド自体の成否とは無関係です）。
デバイスを渡したコンテナで確かめます。

```bash
docker run --rm --device /dev/nvmap --device /dev/nvhost-msenc \
  -v ~/denpa-nvmpi/kit/scripts/verify-ffmpeg-image.sh:/verify.sh:ro \
  denpa-ffmpeg-nvmpi:2.61.0 bash /verify.sh
```

`h264_nvmpi` と `hevc_nvmpi` が表示され、ldd の不足が無ければ問題ありません。

### Jetson Nano作業: 検証用スタックで denpa ごと確かめる

`docker/compose.verify.yml` を `~/denpa-nvmpi/stack/compose.yml` に置き、image のタグを
作った版に合わせて起動します（本番とは別プロジェクト・ポート3001・別ボリュームです）。

```bash
cd ~/denpa-nvmpi/stack
docker compose up -d
docker logs denpa-nvmpi-denpa-1 | grep hwenc
```

「[hwenc] デバイスが 1 個見つかり、1 個で GPU エンコードできます」と出て、
`http://<LAN の IP>:3001/settings/recording` に「nvmap (Jetson): Jetson (nvmpi): H.265 / H.264」
と表示されれば、denpa が GPU を認識しています。

## 本番に切り替える

### Jetson Nano作業: バックアップを取る

本番のボリューム3つ（denpa_denpa-data、denpa_denpa-recorded、denpa_denpa-library）と
現在の `~/denpa/compose.override.yml` を `~/denpa-nvmpi/backup/` にコピーします。

### Jetson Nano作業: override を置いて denpa だけを作り直す

`docker/compose.override.prod.yml` を `~/denpa/compose.override.yml` にコピーし、
image のタグを作った版に合わせます。このファイルには、デバイスの受け渡し
（`devices:`）に加えて、NVENC ファームウェアのマウント（`volumes:`）が入っています。
これは必須です。エンコーダのファームウェア `tegra21x/nvhost_nvenc050.fw` は、起動ごとに
最初の電源投入のときに一度だけ、電源を入れたプロセスから見えるファイルシステムで
読み込まれます。denpa のイメージにはこのファイルが入っていないため、マウントが無いと
denpa の起動時チェックがその起動で最初の電源投入になったときに読み込みに失敗し
（error -2）、その起動の間ずっとエンコーダが使えません（2026-11-27 に本番で実測し、
マウント追加後の冷間起動で denpa の自動起動チェックが自力で通ることを確認済み。
なお、以前の「ヘッドレス起動で /dev/nvdc が出来ないのが引き金」という説明は誤りで、
nvdc の行はこの ffmpeg が毎回出す表示でした）。

```bash
cd ~/denpa
docker compose config | grep -A12 "denpa:"   # image と devices が入っているか見る
docker compose up -d denpa                  # denpa だけ再作成。エージェントには触らない
docker logs denpa-denpa-1 | grep hwenc
curl -s -o /dev/null -w "%{http_code}\n" http://<LAN の IP>:3000/api/health
```

health が 200 で、hwenc のログが出ていれば切り替え完了です。

### 戻し方

`~/denpa/compose.override.yml` の `image:` と `devices:` と `volumes:`（NVENC
ファームウェアのマウント）を消して `docker compose up -d denpa` を実行すると、
公式イメージに戻ります。

## ラッパー (ffmpeg-tee) — ライブ配布に必須 (2026-11-28 追加)

GPU ライブだけが映らない問題の原因は、NVIDIA のライブラリがエンコーダを開く
ときに標準出力へ印字する文字列でした ("Opening in BLOCKING MODE" と数値が
2 組、計 132 バイト)。ライブでは ffmpeg の標準出力そのものが fMP4 のパイプ
(pipe:1) なので、印字が先頭に混ざり、denpa の分割処理が最初の箱を読めずに
止まります。録画 (ファイル出力) やソフトウェアのライブには影響しません。

対策として、ffmpeg の前に小さなラッパーを挟みます (`docker/ffmpeg-tee.c`)。

- 役割は 2 つ: (1) 入出力と fd 3 (字幕) をそのまま素通しする、(2) 引数に
  `pipe:1` を含む呼び出し (ライブのエンコード) のときだけ、標準出力の
  最初の `ftyp` の箱より前を捨てる。見つからなければそのまま流します
- つなぎ方: 派生イメージに `/usr/local/bin/ffmpeg-tee` として入れ、
  `compose.override.yml` の `environment: FFMPEG: /usr/local/bin/ffmpeg-tee`
  で denpa に使わせます (このキットの Dockerfile と override には反映済み)
- ビルド: Nano のホストで `gcc -O2 -o ffmpeg-tee ffmpeg-tee.c` とし、できた
  バイナリを派生イメージのビルド文脈 (app-image) に `ffmpeg-tee` の名前で置く
- 注意: 実時間のパイプに挟むので、流量は必ず単体で測ること。初版は poll の
  待ち方が悪く約 440KB/s しか出ず、ライブが 0.33 倍速まで落ちました
  (修正版は約 145MB/s)。測定は `cat 大きなTS | ./ffmpeg-tee dummy pipe:1 > /dev/null`
  の所要時間でよい
- ついでに、引数に `pipe:1` があるときは標準出力を
  `/tmp/live-capture-<pid>.bin` に複写します (上限 8MiB)。診断用です

## CUDA でインタレ解除 (yadif_cuda) (2026-11-29 追加)

nvmpi でエンコードするとき、デインターレースを CPU の bwdif から
GPU の yadif_cuda に替えます。アプリ側パッチが、録画とライブ
(段を下げる変換も) の両方で、方式が nvmpi のときだけフィルタを
`hwupload_cuda,yadif_cuda,hwdownload` に差し替え、CUDA のデバイス
初期化の引数 (`-init_hw_device cuda=gpu:0 -filter_hw_device gpu`) を
付けます。ffmpeg 側は Dockerfile で `--enable-cuda-nvcc` を有効化します。

以前は、ライブのインタレ解除の出し方を設定 `liveDeint` で切り替えられる
ようにしていましたが、2026-12-02 に外しました。本家のインターフェース
からの改変を最小にするためです。インタレ解除は GPU の yadif_cuda で
十分に高速に処理できるようになり、CPU の bwdif が実時間に追いつかない
場合の逃げ道としての切替は不要になりました。

実測 (Jetson Nano):

- フィルタ単体では、CPU の時間は bwdif の約 1/3。画質は bwdif と
  実質同じ (出力同士を PSNR で直接比べると平均 46.4 dB)
- 本番のライブ (1080i・H.264) では、ffmpeg プロセスの CPU が
  約 2 コア (~190%) から 1 コアの 74% に下がった
- ただし、1 本の処理にかかる実時間は bwdif と互角か、条件によっては
  遅いくらいでした (検証では、メモリ上の入力で bwdif 7.4 秒に対して
  yadif_cuda 12.7 秒)。残りの工程 (MPEG-2 デコードは CPU のまま、
  エンコードは NVENC のクロック上限) が所要時間を決めるためです。
  この変更の効果は「速さ」ではなく「CPU の余り」で、録画エンコード中
  でもライブ視聴ができる、という形で現れます (2026-11-29 本番確認。
  エンコード 2 本と PinP のライブ 2 本が重なった時間帯だけ音飛びが
  あった)

注意点:

- **ffnvcodec は 11.1.5.3 に固定します。** 11.1.5.5 は CUDA 11.2 以降に
  しかない `cuMemAllocAsync` を無条件に読みに行くため、CUDA 10.2 の
  ドライバでは実行時に落ちます (実測)。FFmpeg 9.1 の configure が
  受け付ける下限がちょうど 11.1.5.3 です。Dockerfile がビルド中に
  取得して入れるので、素材の用意は要りません
- **出来上がりの ffmpeg は再配布不可になります。** `--enable-cuda-nvcc`
  には `--enable-nonfree` が要るためです。このキットはバイナリを
  配布しないので問題になりません
- **nvcc の相手は同梱した gcc 7.5 です。** CUDA 10.2 の nvcc は
  gcc 9 以降を相手にできません (host_config.h の #error で止まり、
  ガードを外してもフロントエンドが新しい libstdc++ / glibc の
  ヘッダを解釈できません。いずれも実測)。ffmpeg 本体のコンパイルは
  従来どおりコンテナの g++14 で、gcc 7.5 は nvcc の `-ccbin` にだけ
  使います (素材の用意は「初回だけ」の節)
- 実行時に要るのはドライバの `libcuda.so.1` だけです (cudart は
  静的リンクされます)。これは派生イメージに元から入っていて、
  GPU のデバイスノードも本番の compose で既に渡してあります

## 既知の制限: 幅 714〜720 の映像は nvmpi でエンコードできない

幅が 714〜720 のフレームを nvmpi に渡すとエンコーダが異常終了します
（2026-11-28 実測。H.264・H.265 共通）。地上波に多い 1440×1080 の局を
540p に縮めると幅がちょうど 720 になるため、アプリ側パッチの段の変換では
幅が 700〜730 に入る場合に 736 へ寄せて回避しています。元の幅自体が 720 の
SD 局をそのままの大きさでエンコードする場合は回避の対象外で、ライブでは
ソフトウェアエンコードに自動で切り替わります（録画の変換では失敗する
ことがあります）。

## 参考データ: ライブ視聴時の負荷（実測）

Jetson Nano 4GB（電源モード MAXN）でライブ視聴中に `sudo tegrastats` で
見た値です。sudo なしでは NVENC や電力の項目自体が出ません。NVENC の
数値は使用率ではなくエンコーダの動作クロック（MHz、上限 716.8MHz）です。
GR3D_FREQ は nvmpi エンコード中も 0% のままです（エンコーダは 3D
エンジンとは別のブロックのため）。

| 条件 | NVENC | CPU（4コア） | EMC_FREQ | 消費電力（POM_5V_IN） |
| --- | --- | --- | --- | --- |
| H.264・540p | 268MHz 一定 | 50〜80% | 7〜8% | 約 4.3〜5.2W |
| H.265・元の解像度 | 384〜716MHz（上限に届く場面あり） | 33〜98% | 10〜17% | ピーク約 6.1W |

この表はデインターレースが CPU (bwdif) だったときの測定です。CPU の
負荷は主にソフトウェアの MPEG-2 デコードと bwdif で、送出側の解像度や
コーデックを変えても下がりませんでした。2026-11-29 の CUDA 統合後は
デインターレースが GPU (yadif_cuda) に移り、同じ 1080i のライブ
(H.264) で ffmpeg プロセスの CPU は約 2 コアから 1 コアの 74% に
下がっています (「CUDA でインタレ解除」の節)。
解像度を落として下がるのは、主にエンコーダ側（NVENC のクロック）です。
GPU エンコード中かどうかは、ライブ中に `pgrep -af ffmpeg` の引数に
`h264_nvmpi` / `hevc_nvmpi` があるかでも確認できます。エンコーダの
クロックは `/sys/kernel/debug/clk/clk_summary` の `nvenc` の行でも
見られます（sudo が要ります）。

## 参考データ: 録画エンコードの速さ（公式ドキュメントの実測との比較）(2026-12-02 追加)

denpa 公式ドキュメント（docs/encode.md）の Arc A310 の実測表と条件を
そろえて、Jetson Nano でも測りました。素材は実放送の地上波録画から
切り出した 60 秒（1440x1080i、SAR 4:3、MPEG-2）。本番イメージの
ffmpeg で、録画エンコードと同じ引数（インタレ解除、1920x1080 への
引き伸ばし、nvmpi は VBR で公式のビットレート表どおり）を使い、
映像のみ・出力は null で測っています。fps と CPU 秒は ffmpeg の
`-benchmark` の値です（CPU 秒は utime と stime の合計）。

Jetson Nano（電源モード MAXN）:

| 映像 | 経路 | fps | CPU 秒 | 実時間比 | ビットレート |
| --- | --- | --- | --- | --- | --- |
| 59.94p H.264 | SW デコード＋yadif_cuda＋nvmpi（10.5 Mbit/s 指定） | 52.7 | 77.5 | 0.88 倍 | 13.1 Mbit/s |
| 59.94p H.265 | SW デコード＋yadif_cuda＋nvmpi（10.5 Mbit/s 指定） | 53.2 | 83.5 | 0.89 倍 | 13.6 Mbit/s |
| 29.97p H.264 | SW デコード＋yadif_cuda（send_frame）＋nvmpi（9.0 Mbit/s 指定） | 48.8 | 53.2 | 1.63 倍 | 5.3 Mbit/s |
| 59.94p H.264 | SW デコード＋CPU bwdif＋nvmpi（10.5 Mbit/s 指定） | 86.3 | 108.6 | 1.44 倍 | 13.0 Mbit/s |
| 59.94p H.264 | ソフトウェア（bwdif＋libx264 medium・crf 23） | 8.5 | 1618.5 | 0.14 倍 | 4.5 Mbit/s |
| 59.94p H.265 | ソフトウェア | 未対応 | ― | ― | ― |
| AV1 | GPU | 未対応 | ― | ― | ― |

公式ドキュメント（Arc A310、同じ素材条件の 60 秒）:

| 映像 | 経路 | fps | CPU 秒 |
| --- | --- | --- | --- |
| 59.94p H.264 | デコードから QSV | 425 | 8.4 |
| 59.94p H.264 | デコードから VA-API | 535 | 5.8 |
| 59.94p H.264 | CPU デコード＋bwdif＋QSV | 317 | 46.3 |
| 59.94p H.265 | デコードから QSV | 377 | 8.3 |
| 29.97p H.264 | デコードから QSV | 420 | 5.3 |

結果から分かること:

- Nano の GPU 経路（59.94p）は約 53 fps で、Arc A310 の約 1/8〜1/10
  です。単発の 59.94p・1080p では実時間を少し割り（0.88 倍）、
  29.97p なら 1.63 倍で余裕があります
- yadif_cuda の経路は、bwdif の経路より壁時間では遅くなります
  （52.7 対 86.3 fps）。bwdif は 4 コアに分散して約 2.6 コアを
  占いますが、CUDA の経路は CPU 秒が 77.5 秒（約 1.1 コア）で済み、
  速さではなく CPU の空きを作るほうの利点です。エンコード 2 本の
  並行や、ライブと重なるときに効きます
- ソフトウェア（libx264 medium）は 8.5 fps で、30 分の録画だと
  映像だけで約 3.5 時間かかります。GPU 経路は壁時間で約 6.2 倍、
  CPU 秒では約 1/21 です
- nvmpi の VBR は上限を渡さないため、10.5 Mbit/s の指定でも実績は
  約 13 Mbit/s になりました。29.97p の行は素材次第で指定（9.0）を
  下回っています
- XPSNR（画質）は測っていません。公式の表には XPSNR の列も
  ありますが、この測定では比べていません
- 「未対応」の行について。H.265 のソフトウェアエンコードは denpa に
  ありません（GPU の経路が無ければエンコードしない設計です）。AV1 は
  Jetson Nano にエンコーダが無いため GPU は未対応です（ソフトウェアの
  SVT-AV1 は denpa で選べますが、この測定では測っていません）
- 運用に紐づく数値の扱いについて。2026-12-04 まで、運用環境では映像
  コーデックに H.265 と H.264 の両方を選んでいて、本番ジョブは常に
  2 本同時エンコードでした。その期間の運用に紐づく所要時間などの
  数値は 2 本同時が前提で、1 本あたりの参考には適しません。今後は
  H.265 のみを基準とします。なお、この節の表は 1 本ずつ測った値です

## コマ数測定を CUDA で (ydif_cuda) (2026-11-30 追加)

録画が終わってからエンコードが始まるまでの待ち時間の主因は、コマ数の
実測 (fps.ts) でした。30 秒の窓を 5 つ、signalstats の YDIF (フィールド
間の輝度差) で測る処理で、1 本あたり壁時間で約 3.5 分かかっていました。

対策として、YDIF と同じ値を GPU で計算する自前の CUDA フィルタ
`ydif_cuda` を FFmpeg に足しました (`patches/ffmpeg-ydif-cuda.patch`)。

- 1 コマから 3 つの値 (メタデータ `lavfi.ydif.TOP` / `FIELDS_PREV` /
  `FIELDS_WITHIN`) を出し、fps.ts の従来の2系列 (top / fields) と
  同じ列に組み直して、同じ判定に掛けます
- デコードは CPU のままです。FFmpeg 標準の NVDEC は、L4T に
  libnvcuvid が無いため Jetson では使えません (実測)
- アプリ側は、nvmpi が使える組み立てのときだけ CUDA で測り、
  失敗したら従来の CPU の測り方に落とします

実測 (Jetson Nano、同じ MPEG-2 の TS・30 秒):

- 値の一致: 本番と同じ ffmpeg で両方の測り方を比べ、top 899 個・
  fields 1798 個すべてが文字列まで完全一致。fps.ts の判定も同一
  (60i、rep 0.90 / wr 0.72)
- 時間: 1 窓 (30 秒ぶん、デコード込み) が約 89 秒 → 約 10 秒

なお CM 検出は signalstats ではなく scdet と silencedetect を使って
いて、エンコードと並行に走るため、この変更の対象ではありません。

## コマ数測定の窓を切り出しで読む (2026-12-07 追加)

コマ数実測の窓は、ffmpeg の入力シーク (`-ss` を `-i` の前に置く) で
録画の 5 か所を読む。TS には索引が無く、ffmpeg はファイル内の
タイムスタンプを頼りに探すため、長い録画では着地が大きく外れる
ことがある。外れると目的の位置までデコードしながら進むので、
窓 1 つの上限 (10 分) まで止まり、エンコードの支度が伸びる。

実測 (Jetson Nano、本番の録画 12 本・60 窓): 60 窓中 5 窓が外れた
(12 本中 5 本の録画に少なくとも 1 窓)。外れた窓の 1 つは、120 秒で
約 913 秒ぶんをデコードしても目的の位置に到達しなかった。外れた
録画のタイムスタンプ自体は単調で欠けもなく、ずれは VBR の滑らかな
ドリフト (最大約 65 秒) だけだったので、受信状態の破綻ではない。

対策として、アプリ側 (`src/lib/server/fps-index.ts` を追加) で
窓の推定位置の前後を間引き読みして「時刻→バイト位置」の対応を
作り、目標の約 12 秒手前から窓+余白ぶんを一時ファイルに切り出して、
その中で通常の入力シークで測る。切り出しが小さいので、中のシークが
外れても先行デコードは切り出しの長さぶん (数秒) で済む。
切り出しで測れなければ、従来の CUDA の測り方、さらに CPU の
測り方へ順に落とす (本家の段階式の形のまま)。

実測 (同じ録画・同じ窓で比較):

- 正常に着地する窓: 切り出し経由と通常経由で YDIF の列が一致し、
  判定も同一 (24p、rep 0.13 / wr 0.32)。窓の時間は 3.5 秒 → 約 4 秒
  (切り出しの書き出しを含む)
- 外れていた 5 窓: すべて 3.4〜6.6 秒で測れた (従来は本番換算で
  約 120〜600 秒)

## ロゴ学習を切り出しで読む (2026-12-07 追加)

CM 検出の局ロゴ学習は、600 枚のキーフレームを散らして拾うため
だけに ffmpeg が録画全体を読む。Jetson Nano では約 120 分の録画で
約 10 分かかり、しかも型の保存はエンコードの完了時なので、ジョブが
途中で中止されると学習ごと捨てられていた (同じ録画で、学習が
2 回続けて無駄になった実例がある)。

対策は 2 つで、どちらも nvmpi が使える組み立てでのみ働き、
だめなら本家の形に落とす。

- **切り出し学習** (`src/lib/server/logo-slice.ts` を追加し、
  `logo-own.ts` の学習入口で先に試す)。fps の切り出しと同じ
  「時刻→バイト位置」の対応を使い、録画全体に等間隔の 600 点で、
  1 点につき約 8 秒ぶんを一時ファイルに切り出して最初の
  キーフレーム 1 枚だけを取る。貯め方と在り処の割り出しは
  本家のまま (材料の取り方だけを変える)。実測 (同じ録画・
  同条件): 全体読み 601.6 秒 → 切り出し 183.7 秒。型は
  位置 1284,34・大きさ 92×107 に対して 1283,35・94×106 と、
  1〜2 画素の差で一致した。前提として 600 点・等間隔・
  1 点 1 枚を守る。点を減らしたり、1 つの切り出しから連続した
  コマを取ったりすると、同じ場面の縁が重なって材料が実質減る
- **覚えたての型の先行保存** (`logo-own.ts`)。初回の学習が
  済んだ時点で型を書く。育った型は従来どおり完了時に上書き
  される。覚え直しの型は先行保存しない (持ち帰るかどうかは
  従来どおり完了時に前の型との重なりで決める)

## yadif_cuda の素通りフレームと hwdownload の不一致 (2026-11-30 追加)

プログレッシブの印が付いたフレーム (アニメの BS 録画など) では、
CUDA でインタレ解除する録画・ライブのエンコードが即座に失敗し、
denpa が無言でソフトウェアエンコードに落とす問題がありました。

仕組み:

- yadif は共通コードで、インタレの印が無いフレームを素通りさせる
  (クローンをそのまま出す)。yadif_cuda の場合、そのフレームは
  入力側の hw frames context を参照したままになる
- yadif_cuda は config_output で出力用に新しい context を作り、
  直後の hwdownload はその context で設定されるため、素通りの
  フレームを受け付けず EINVAL で落ちる
- インタレの印がある素材では全フレームがカーネルを通り、出力側の
  context から出るため問題が起きない

対策として、FFmpeg 側に `patches/ffmpeg-yadif-cuda.patch` を足しました。
yadif の共通コード (libavfilter/yadif_common.c) の素通り分岐で、
ハードウェアフレームのときだけ出力リンクの context へ
`av_hwframe_transfer_data` で移してから出すようにしています。
ソフトウェアフレームには context が無く、従来通りの素通りです。

検証 (Jetson Nano、プログレッシブ印の実 TS):

- denpa の GPU 引数 (yadif_cuda, deint=interlaced) のまま完走
  (修正前は即失敗)。約 1.9 倍速
- 素通りフレームは、yadif_cuda を通さない経路と 60 フレーム全部が
  MD5 一致 (中身は変えていない)
- インタレ印の合成入力ではカーネル経路も従来通り動作
