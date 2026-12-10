# denpa を Jetson Nano に入れて GPU でエンコードするためのキット

> **状態: 検証中** — 実機（Jetson Nano 4GB）で録画・ライブ視聴まで動作を
> 確認済みですが、長期間の安定運用の検証は続行中です。再現性についても、
> まっさらな SD イメージからの通し検証はまだ行っていません。
> 更新の手順とスクリプトは、2026-11-30 に本番の v2.63.0 → v2.68.0 更新と
> v2.68.0 → v2.68.2 更新、2026-12-02 に v2.68.2 → v2.70.0 更新、
> 2026-12-06 に v2.70.0 → v2.71.0 更新、2026-12-08 に v2.71.0 → v2.72.0 更新、2026-12-09 に v2.72.0 → v2.74.0 更新、2026-12-10 に v2.74.0 → v2.74.1 更新で確認済みです。初期インストールのスクリプトは未検証の参考です。

Jetson Nano（公式の JetPack SD イメージ）では、denpa はそのままではインストールできず、
入った後も標準のイメージでは GPU エンコードが使えません。このキットは、その両方を
乗り越えるための手順書と材料一式です。

## 構成

作業の流れだけを追うなら、まず `quickstart.md`（簡易作業手順）から
進めてください。理由や詳細は、そこから参照される各手順書にあります。

| 手順書 | 内容 | いつ使うか |
|---|---|---|
| `quickstart.md` | 簡易作業手順。全体の流れとコマンド、各詳細への参照 | まずこれ |
| `00-from-jetpack.md` | 公式イメージの初期状態から Docker の土台まで | 最初の1回だけ |
| `01-install.md` | 素の Jetson Nano に denpa を入れる | 最初の1回だけ |
| `02-gpu-enable.md` | GPU（nvmpi）対応の自前イメージを作って切り替える | 最初の1回だけ |
| `03-update.md` | denpa を更新した後、GPU を再び使えるようにする | 更新のたび |

## 注意

これは denpa 本体とは関係のない、個人の環境向けのカスタマイズです。
ただし、denpa 本体に関わるトラブルや要望は、作者様からの依頼により、
このキットの利用者もまず denpa 本体の issue
（https://github.com/danything/denpa/issues）へ書く形にしています。
このキット固有の内容（nvmpi 対応・パッチ・手順）についての疑問は、
このリポジトリの範囲でお願いします。

## 材料

