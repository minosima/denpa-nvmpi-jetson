#!/bin/bash
# denpa を Jetson Nano に初期インストールし、GPU (nvmpi) 化まで行う (対話式)。
#
# 使い方 (Jetson Nano のターミナルで、JetPack の SD イメージで起動した状態から):
#   ~/denpa-nvmpi/kit/scripts/install-denpa.sh
#
# 開始時に、必要な情報をまとめて聞きます。どれも、表示されている候補で
# よければ Enter だけで進みます。
#   - 入れる denpa の版 (候補は GitHub で確認した最新の版)
#   - このマシンの LAN の IP アドレス (確認用の URL に使います)
#   - 検証スタックの TRUSTED_NETWORKS (候補は LAN の /24 と Tailscale の範囲)
#   - エージェントの固定版 (候補は 2.75.0。理由は手順書 03-update.md)
#   - docker グループに入れるユーザー名 (候補は実行中のユーザー)
# 入力は ~/denpa-nvmpi/.install/inputs.conf に保存され、済んだ段階は
# 記録されるので、再起動や再ログインの後に再実行すると続きから進みます。
#
# やること (手順書 01-install.md と 02-gpu-enable.md の手順を、そのまま
# スクリプトにしたもの):
#   1. OS のアップデート (終わったら再起動して再実行)
#   2. 土台 (Compose v2、docker グループ、veth)
#   3. denpa の導入 (install.sh) と起動確認
#   4. GPU 化の素材の組み立て (tegra-link / tegra-runtime / cuda-toolkit /
#      gcc7 / ffmpeg-tee)。libnvmpi だけは別スクリプト build-libnvmpi.sh で
#      作ります。素材が無ければ、そこで案内を出して止まります
#   5. 自前イメージの作成 (build-images.sh)
#   6. ffmpeg イメージと検証スタックでの確認 (ブラウザ確認は手作業)
#   7. バックアップを取って、本番を自前イメージに切り替え
#
# 途中で失敗したら、どの段階かを表示して止まります。本番が自前イメージに
# 切り替わるのは、最後の確認に y と答えた後だけです。
set -uo pipefail

DENPA_DIR="$HOME/denpa"
BASE="$HOME/denpa-nvmpi"
KIT="$BASE/kit"
FULL="$BASE/full"
APPIMG="$BASE/app-image"
STACK_DIR="$BASE/stack"
STATE_DIR="$BASE/.install"
INPUTS="$STATE_DIR/inputs.conf"
STAGE="準備"

die() {
  echo "" >&2
  echo "止まりました: 「$STAGE」で失敗しました。$1" >&2
  exit 1
}

ask() { # ask "質問" "候補" -> 入力 (空なら候補)
  local reply
  read -r -p "$1 [$2]: " reply
  echo "${reply:-$2}"
}

confirm() { # confirm "質問" -> y なら 0
  local reply
  read -r -p "$1 (y/N): " reply
  [ "$reply" = "y" ] || [ "$reply" = "Y" ]
}

done_stage() { [ -f "$STATE_DIR/done-$1" ]; }
mark_stage() { mkdir -p "$STATE_DIR" && touch "$STATE_DIR/done-$1"; }

wait_log() { # wait_log <コンテナ> <探す文字> <最大秒数>
  local container="$1" pattern="$2" limit="$3" waited=0 line
  while [ "$waited" -lt "$limit" ]; do
    line=$(docker logs "$container" 2>/dev/null | grep -m1 "$pattern" || true)
    if [ -n "$line" ]; then
      echo "$line"
      return 0
    fi
    sleep 3
    waited=$((waited + 3))
  done
  return 1
}

echo "=== denpa の初期インストール (対話式) ==="
mkdir -p "$STATE_DIR"

# --- 開始時: 必要な情報をまとめて聞く ---
VER=""; IP=""; TRUSTED=""; AGENT_VER=""; TARGET_USER=""
if [ -f "$INPUTS" ]; then
  # shellcheck disable=SC1090
  . "$INPUTS"
  echo "前回の入力が残っています (候補として表示します): $INPUTS"
