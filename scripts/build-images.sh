#!/bin/bash
# denpa の指定した版から、nvmpi (Jetson GPU) 入りのイメージ一式を作る。
#
# 使い方 (Jetson Nano のターミナルで):
#   ~/denpa-nvmpi/kit/scripts/build-images.sh 2.62.0
#   (引数は denpa の版。git のタグは v2.62.0 の形なので、v は付けない)
#
# 前提 (初回だけ用意するもの。作り方は手順書 02-gpu-enable.md):
#   ~/denpa-nvmpi/full/nvmpi-prebuilt/     ホスト (L4T) で作った libnvmpi と nvmpi.h
#   ~/denpa-nvmpi/full/tegra-link/         ffmpeg のリンク時に参照する Tegra ライブラリのコピー
#   ~/denpa-nvmpi/full/cuda-toolkit/       ホストの CUDA 10.2 ツールキットの必要分 (nvcc 用)
#   ~/denpa-nvmpi/full/gcc7/               ホスト (bionic) の gcc 7.5 一式 (nvcc の -ccbin 用)
#   ~/denpa-nvmpi/app-image/tegra-runtime/ 実行イメージに同梱する Tegra ライブラリ一式
#   このキット一式が ~/denpa-nvmpi/kit/ に置いてあること
#
# やること:
#   1. denpa のソースをタグ v<版> で取得し、アプリ側パッチ (hwenc の nvmpi 対応) を当てる
#   2. ffmpeg イメージ denpa-ffmpeg-nvmpi:<版> を作る (約45分。手順の大部分はこの待ち時間)
#   3. アプリイメージ denpa-app-nvmpi:<版> を作る
#   4. 派生イメージ denpa-nvmpi:<版> を作る (土台は公式の ghcr.io/danything/denpa:<版>)
#
# 本番への切り替えはしない。検証と切り替えは手順書 03-update.md の手順で人が行う。
# 途中で失敗したら、その段階の表示を出して止まる。再実行すると済んだ段階から続く
# (ソース取得とパッチ当ては、済んでいれば飛ばす)。
set -euo pipefail

VER="${1:?使い方: build-images.sh <denpaの版> (例: 2.62.0。v は付けない)}"
BASE="$HOME/denpa-nvmpi"
KIT="$BASE/kit"
WORK="$BASE/work-$VER"
SRC="$WORK/src"
FULL="$BASE/full"
APPIMG="$BASE/app-image"

for d in "$FULL/nvmpi-prebuilt" "$FULL/tegra-link" "$APPIMG/tegra-runtime" "$FULL/cuda-toolkit" "$FULL/gcc7"; do
  if [ ! -d "$d" ]; then
    echo "前提の素材がありません: $d" >&2
    echo "初回の用意は手順書 02-gpu-enable.md を見てください" >&2
    exit 1
  fi
done

echo "=== [1/4] denpa v$VER のソース取得とアプリ側パッチ ==="
if [ ! -d "$SRC/.git" ]; then
  mkdir -p "$WORK"
  git clone --depth 1 --branch "v$VER" https://github.com/danything/denpa.git "$SRC"
fi
if git -C "$SRC" apply --reverse --check "$KIT/patches/denpa-nvmpi-app.patch" 2>/dev/null; then
  # 今のパッチが過不足なく当たっている状態のときだけ、ここに来る
  echo "アプリ側パッチは適用済みです (飛ばします)"
elif git -C "$SRC" apply --check "$KIT/patches/denpa-nvmpi-app.patch" 2>/dev/null; then
  git -C "$SRC" apply "$KIT/patches/denpa-nvmpi-app.patch"
  echo "アプリ側パッチを当てました"
else
  # 古いパッチが当たったままのツリーなど、どちらの向きにも合わない状態。
  # そのまま作ると古い中身のイメージができてしまうので、タグの素の状態に
  # 戻してから当て直す (2026-11-28 に同版リビルドで実際に踏んだ)
  git -C "$SRC" checkout -- .
  if git -C "$SRC" apply --check "$KIT/patches/denpa-nvmpi-app.patch" 2>/dev/null; then
    git -C "$SRC" apply "$KIT/patches/denpa-nvmpi-app.patch"
    echo "ツリーをタグの状態に戻して、アプリ側パッチを当て直しました"
  else
    echo "アプリ側パッチが当たりませんでした。上流の変更に合わせてパッチの作り直しが必要です" >&2
    echo "手順書 03-update.md の「パッチが当たらないとき」を見てください" >&2
    exit 1
  fi
fi
cp "$KIT/docker/Dockerfile.app-nvmpi" "$SRC/Dockerfile.app-nvmpi"

echo "=== [2/4] ffmpeg イメージ (denpa-ffmpeg-nvmpi:$VER) ==="
cp "$KIT/docker/Dockerfile.ffmpeg-nvmpi" "$FULL/Dockerfile.ffmpeg-nvmpi"
mkdir -p "$FULL/patches"
cp "$KIT/patches/ffmpeg-nvmpi.patch" "$FULL/patches/ffmpeg-nvmpi.patch"
docker build -f "$FULL/Dockerfile.ffmpeg-nvmpi" -t "denpa-ffmpeg-nvmpi:$VER" -t denpa-ffmpeg-nvmpi:latest "$FULL"

echo "=== [3/4] アプリイメージ (denpa-app-nvmpi:$VER) ==="
docker build -f "$SRC/Dockerfile.app-nvmpi" -t "denpa-app-nvmpi:$VER" -t denpa-app-nvmpi:latest "$SRC"

echo "=== [4/4] 派生イメージ (denpa-nvmpi:$VER) ==="
# 土台の公式イメージの版を合わせる (Dockerfile 内の FROM のタグを版に書き換える)
sed "s|^FROM ghcr.io/danything/denpa:.*|FROM ghcr.io/danything/denpa:$VER|" \
  "$KIT/docker/Dockerfile.denpa-nvmpi" > "$APPIMG/Dockerfile"
docker build -t "denpa-nvmpi:$VER" "$APPIMG"

echo
echo "できました: denpa-nvmpi:$VER"
docker images "denpa-nvmpi:$VER" --format "{{.Repository}}:{{.Tag}} {{.Size}}"
echo "次は手順書 03-update.md の「検証スタックで確かめる」から続けてください"