- `patches/ffmpeg-nvmpi.patch` — FFmpeg 9.1 に nvmpi エンコーダを足すパッチ（denpa の patches/ 機構に乗せる）
- `patches/ffmpeg-ydif-cuda.patch` — FFmpeg 9.1 に、自前の CUDA フィルタ ydif_cuda（signalstats の YDIF と同じ値を GPU で計算する）を足すパッチ
- `patches/ffmpeg-yadif-cuda.patch` — yadif_cuda がプログレッシブ印のフレームを素通りさせると下流の hwdownload とフレームの置き場が合わず落ちる問題の修正（02 の「yadif_cuda の素通りフレーム」）
- `patches/ffmpeg-nvmpi3-upload.patch` — デコーダのプールバッファを hwupload_cuda がコピーせず EGL でマップして CUDA フレームとして渡すパッチ。デコーダ glue がフレームに dmabuf の fd とプールの通し番号を付け、hwupload_cuda が (通し番号, fd) 単位で EGL 登録をキャッシュする。libnvmpi 側の `nvmpi_frame_get_fd` / `nvmpi_frame_get_pool_id` と対で使う。137.6 秒の実素材でチェーン全体の CPU が約 52.8 秒から約 43.5 秒に減少（2026-12-07 実測）。マップできない場合は従来のコピーに自動で戻る
- `patches/ffmpeg-scdet-cuda.patch` — FFmpeg 9.1 に、自前の CUDA フィルタ scdet_cuda（CPU の scdet と同じ物差しで場面の切れ目を GPU で測る）を足すパッチ。CM 検出の相乗りスキャンで使う（下の「scdet_cuda（CM 検出の GPU 化）」の節）
- `patches/denpa-nvmpi-app.patch` — denpa 本体へのパッチ一式（denpa v2.74.1 に対して23ファイル）。nvmpi の検出・選択、nvmpi のときの CUDA デインターレース（yadif_cuda。02 の「CUDA でインタレ解除」）、nvmpi のときの申告（codecs）、プレイヤーのコーデックを全部並べる変更と解像度の手動固定（端末ごとに覚える）、コマ数測定の CUDA 化（ydif_cuda。02 の「コマ数測定を CUDA で」）、コマ数測定の窓を切り出しで読む変更（02 の「コマ数測定の窓を切り出しで読む」）、ロゴ学習を切り出しで読む変更と覚えたての型の先行保存（02 の「ロゴ学習を切り出しで読む」）、CM 検出の相乗りスキャンで場面の切れ目を GPU で測る配線（scdet_cuda。下の「scdet_cuda（CM 検出の GPU 化）」の節）を足す。ライブのインタレ解除の切替（旧・設定 `liveDeint`）は付けていない。本家のインターフェースからの改変を最小にするためで、インタレ解除は GPU (yadif_cuda) で十分に高速に処理できるようになったので、切替は不要になった（2026-12-02 に削除）
- `docker/Dockerfile.ffmpeg-nvmpi` — denpa の ffmpeg 段を Jetson 向けにしたもの（nvmpi に加えて CUDA フィルタ (yadif_cuda、ydif_cuda、scale_cuda、scdet_cuda) も有効化。ffnvcodec は 11.1.5.3 固定で、生成物は再配布不可）
- `docker/Dockerfile.app-nvmpi` — denpa のアプリを組むもの（上流の deps・build 段の写し＋ app-files 一式の出力）
- `docker/Dockerfile.denpa-nvmpi` — 公式イメージを土台に ffmpeg とアプリを差し替える派生イメージ
- `docker/ffmpeg-tee.c` — ffmpeg の前に挟むラッパー。NVIDIA ライブラリが stdout へ印字する文字列を、ライブの fMP4 から取り除く（02 の「ラッパー」の節）
- `docker/asicen-child-wrap.c` — エージェントの asicen 子プロセスの前に挟むラッパー。`--device` のある呼び出しにだけ `--instance` を足す（下の「asicen-child-wrap（新版エージェントで PX-W3U2 を開く）」の節）
- `docker/compose.override.prod.yml` — 本番のイメージ差し替えとデバイス指定（`~/denpa/compose.override.yml` に置く）
- `docker/compose.verify.yml` — 検証用スタック（ポート3001、本番と別ボリューム）
- `scripts/install-denpa.sh` — 初期インストールの対話式スクリプト。開始時に必要な情報をまとめて聞き、再実行で続きから進む（Jetson Nano で実行）。未検証の参考
- `scripts/build-libnvmpi.sh` — libnvmpi をホストでビルドして素材に組み込むスクリプト。install-denpa.sh の案内に従って実行する。未検証の参考
- `scripts/update-denpa.sh` — denpa の版を上げる対話式スクリプト（Jetson Nano で実行）。2026-11-30 の v2.63.0 → v2.68.0・v2.68.0 → v2.68.2 更新と、2026-12-02 の v2.68.2 → v2.70.0 更新と、2026-12-06 の v2.70.0 → v2.71.0 更新で確認済み。切り替え前の版の世代スナップショットとロールバック付き（03-update.md の「世代管理とロールバック」）
- `scripts/build-images.sh` — 版を指定して3イメージを作るスクリプト（Jetson Nano で実行）
- `scripts/verify-ffmpeg-image.sh` — 作った ffmpeg をデバイス付きコンテナで確かめるスクリプト
- `LICENSE` — AGPL-3.0 の全文（下の「ライセンス」参照）
- `licenses/LGPL-2.1.txt` — LGPL-2.1 の全文（FFmpeg 由来のパッチ用）
- `licenses/MIT-jetson-ffmpeg.txt` — jetson-ffmpeg の MIT ライセンス（原文どおり）

## 置き場所

Jetson Nano の `~/denpa-nvmpi/kit/` にこのフォルダごと置きます。スクリプトはその前提で
パスを書いてあります。

## 既知の制限

- 幅が 714〜720 の映像は nvmpi でエンコードできません（エンコーダが異常終了
  します。2026-11-28 実測）。段を下げた変換では、幅がその範囲に入る場合に
  736 へ寄せて回避しています。ただし、元の幅自体が 720 の SD 局をそのままの
  大きさでエンコードする場合は回避の対象外で、ライブではソフトウェア
  エンコードに自動で切り替わります（録画の変換では失敗することがあります）。

## 参考データ