fi
LATEST=$(git ls-remote --tags https://github.com/danything/denpa.git 2>/dev/null \
  | grep -oE 'refs/tags/v[0-9]+\.[0-9]+\.[0-9]+$' | sed 's|refs/tags/v||' | sort -V | tail -1 || true)
VER=$(ask "入れる denpa の版を入力してください" "${VER:-${LATEST:-2.68.0}}")
echo "$VER" | grep -qE '^[0-9]+\.[0-9]+\.[0-9]+$' || die "版の形が違います: $VER"
IP_DEFAULT=$(ip -4 -o addr show dev eth0 2>/dev/null | awk '{split($4, a, "/"); print a[1]}' | head -1)
[ -n "$IP_DEFAULT" ] || IP_DEFAULT=$(hostname -I 2>/dev/null | awk '{print $1}')
IP=$(ask "このマシンの LAN の IP アドレス (確認用 URL に使います)" "${IP:-$IP_DEFAULT}")
LAN24=$(echo "$IP" | sed -E 's/\.[0-9]+$/.0\/24/')
TRUSTED=$(ask "検証スタックの TRUSTED_NETWORKS (カンマ区切り)" "${TRUSTED:-$LAN24,100.64.0.0/10}")
AGENT_VER=$(ask "エージェントの固定版 (PX-W3U2 の都合で当面固定します)" "${AGENT_VER:-2.75.0}")
TARGET_USER=$(ask "docker グループに入れるユーザー名" "${TARGET_USER:-$USER}")
cat > "$INPUTS" << EOF
VER="$VER"
IP="$IP"
TRUSTED="$TRUSTED"
AGENT_VER="$AGENT_VER"
TARGET_USER="$TARGET_USER"
EOF
echo ""
echo "入れる版: denpa $VER / エージェントは $AGENT_VER に固定"
echo "確認用 URL: http://$IP:3000 (本番) / http://$IP:3001 (検証)"
echo "検証スタックの TRUSTED_NETWORKS: $TRUSTED"

if [ -f "$DENPA_DIR/compose.override.yml" ] \
   && grep -q "denpa-nvmpi:" "$DENPA_DIR/compose.override.yml" 2>/dev/null; then
  echo ""
  echo "注意: 本番は既に自前イメージ (denpa-nvmpi) で動いているようです。"
  echo "版を上げるだけなら update-denpa.sh を使ってください。"
  confirm "それでも初期インストールを続けますか" || { echo "やめました。何も変更していません。"; exit 0; }
fi
confirm "この内容でインストールを始めますか" || { echo "やめました。何も変更していません。"; exit 0; }

# --- 1. OS のアップデート ---
if ! done_stage os-update; then
  STAGE="1. OS のアップデート"
  echo ""
  echo "=== $STAGE ==="
  sudo apt-get update || die "apt-get update に失敗しました。"
  sudo apt-get upgrade || die "apt-get upgrade に失敗しました。"
  mark_stage os-update
  echo ""
  echo "OS をアップデートしました。再起動してから、このスクリプトを"
  echo "もう一度実行してください (済んだ段階は飛ばします)。"
  echo "  sudo reboot"
  exit 0
fi
STAGE="1. カーネルの確認"
RUNNING_K=$(uname -r)
if [ ! -d "/lib/modules/$RUNNING_K" ]; then
  die "動いているカーネル $RUNNING_K に対応する /lib/modules がありません。カーネルの版の不整合です。手順書 00-from-jetpack.md の「カーネルの版の不整合を直す」を行ってから、再実行してください。"
fi
echo "カーネル: $RUNNING_K (モジュールと一致)"

# --- 2. 土台 ---
STAGE="2. 土台 (Compose / グループ / veth)"
echo ""
echo "=== $STAGE ==="
docker --version >/dev/null 2>&1 \
  || die "Docker Engine が入っていません。このキットの範囲外なので、先に Docker を入れてください (手順書 01-install.md 参照)。"
