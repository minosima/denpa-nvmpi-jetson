# denpa を Jetson Nano に入れて GPU でエンコードするためのキット

> **状態: 検証中** — 実機（Jetson Nano 4GB）で録画・ライブ視聴まで動作を
> 確認済みですが、長期間の安定運用の検証は続行中です。再現性についても、
> まっさらな SD イメージからの通し検証はまだ行っていません。

Jetson Nano（公式の JetPack SD イメージ）では、denpa はそのままではインストールできず、
入った後も標準のイメージでは GPU エンコードが使えません。このキットは、その両方を
乗り越えるための手順書と材料一式です。

## 構成

| 手順書 | 内容 | いつ使うか |
|---|---|---|
| `00-from-jetpack.md` | 公式イメージの初期状態から Docker の土台まで | 最初の1回だけ |
| `01-install.md` | 素の Jetson Nano に denpa を入れる | 最初の1回だけ |
| `02-gpu-enable.md` | GPU（nvmpi）対応の自前イメージを作って切り替える | 最初の1回だけ |
| `03-update.md` | denpa を更新した後、GPU を再び使えるようにする | 更新のたび |

## 注意

これは denpa 本体とは関係のない、個人の環境向けのカスタマイズです。
このキットの内容（nvmpi 対応・パッチ・手順）について、**denpa の作者様への
問い合わせはしないでください**。動作しない場合や疑問がある場合も、作者様の
issue や SNS 等には持ち込まず、このリポジトリの範囲でお願いします。

## 材料

- `patches/ffmpeg-nvmpi.patch` — FFmpeg 9.1 に nvmpi エンコーダを足すパッチ（denpa の patches/ 機構に乗せる）
- `patches/denpa-nvmpi-app.patch` — denpa 本体へのパッチ一式（denpa v2.63.0 に対して18ファイル）。nvmpi の検出・選択、ライブのデインターレース切替（設定 `liveDeint`）、nvmpi のときの申告（codecs）、プレイヤーのコーデックを全部並べる変更と解像度の手動固定（端末ごとに覚える）を足す
- `docker/Dockerfile.ffmpeg-nvmpi` — denpa の ffmpeg 段を Jetson 向けにしたもの
- `docker/Dockerfile.app-nvmpi` — denpa のアプリを組むもの（上流の deps・build 段の写し＋ app-files 一式の出力）
- `docker/Dockerfile.denpa-nvmpi` — 公式イメージを土台に ffmpeg とアプリを差し替える派生イメージ
- `docker/ffmpeg-tee.c` — ffmpeg の前に挟むラッパー。NVIDIA ライブラリが stdout へ印字する文字列を、ライブの fMP4 から取り除く（02 の「ラッパー」の節）
- `docker/compose.override.prod.yml` — 本番のイメージ差し替えとデバイス指定（`~/denpa/compose.override.yml` に置く）
- `docker/compose.verify.yml` — 検証用スタック（ポート3001、本番と別ボリューム）
- `scripts/build-images.sh` — 版を指定して3イメージを作るスクリプト（Jetson Nano で実行）
- `scripts/verify-ffmpeg-image.sh` — 作った ffmpeg をデバイス付きコンテナで確かめるスクリプト

## 置き場所

Jetson Nano の `~/denpa-nvmpi/kit/` にこのフォルダごと置きます。スクリプトはその前提で
パスを書いてあります。

## 既知の制限

- 幅が 714〜720 の映像は nvmpi でエンコードできません（エンコーダが異常終了
  します。2026-11-28 実測）。段を下げた変換では、幅がその範囲に入る場合に
  736 へ寄せて回避しています。ただし、元の幅自体が 720 の SD 局をそのままの
  大きさでエンコードする場合は回避の対象外で、ライブではソフトウェア
  エンコードに自動で切り替わります（録画の変換では失敗することがあります）。

## 現在の状態（2026-11-28）

- 本番の denpa は `denpa-nvmpi:2.63.0` で稼働中（2026-11-28 に v2.61.0 から版上げ）。
  アプリは v2.63.0 のタグに本番差分（上のアプリパッチ）を当てたもの
- 確認済み: GPU での録画エンコード（H.264 / H.265）、GPU ライブ視聴
  （H.264 / H.265、字幕表示、デインターレースの 59.94 / 29.97 / 無しの
  いずれでも再生）
- 検証用スタック（ポート3001）は停止中（ボリュームは残してある）
- 長期間の安定性は検証中