ライブ視聴時の負荷の実測（NVENC のクロック、CPU、消費電力など）を
02-gpu-enable.md の末尾に置いてあります。要点だけ書くと、H.264・540p
では NVENC は 268MHz で回り、H.265・元の解像度では 384〜716MHz
（上限 716.8MHz に届く場面あり）まで上がります。CPU の負荷は送出の
解像度やコーデックでは下がらず、主にデコードとデインターレースが
占めます（デインターレースは 2026-11-29 から GPU の yadif_cuda が担当）。

録画エンコードの速さも、公式ドキュメント（docs/encode.md）の実測と
条件をそろえて測り、02-gpu-enable.md に置いてあります。要点だけ書くと、
59.94p の H.264 で約 53 fps（実時間の 0.88 倍）で、公式の Arc A310
（425〜535 fps）の約 1/8〜1/10 です。ソフトウェア（libx264）では
8.5 fps まで落ちます。

## scdet_cuda（CM 検出の GPU 化）

目的は、録画エンコードのときの CPU 負荷を減らすことです。CM 検出の材料取りはエンコードに相乗りして行われますが、そのうち場面の切れ目（scdet）は CPU で計算していました。キットの ffmpeg に `scdet_cuda` フィルタを足し（`patches/ffmpeg-scdet-cuda.patch`）、denpa 側の配線で、nvmpi のエンコードのときだけ切れ目を GPU で測るようにしています。出すメタデータ（`lavfi.scd.score`）は CPU の scdet と同じ形式で、CM の判定ロジック自体は変えていません。ロゴの切り出しは従来どおり CPU のコマから行います（GPU から全コマを戻すとコピーが増えるため、切れ目とロゴで出力を分けています）。単独の CM スキャン（エンコードしない録画の CM の探し直し）は従来どおり CPU の scdet です。4K の局は対象外です（CUDA のデバイス初期化が無く、素材も 10 ビットのため）。

実測（Jetson Nano、検証用スタック、2026-12-10）:

- 84.1 分の実録画のエンコード: コンテナの CPU 時間が約 3,589 秒から約 2,751 秒へ減りました（−838 秒、−23%）。所要時間は 63.0 分から 64.2 分へ（+71 秒、+1.9%）で、エンコードの速さは NVENC が律速のためほぼ変わりません。狙いは速さではなく、エンコード中の CPU の余裕です（ライブ視聴と重なったときに効きます）
- CM の判定結果（ranges 8 件）とチャプター 15 件は、CPU で測った場合とバイト単位で一致しました。再学習したロゴの枠も一致しています
- 137 秒の標準素材では、ジョブ全体のばらつき（CM 準備フェーズの揺れ）が大きく、CPU の差はその揺れの内側でした。ffmpeg のレベルでは、137.6 秒あたり約 7 秒の CPU 節約を別途確認しています

外し方: denpa 側パッチの `encoder.ts` で `cudaScene` の受け渡しを消せば従来形（CPU の scdet）に戻ります。ffmpeg 側のフィルタ追加は、使われなければ無害です。

## asicen-child-wrap（新版エージェントで PX-W3U2 を開く）

公式チューナーエージェントの v2.63.0 以降、ASICEN 経路の機材（PX-W3U2 など）が開けなくなりました。原因は上流の不整合です。エージェントは同梱の子プロセス `denpa-asicen` を `--device` 付きで起動しますが `--instance` を渡しません。ところが子の内部にある asicen-userland の引数パーサは、`--device` があるのに `--instance` が無いと `--device requires --instance` というエラーで終了します（子の中で instance の値自体は読まれていません）。v2.61.0 ではエージェントが asicend に `--instance` を渡していたので、この問題は出ていませんでした。

`docker/asicen-child-wrap.c` は、この子プロセスの前に挟む小さなラッパーです。エージェントの `ASICEN_CHILD` 環境変数で子のパスを差し替え、ラッパーが本物の `denpa-asicen` を起動し直します。引数に `--device` があり `--instance` が無い呼び出しのときだけ、末尾に `--instance <筐体ID>` を足します。筐体IDは `--device` の値の先頭ポートから末尾の `.番号` を落としたもの（例: `usb:1-2.1.1,1-2.1.2` → `1-2.1`）で、v2.61.0 が asicend に渡していた値と同じ形です。`--version` と `--list-json` の呼び出しは素通しします（エージェントは `--version` の出力を完全一致で検証するため）。ラッパーはエージェントのコンテナ（シェルが無い distroless）の中で動くので、静的リンクの実行ファイルにして、compose override の volumes でコンテナへ差し込みます。