if ! docker compose version >/dev/null 2>&1; then
  echo "Compose v2 をユーザー用プラグインとして入れます。"
  mkdir -p "$HOME/.docker/cli-plugins" || die "プラグインのフォルダが作れません。"
  curl -fsSL -o "$HOME/.docker/cli-plugins/docker-compose" \
    https://github.com/docker/compose/releases/download/v2.24.7/docker-compose-linux-aarch64 \
    || die "Compose の取得に失敗しました。"
  chmod +x "$HOME/.docker/cli-plugins/docker-compose"
  docker compose version >/dev/null 2>&1 || die "Compose がまだ通りません。"
fi
if ! id -nG "$TARGET_USER" | grep -qw docker; then
  echo "$TARGET_USER を docker グループに入れます。"
  sudo usermod -aG docker "$TARGET_USER" || die "グループへの登録に失敗しました。"
  echo ""
  echo "グループを今のシェルに効かせるため、一度ログアウトして入り直すか、"
  echo "新しいターミナルでこのスクリプトを再実行してください。"
  exit 0
fi
docker info >/dev/null 2>&1 || die "docker に接続できません。デーモンが動いているか確認してください。"
if ! lsmod | grep -q '^veth'; then
  sudo modprobe veth || die "veth が読み込めません。カーネルの版の不整合が残っている可能性があります (手順書 00-from-jetpack.md 参照)。"
fi
if [ ! -f /etc/modules-load.d/veth.conf ]; then
  echo veth | sudo tee /etc/modules-load.d/veth.conf >/dev/null || die "veth の自動読み込み設定が書けません。"
fi
echo "土台は整っています。"

# --- 3. denpa の導入 ---
if ! done_stage denpa-install; then
  STAGE="3. denpa の導入"
  echo ""
  echo "=== $STAGE ==="
  if [ -f "$DENPA_DIR/compose.yml" ]; then
    echo "~/denpa は既にあるので、install.sh は飛ばします。"
  else
    (cd "$HOME" && curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash) \
      || die "install.sh に失敗しました。手順書 01-install.md の「エラーが出たときの切り分け」を見てください。"
  fi
  (cd "$DENPA_DIR" && docker compose ps) || die "コンテナの状態が確認できません。"
  mark_stage denpa-install
  echo "denpa が入りました。画面は http://$IP:3000 で開きます (localhost では開きません)。"
fi

# --- 4. GPU 化の素材の組み立て ---
STAGE="4. 素材の組み立て"
echo ""
echo "=== $STAGE ==="
# libnvmpi だけは別スクリプト。無ければ案内を出して止まる
if [ ! -f "$FULL/nvmpi-prebuilt/lib/libnvmpi.so.1.0.0" ]; then
  echo ""
  echo "案内: libnvmpi のビルドが必要です。"
  echo "libnvmpi は、FFmpeg から Jetson のエンコーダを使うための橋渡しライブラリで、"
  echo "ホストでビルドしたものだけを使います (理由は手順書 02-gpu-enable.md)。"
  echo "次のスクリプトを実行してから、このスクリプトをもう一度実行してください。"
  echo "済んだ段階は飛ばして、素材の組み立ての続きから進みます。"
  echo ""
  echo "  ~/denpa-nvmpi/kit/scripts/build-libnvmpi.sh"
  exit 0
