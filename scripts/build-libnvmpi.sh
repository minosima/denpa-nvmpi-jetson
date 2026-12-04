#!/bin/bash
# libnvmpi をホスト (L4T) でビルドし、denpa-nvmpi の素材
# (~/denpa-nvmpi/full/nvmpi-prebuilt/) に組み込む。
#
# 使い方 (Jetson Nano のターミナルで):
#   ~/denpa-nvmpi/kit/scripts/build-libnvmpi.sh
#
# install-denpa.sh の素材の組み立てで「libnvmpi が必要」と案内されたら、
# このスクリプトを実行してから install-denpa.sh に戻ってください。
#
# 注意: 必ずホストで作ります。コンテナ (Debian trixie の g++14) で作った
# libnvmpi は、エンコードの終了処理で落ちることが分かっています
# (2026-11-26 実測。手順書 02-gpu-enable.md 参照)。
# ビルド手順は jocover/jetson-ffmpeg の README の 1 番で、インストール先は
# 実績のある ~/jetson-ffmpeg/install/ に固定します (sudo は使いません)。
set -uo pipefail

SRC="$HOME/jetson-ffmpeg"
PREBUILT="$HOME/denpa-nvmpi/full/nvmpi-prebuilt"
STAGE="準備"

die() {
  echo "" >&2
  echo "止まりました: 「$STAGE」で失敗しました。$1" >&2
  exit 1
}

confirm() {
  local reply
  read -r -p "$1 (y/N): " reply
  [ "$reply" = "y" ] || [ "$reply" = "Y" ]
}

echo "=== libnvmpi のホストビルドと素材への組み込み ==="

STAGE="前提の確認"
for cmd in git cmake make g++; do
  command -v "$cmd" >/dev/null 2>&1 || die "$cmd がありません。JetPack の開発ツールが入っているか確認してください。"
done

if [ -f "$PREBUILT/lib/libnvmpi.so.1.0.0" ]; then
  echo "素材 (nvmpi-prebuilt) は既にあります: $PREBUILT"
  confirm "作り直して上書きしますか" || { echo "そのままにします。何も変更していません。"; exit 0; }
fi

STAGE="jetson-ffmpeg の取得"
if [ ! -d "$SRC/.git" ]; then
  git clone https://github.com/jocover/jetson-ffmpeg.git "$SRC" || die "clone に失敗しました。"
else
  echo "~/jetson-ffmpeg は既にあるので、そのまま使います (更新はしません)。"
fi

STAGE="ref 版ソースの反映"
KIT_ROOT="$(cd "$(dirname "$0")/.." && pwd)"
for f in nvmpi.h nvmpi_dec.cpp nvmpi_enc.cpp; do
  [ -f "$KIT_ROOT/libnvmpi/$f" ] || die "キットの libnvmpi/$f がありません。"
  cp -a "$KIT_ROOT/libnvmpi/$f" "$SRC/$f" || die "libnvmpi/$f の反映に失敗しました。"
done
echo "ref 版の libnvmpi ソースを反映しました (キットの libnvmpi/ から)。"

STAGE="libnvmpi のビルド"
mkdir -p "$SRC/build"
(cd "$SRC/build" \
  && cmake .. -DCMAKE_INSTALL_PREFIX="$SRC/install" \
  && make -j"$(nproc)" \
  && make install) || die "ビルドに失敗しました。表示されたエラーを確認してください。"
[ -f "$SRC/install/lib/libnvmpi.so.1.0.0" ] || die "成果物 libnvmpi.so.1.0.0 ができていません。"
[ -f "$SRC/install/include/nvmpi.h" ] || die "成果物 nvmpi.h ができていません。"
echo "ビルドできました: $SRC/install/"

STAGE="素材 (nvmpi-prebuilt) への組み込み"
mkdir -p "$PREBUILT/include" "$PREBUILT/lib/pkgconfig" || die "素材のフォルダが作れません。"
cp -a "$SRC/install/include/nvmpi.h" "$PREBUILT/include/nvmpi.h" || die "nvmpi.h のコピーに失敗しました。"
cp -a "$SRC/install/lib/libnvmpi.so.1.0.0" "$SRC/install/lib/libnvmpi.so.1" "$SRC/install/lib/libnvmpi.so" "$PREBUILT/lib/" \
  || die "libnvmpi のコピーに失敗しました。"
# nvmpi.pc は、ffmpeg のビルド時に /opt/nvmpi へ入る前提の内容で用意する
# (install/ に生成されるものは prefix がホストのパスになるので使わない)
cat > "$PREBUILT/lib/pkgconfig/nvmpi.pc" << 'EOF'
prefix=/opt/nvmpi
exec_prefix=${prefix}
libdir=${exec_prefix}/lib
includedir=${prefix}/include

Name: nvmpi
Description: NVIDIA multimedia API wrapper for FFmpeg (Jetson)
Version: 1.0.0
Libs: -L${libdir} -lnvmpi
Cflags: -I${includedir}
EOF
[ -f "$PREBUILT/lib/pkgconfig/nvmpi.pc" ] || die "nvmpi.pc が書けませんでした。"

echo ""
echo "できました: $PREBUILT"
ls -la "$PREBUILT/lib/"
echo ""
echo "次は install-denpa.sh に戻って、もう一度実行してください。"
echo "済んだ段階は飛ばして、素材の組み立ての続きから進みます。"