実機確認（Jetson Nano、エージェント 2.75.0、2026-12-10）: PX-W3U2 が受信機4つで開き、denpa 側の全チューナーがエラーなしで見え、実際の選局で TS が流れることまで確認しました。Sony CECH-ZD1J（asicen 経路ではない）への影響はありません。2026-12-10 にこの形でエージェント 2.75.0 を本番採用しています。なお、v2.75.0 の IT930x 向け NULL パケット削減は asicen 経路には効いていません（エージェントのログに「NULL パケット」の行は出ませんでした）。

外し方: compose override で tuner-agent のピンを 2.61.0 に戻し、`ASICEN_CHILD` の environment と volumes の追加を消せば、ラッパーなしの従来構成に戻ります。上流でこの不整合が直れば、ラッパー自体が不要になります。

## ライセンス

このリポジトリ全体は、原則として AGPL-3.0-or-later で提供します（全文は `LICENSE`）。
由来のあるファイルは、それぞれ元のライセンスに従います。

- `patches/denpa-nvmpi-app.patch` と `docker/` の Dockerfile 3本は、denpa（https://github.com/danything/denpa）の派生であり、AGPL-3.0-or-later です。各ファイルの冒頭にも明記しています
- `patches/ffmpeg-*.patch` は FFmpeg（https://ffmpeg.org/）の派生であり、LGPL-2.1-or-later です（全文は `licenses/LGPL-2.1.txt`）
  - そのうち `patches/ffmpeg-nvmpi.patch` の nvmpi エンコーダ部分は、jetson-ffmpeg（https://github.com/jocover/jetson-ffmpeg、MIT）の `ffmpeg_nvmpi.patch` を移植したものです。jetson-ffmpeg の著作権表示と許諾表示は、パッチ内の `libavcodec/nvmpi_enc.c` のヘッダと、`licenses/MIT-jetson-ffmpeg.txt`（jetson-ffmpeg の LICENSE の原文どおり）に残しています
- 上記以外のファイル（手順書・スクリプトなど、このキットの作者が書いたもの）も、AGPL-3.0-or-later で提供します

なお、このキットでビルドする FFmpeg は再配布できない構成（`--enable-nonfree`）を含むため、配布しているのはソース（パッチ）のみで、ビルド済みイメージは配布していません。

## 現在の状態（2026-12-10）

- 本番の denpa は `denpa-nvmpi:2.74.1` で稼働中（2026-12-10 に v2.74.0 から版上げ）。
  アプリは v2.74.1 のタグに本番差分（上のアプリパッチ）を当てたもの
- 2026-12-10 に scdet_cuda を本番採用（CM 検出の場面の切れ目を GPU で測定。
  目的はエンコード時の CPU 負荷軽減で、84.1 分の実録画でコンテナ CPU −23% を確認）
- 確認済み: GPU での録画エンコード（H.264 / H.265）、GPU ライブ視聴
  （H.264 / H.265、字幕表示、デインターレースの 59.94 / 29.97 / 無しの
  いずれでも再生）、CUDA デインターレース（yadif_cuda）でのライブ視聴
  （2026-11-29、ライブ・録画エンコードの両方で確認済み）
- 検証用スタック（ポート3001）は停止中（ボリュームは残してある）
- 長期間の安定性は検証中

## GPU デコードについて

このキットでは、視聴時のデコードをソフトウェアデコードから nvmpi による
GPU デコード (ref モード) に切り替える。

- ソフトウェアデコードで視聴した場合と比べて、画素に多少の差異が
  生じる場合がある (MPEG-2 の変換の丸めの違いによるもの)
- それでも、GPU デコードによる負荷軽減を優先して採用した
  (デコード単体で、60 秒分の映像あたり CPU 時間が約 17.1 秒から
  約 4.0 秒に減少)
- 録画データそのものが改変されるわけではない。影響があるのは denpa から
  視聴するときのデコードだけで、録画ファイルや他のアプリでの再生に
  影響は出ない

ffmpeg 側の実装は patches/ffmpeg-nvmpi2-decoder.patch と libnvmpi/
(ref 版ソース) にあります。denpa 本体がこのデコーダを選ぶ配線は
含まれていません (アプリ側の対応は別途)。