fi
echo "nvmpi-prebuilt: あり"
# tegra-link (リンク時用)
if [ ! -d "$FULL/tegra-link/tegra" ]; then
  echo "tegra-link を組み立てます。"
  mkdir -p "$BASE" "$FULL/tegra-link"
  rm -rf "$BASE/tegra" "$BASE/tegra-egl"
  cp -a /usr/lib/aarch64-linux-gnu/tegra "$BASE/tegra" || die "tegra のコピーに失敗しました。"
  cp -a /usr/lib/aarch64-linux-gnu/tegra-egl "$BASE/tegra-egl" || die "tegra-egl のコピーに失敗しました。"
  # libv4l2 の symlink は、同じフォルダの libnvv4l2.so を直接指すように直す
  for l in libv4l2.so libv4l2.so.0 libv4l2.so.0.0.999999; do
    if [ -L "$BASE/tegra/$l" ]; then
      ln -sf libnvv4l2.so "$BASE/tegra/$l" || die "libv4l2 の symlink が直せません。"
    fi
  done
  # Debian trixie の libegl1 / libglvnd0 を取得して展開する (インストールはしない)
  EGLWORK="$BASE/.egl-work"
  rm -rf "$EGLWORK" "$BASE/egl"
  mkdir -p "$EGLWORK/lists/partial" "$EGLWORK/debs" "$BASE/egl"
  echo "deb http://deb.debian.org/debian trixie main" > "$EGLWORK/trixie.sources"
  apt-get -o Dir::Etc::sourcelist="$EGLWORK/trixie.sources" -o Dir::Etc::sourceparts="-" \
          -o Dir::State::lists="$EGLWORK/lists" update \
    || die "Debian trixie の取得元に接続できませんでした。手順書 02-gpu-enable.md の tegra-link の節を見て、手作業で .deb を用意してください。"
  (cd "$EGLWORK/debs" \
    && apt-get -o Dir::Etc::sourcelist="$EGLWORK/trixie.sources" -o Dir::Etc::sourceparts="-" \
               -o Dir::State::lists="$EGLWORK/lists" download libegl1 libglvnd0) \
    || die "libegl1 / libglvnd0 の .deb が取得できませんでした。手順書 02-gpu-enable.md の tegra-link の節を見てください。"
  for d in "$EGLWORK"/debs/*.deb; do
    dpkg-deb -x "$d" "$BASE/egl" || die ".deb の展開に失敗しました: $d"
  done
  rm -rf "$EGLWORK"
  cp -a "$BASE/tegra" "$FULL/tegra-link/tegra" || die "tegra-link へのコピーに失敗しました。"
  cp -a "$BASE/tegra-egl" "$FULL/tegra-link/tegra-egl" || die "tegra-link へのコピーに失敗しました。"
  cp -a "$BASE/egl" "$FULL/tegra-link/egl" || die "tegra-link へのコピーに失敗しました。"
fi
echo "tegra-link: あり"
# tegra-runtime (実行時用)
if [ ! -d "$APPIMG/tegra-runtime/usr/lib/aarch64-linux-gnu/tegra" ]; then
  echo "tegra-runtime を組み立てます。"
  RT="$APPIMG/tegra-runtime"
  mkdir -p "$RT/usr/lib/aarch64-linux-gnu" "$RT/usr/share/glvnd/egl_vendor.d" "$RT/glvnd"
  cp -a "$BASE/tegra" "$RT/usr/lib/aarch64-linux-gnu/tegra" || die "tegra-runtime のコピーに失敗しました。"
  cp -a "$BASE/tegra-egl" "$RT/usr/lib/aarch64-linux-gnu/tegra-egl" || die "tegra-runtime のコピーに失敗しました。"
  cp -a /usr/lib/aarch64-linux-gnu/libv4l "$RT/usr/lib/aarch64-linux-gnu/libv4l" || die "libv4l のコピーに失敗しました。"
  # カメラ用のプラグインは libX11 を要求して無関係なので symlink を外す
  rm -f "$RT/usr/lib/aarch64-linux-gnu/libv4l/plugins/nv/libv4l2_nvargus.so"
  cp -a /usr/share/glvnd/egl_vendor.d/10_nvidia.json "$RT/usr/share/glvnd/egl_vendor.d/10_nvidia.json" \
    || die "10_nvidia.json のコピーに失敗しました。"
  EGLLIB="$BASE/egl/usr/lib/aarch64-linux-gnu"
  cp -a "$EGLLIB"/libEGL.so.1.* "$RT/glvnd/libEGL.so.1" || die "libEGL のコピーに失敗しました。"
  cp -a "$EGLLIB"/libGLdispatch.so.0.* "$RT/glvnd/libGLdispatch.so.0" || die "libGLdispatch のコピーに失敗しました。"
fi
echo "tegra-runtime: あり"
# cuda-toolkit / gcc7 (CUDA ビルド用)
if [ ! -d "$FULL/cuda-toolkit/bin" ]; then
  echo "cuda-toolkit と gcc7 を組み立てます。"
  mkdir -p "$FULL/cuda-toolkit/targets/aarch64-linux/lib/stubs" "$FULL/gcc7"
  cp -a /usr/local/cuda-10.2/bin "$FULL/cuda-toolkit/bin" || die "cuda-toolkit のコピーに失敗しました。"
  cp -a /usr/local/cuda-10.2/nvvm "$FULL/cuda-toolkit/nvvm" || die "cuda-toolkit のコピーに失敗しました。"
  cp -a /usr/local/cuda-10.2/targets/aarch64-linux/include "$FULL/cuda-toolkit/targets/aarch64-linux/include" || die "cuda-toolkit のコピーに失敗しました。"
  cp -a /usr/local/cuda-10.2/targets/aarch64-linux/lib/libcudart_static.a "$FULL/cuda-toolkit/targets/aarch64-linux/lib/" || die "cuda-toolkit のコピーに失敗しました。"
  cp -a /usr/local/cuda-10.2/targets/aarch64-linux/lib/libcudart.so* "$FULL/cuda-toolkit/targets/aarch64-linux/lib/" || die "cuda-toolkit のコピーに失敗しました。"
  cp -a /usr/local/cuda-10.2/targets/aarch64-linux/lib/stubs/libcuda.so "$FULL/cuda-toolkit/targets/aarch64-linux/lib/stubs/" || die "cuda-toolkit のコピーに失敗しました。"
  ln -sfn targets/aarch64-linux/include "$FULL/cuda-toolkit/include"
  ln -sfn targets/aarch64-linux/lib "$FULL/cuda-toolkit/lib64"
  mkdir -p "$FULL/gcc7/usr/bin" "$FULL/gcc7/usr/lib/gcc/aarch64-linux-gnu" "$FULL/gcc7/usr/lib/aarch64-linux-gnu" "$FULL/gcc7/usr/include/c++"
  cp -a /usr/bin/gcc-7 /usr/bin/g++-7 /usr/bin/aarch64-linux-gnu-gcc-7 /usr/bin/aarch64-linux-gnu-g++-7 "$FULL/gcc7/usr/bin/" || die "gcc7 のコピーに失敗しました。"
  cp -a /usr/lib/gcc/aarch64-linux-gnu/7 "$FULL/gcc7/usr/lib/gcc/aarch64-linux-gnu/" || die "gcc7 のコピーに失敗しました。"
  cp -a /usr/include/c++/7 "$FULL/gcc7/usr/include/c++/" || die "gcc7 のコピーに失敗しました。"
  for l in libisl.so.19 libmpc.so.3 libmpfr.so.6 libgmp.so.10; do
    cp -a /usr/lib/aarch64-linux-gnu/$l* "$FULL/gcc7/usr/lib/aarch64-linux-gnu/" || die "gcc7 のライブラリ $l のコピーに失敗しました。"
  done
  cp -a /usr/include "$FULL/gcc7/bionic-include" || die "gcc7 のヘッダのコピーに失敗しました。"
  rm -rf "$FULL/gcc7/bionic-include/c++"
fi
echo "cuda-toolkit / gcc7: あり"
# ffmpeg-tee (ライブ配布のラッパー。ホストでビルドする)
if [ ! -f "$APPIMG/ffmpeg-tee" ]; then
  echo "ffmpeg-tee をビルドします。"
  command -v gcc >/dev/null 2>&1 || die "gcc がありません。"
  gcc -O2 -o "$APPIMG/ffmpeg-tee" "$KIT/docker/ffmpeg-tee.c" || die "ffmpeg-tee のビルドに失敗しました。"
fi
echo "ffmpeg-tee: あり"
# ffprobe-strip (ffprobe の stdout から印字を取り除くラッパー。ホストでビルドする)
if [ ! -f "$APPIMG/ffprobe-strip" ]; then
  echo "ffprobe-strip をビルドします。"
  command -v gcc >/dev/null 2>&1 || die "gcc がありません。"
  gcc -O2 -o "$APPIMG/ffprobe-strip" "$KIT/docker/ffprobe-strip.c" || die "ffprobe-strip のビルドに失敗しました。"
fi
echo "ffprobe-strip: あり"
# asicen-child-wrap (新版エージェントで PX-W3U2 を開くためのラッパー。
# エージェントのコンテナはシェルが無い distroless なので静的リンクにし、
# 本番の override の volumes でエージェントへ差し込む。置き場所はキットの
# docker フォルダで、本番 override の volumes の指し先と揃える)
if [ ! -f "$KIT/docker/asicen-child-wrap" ]; then
  echo "asicen-child-wrap をビルドします。"
  command -v gcc >/dev/null 2>&1 || die "gcc がありません。"
  gcc -O2 -static -o "$KIT/docker/asicen-child-wrap" "$KIT/docker/asicen-child-wrap.c" || die "asicen-child-wrap のビルドに失敗しました。"
fi
echo "asicen-child-wrap: あり"
mark_stage materials

# --- 5. 自前イメージの作成 ---
if ! done_stage build; then
  STAGE="5. 自前イメージの作成"
  echo ""
  echo "=== $STAGE (build-images.sh $VER) ==="
  bash "$KIT/scripts/build-images.sh" "$VER" \
    || die "イメージが作れませんでした。パッチが当たらない場合は手順書 03-update.md の「パッチが当たらないとき」を見てください。"
  mark_stage build
fi

# --- 6. 確認 ---
STAGE="6. ffmpeg イメージの確認"
echo ""
echo "=== $STAGE ==="
VERIFY_LOG="$STATE_DIR/verify-ffmpeg.log"
docker run --rm --device /dev/nvmap --device /dev/nvhost-msenc \
  -v "$KIT/scripts/verify-ffmpeg-image.sh:/verify.sh:ro" \
  "denpa-ffmpeg-nvmpi:$VER" bash /verify.sh > "$VERIFY_LOG" 2>&1 || true
grep -q "h264_nvmpi" "$VERIFY_LOG" && grep -q "hevc_nvmpi" "$VERIFY_LOG" \
  || { cat "$VERIFY_LOG"; die "ffmpeg イメージに nvmpi エンコーダが見えません。ログは $VERIFY_LOG です。"; }
echo "h264_nvmpi / hevc_nvmpi が見えました。"

STAGE="6. 検証スタックでの確認"
echo ""
echo "=== $STAGE ==="
mkdir -p "$STACK_DIR"
if [ ! -f "$STACK_DIR/compose.yml" ]; then
  cp "$KIT/docker/compose.verify.yml" "$STACK_DIR/compose.yml" || die "検証スタックの compose が置けません。"
  sed -i "s|TRUSTED_NETWORKS: .*|TRUSTED_NETWORKS: $TRUSTED|" "$STACK_DIR/compose.yml" \
    || die "TRUSTED_NETWORKS が書けませんでした。"
fi
sed -i -E "s|image: denpa-nvmpi:[0-9]+\.[0-9]+\.[0-9]+|image: denpa-nvmpi:$VER|" "$STACK_DIR/compose.yml" \
  || die "検証スタックのタグが書き換えられませんでした。"
(cd "$STACK_DIR" && docker compose up -d) || die "検証スタックが起動しませんでした。"
LINE=$(wait_log denpa-nvmpi-denpa-1 "hwenc" 90) \
  || { (cd "$STACK_DIR" && docker compose down); die "検証スタックで hwenc の表示が出ませんでした。"; }
echo "$LINE"
echo ""
echo "ブラウザで次のページを開いて、録画設定に"
echo "「nvmap (Jetson): Jetson (nvmpi): H.265 / H.264」と出ているか見てください。"
echo "  http://$IP:3001/settings/recording"
if ! confirm "表示を確認できましたか"; then
  (cd "$STACK_DIR" && docker compose down)
  echo "検証で止めました。本番にはまだ触っていません。"
  exit 0
fi
(cd "$STACK_DIR" && docker compose down) || true
mark_stage verified

# --- 7. バックアップと本番切り替え ---
STAGE="7. バックアップ"
echo ""
echo "=== $STAGE ==="
BK="$BASE/backup/$(date +%Y%m%d-%H%M%S)-initial-$VER"
mkdir -p "$BK" || die "バックアップ先が作れません: $BK"
if [ -f "$DENPA_DIR/compose.override.yml" ]; then
  cp "$DENPA_DIR/compose.override.yml" "$BK/compose.override.yml" || die "override のコピーに失敗しました。"
fi
for v in denpa_denpa-data denpa_denpa-recorded denpa_denpa-library; do
  if docker volume inspect "$v" >/dev/null 2>&1; then
    echo "ボリューム $v を保存しています..."
    docker run --rm -v "$v":/media:ro -v "$BK":/out --entrypoint sh denpa-builder \
      -c "tar czf /out/$v.tar.gz -C /media ." || die "ボリューム $v のバックアップに失敗しました。"
  fi
done
echo "バックアップ先: $BK"

STAGE="7. 本番の切り替え"
echo ""
echo "=== $STAGE ==="
cp "$KIT/docker/compose.override.prod.yml" "$DENPA_DIR/compose.override.yml" \
  || die "override が置けませんでした。"
sed -i -E "s|image: denpa-nvmpi:[0-9]+\.[0-9]+\.[0-9]+|image: denpa-nvmpi:$VER|" "$DENPA_DIR/compose.override.yml" \
  || die "override のタグが書き換えられませんでした。"
sed -i -E "s|image: ghcr.io/danything/denpa-agent:[0-9]+\.[0-9]+\.[0-9]+|image: ghcr.io/danything/denpa-agent:$AGENT_VER|" "$DENPA_DIR/compose.override.yml" \
  || die "override のエージェントのタグが書き換えられませんでした。"
(cd "$DENPA_DIR" && docker compose config | grep -A12 "denpa:") || die "compose の確認ができませんでした。"
echo ""
confirm "本番を自前イメージ (denpa-nvmpi:$VER) に切り替えますか" \
  || { echo "切り替えずに終わります。override は置いた状態になっています。"; exit 0; }
(cd "$DENPA_DIR" && docker compose up -d denpa) || die "本番の denpa を起動できませんでした。"
LINE=$(wait_log denpa-denpa-1 "hwenc" 90) || die "本番で hwenc の表示が出ませんでした。docker logs denpa-denpa-1 を確認してください。"
echo "$LINE"
CODE=""
for i in $(seq 1 20); do
  CODE=$(curl -s -o /dev/null -w "%{http_code}" "http://$IP:3000/api/health" || true)
  [ "$CODE" = "200" ] && break
  sleep 3
done
[ "$CODE" = "200" ] || die "本番の応答確認ができませんでした (http://$IP:3000/api/health -> $CODE)。"
mark_stage switched

echo ""
echo "できました: 本番は denpa $VER (denpa-nvmpi:$VER) で GPU エンコードできます。"
echo "バックアップ: $BK"
echo "最後に、ライブ視聴と録画を1本ずつ試して、再生中に次のコマンドで"
echo "ffmpeg の引数に h264_nvmpi / hevc_nvmpi があることを見てください。"
echo "  pgrep -af ffmpeg"
echo "戻すときは ~/denpa/compose.override.yml の image: と devices: と volumes: を"
echo "消して docker compose up -d denpa を実行すると公式イメージに戻ります。"
