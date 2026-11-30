#!/bin/bash
# denpa を新しい版に更新する (対話式)。
#
# このスクリプトは、2026-11-30 に本番の更新 (v2.63.0 → v2.68.0 と
# v2.68.0 → v2.68.2) で最後まで通った実績があります。ただし、それは
# 今後の更新でも成功を保証するものではありません。上流 (denpa や
# FFmpeg) の変更で、パッチが当たらなくなることなどがあり得ます。
#
# 使い方 (Jetson Nano のターミナルで):
#   ~/denpa-nvmpi/kit/scripts/update-denpa.sh
#
# 実行すると、途中で必要事項を聞きます。どれも、表示されている候補で
# よければ Enter だけで進みます。
#   - 最初に注意事項 (所要時間と、録画・視聴が止まるタイミング) を
#     表示して、進めてよいか
#   - 更新先の版 (候補は GitHub で確認した最新の版)
#   - このマシンの LAN の IP アドレス (確認用の URL に使います)
#   - ボリュームのバックアップを取るか (候補は「取らない」)
#   - 検証スタックをブラウザで確認したか、本番を切り替えてよいか
#
# やること (手順書 03-update.md の手順を、そのままスクリプトにしたもの):
#   1. 公式の更新 (install.sh)。自前イメージは pull できないので途中で
#      止まるのが正常です。エージェントだけ pull して上げ直します。
#      この間も本番は自前イメージのまま動き続けます
#   2. override の控えと、本番のボリューム3つのバックアップ
#      (バックアップは取るか聞きます。候補は「取らない」です。
#      取る場合は ~/denpa-nvmpi/backup/<日時>-pre-<版>/ に保存)
#   3. 新しい版の自前イメージ作成 (build-images.sh。ffmpeg が前回と
#      同じなら層キャッシュが効いて数分で終わります)
#   4. 検証スタック (ポート 3001) で GPU 認識を確認。設定画面の表示は
#      ブラウザで見て、結果を聞かれたら答えてください
#   5. 本番の切り替え (override のタグ書き換え → 起ち上げ → 応答確認)
#
# 途中で失敗したら、どの段階かを表示して止まります。本番が新しい版に
# 切り替わるのは、5 の確認に y と答えた後だけです。エージェントの版の
# 固定 (compose.override.yml の tuner-agent の image) には触りません。
set -uo pipefail

DENPA_DIR="$HOME/denpa"
BASE="$HOME/denpa-nvmpi"
STACK_DIR="$BASE/stack"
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

wait_log() { # wait_log <コンテナ> <探す文字> <最大秒数> -> 見つけた行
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

echo "=== denpa の更新 (対話式) ==="
[ -d "$DENPA_DIR" ] || die "~/denpa がありません。"
docker info >/dev/null 2>&1 || die "docker に接続できません。"

CUR=$(grep -oE 'denpa-nvmpi:[0-9]+\.[0-9]+\.[0-9]+' "$DENPA_DIR/compose.override.yml" 2>/dev/null | head -1 | cut -d: -f2 || true)
echo "現在の本番: denpa-nvmpi ${CUR:-不明}"

echo ""
echo "注意事項:"
echo "  - 全体で 20 分前後かかります"
echo "  - 途中で本番の denpa が 2 回再起動します。その間 (各回、数分程度) は"
echo "    録画・視聴ができません"
echo "  - 予約録画がこの時間帯と重なる場合は、重ならない時間に実行してください"
confirm "このまま更新を進めますか" || { echo "中止しました。何も変更していません。"; exit 0; }

LATEST=$(git ls-remote --tags https://github.com/danything/denpa.git 2>/dev/null \
  | grep -oE 'refs/tags/v[0-9]+\.[0-9]+\.[0-9]+$' | sed 's|refs/tags/v||' | sort -V | tail -1 || true)
VER=$(ask "更新先の版を入力してください" "${LATEST:-$CUR}")
echo "$VER" | grep -qE '^[0-9]+\.[0-9]+\.[0-9]+$' || die "版の形が違います: $VER"
if [ "$VER" = "$CUR" ]; then
  die "更新先が現在の版と同じです ($VER)。"
fi

IP_DEFAULT=$(ip -4 -o addr show dev eth0 2>/dev/null | awk '{split($4, a, "/"); print a[1]}' | head -1)
[ -n "$IP_DEFAULT" ] || IP_DEFAULT=$(hostname -I 2>/dev/null | awk '{print $1}')
IP=$(ask "このマシンの LAN の IP アドレス (確認用 URL に使います)" "$IP_DEFAULT")

AGENT_PIN=$(grep -oE 'denpa-agent:[0-9]+\.[0-9]+\.[0-9]+' "$DENPA_DIR/compose.override.yml" 2>/dev/null | head -1 || true)
echo ""
echo "更新先: $CUR -> $VER"
echo "確認用 URL: http://$IP:3000 (本番) / http://$IP:3001 (検証)"
echo "エージェントの固定: ${AGENT_PIN:-なし} (このスクリプトでは変更しません)"
confirm "この内容で更新を始めますか" || { echo "やめました。何も変更していません。"; exit 0; }

# --- 1. 公式の更新 ---
STAGE="1. 公式の更新 (install.sh)"
echo ""
echo "=== $STAGE ==="
echo "install.sh は自前イメージ denpa-nvmpi を pull できずに止まりますが、それが正常です。"
(cd "$HOME" && curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash) || true
(cd "$DENPA_DIR" && docker compose pull tuner-agent) || die "tuner-agent の pull に失敗しました。"
(cd "$DENPA_DIR" && docker compose up -d) || die "docker compose up -d に失敗しました。"
echo "公式の更新が入りました。本番はまだ denpa-nvmpi $CUR で動いています。"

# --- 2. バックアップ ---
STAGE="2. バックアップ"
echo ""
echo "=== $STAGE ==="
BK="$BASE/backup/$(date +%Y%m%d-%H%M%S)-pre-$VER"
mkdir -p "$BK" || die "バックアップ先が作れません: $BK"
cp "$DENPA_DIR/compose.override.yml" "$BK/compose.override.yml" || die "override のコピーに失敗しました。"
BK_DONE=""
echo "ボリューム (データベースと録画ファイル) のバックアップを取るか聞きます。"
echo "取らなくても、更新でボリュームが消えることはありません。万一データベースが"
echo "壊れても、録画ファイル自体は動画ファイルとして取り出して再生できます。"
echo "ただし、denpa のライブラリ情報 (番組名やサムネイルなど) は戻せなくなります。"
echo "バックアップには、ライブラリの大きさによっては数分から十数分かかります。"
if confirm "ボリュームのバックアップを取りますか (通常は不要です)"; then
  for v in denpa_denpa-data denpa_denpa-recorded denpa_denpa-library; do
    echo "ボリューム $v を保存しています..."
    docker run --rm -v "$v":/media:ro -v "$BK":/out --entrypoint sh denpa-builder \
      -c "tar czf /out/$v.tar.gz -C /media ." || die "ボリューム $v のバックアップに失敗しました。"
  done
  BK_DONE="1"
  echo "バックアップ先: $BK"
else
  echo "バックアップを取らずに進みます。"
fi

# --- 3. 自前イメージの作成 ---
STAGE="3. 自前イメージの作成"
echo ""
echo "=== $STAGE (build-images.sh $VER) ==="
bash "$BASE/kit/scripts/build-images.sh" "$VER" \
  || die "イメージが作れませんでした。パッチが当たらない場合は手順書 03-update.md の「パッチが当たらないとき」を見てください。本番はまだ $CUR のままです。"

# --- 4. 検証スタック ---
STAGE="4. 検証スタックでの確認"
echo ""
echo "=== $STAGE ==="
sed -i -E "s|image: denpa-nvmpi:[0-9]+\.[0-9]+\.[0-9]+|image: denpa-nvmpi:$VER|" "$STACK_DIR/compose.yml" \
  || die "検証スタックの compose.yml を書き換えられませんでした。"
(cd "$STACK_DIR" && docker compose up -d) || die "検証スタックが起動しませんでした。"
LINE=$(wait_log denpa-nvmpi-denpa-1 "hwenc" 90) \
  || { (cd "$STACK_DIR" && docker compose down); die "検証スタックで hwenc の表示が出ませんでした。本番はまだ $CUR のままです。"; }
echo "$LINE"
echo ""
echo "ブラウザで次のページを開いて、録画設定に"
echo "「nvmap (Jetson): Jetson (nvmpi): H.265 / H.264」と出ているか見てください。"
echo "  http://$IP:3001/settings/recording"
if ! confirm "表示を確認できましたか"; then
  (cd "$STACK_DIR" && docker compose down)
  echo "検証で止めました。本番はまだ $CUR のままです。"
  exit 0
fi
(cd "$STACK_DIR" && docker compose down) || true
echo "検証スタックを止めました。"

# --- 5. 本番の切り替え ---
STAGE="5. 本番の切り替え"
echo ""
echo "=== $STAGE ==="
echo "~/denpa/compose.override.yml の denpa-nvmpi のタグを $CUR から $VER に書き換えます。"
confirm "本番を $VER に切り替えますか" || { echo "切り替えずに終わります。本番は $CUR のままです。"; exit 0; }
sed -i -E "s|image: denpa-nvmpi:[0-9]+\.[0-9]+\.[0-9]+|image: denpa-nvmpi:$VER|" "$DENPA_DIR/compose.override.yml" \
  || die "override を書き換えられませんでした。"
grep -q "denpa-nvmpi:$VER" "$DENPA_DIR/compose.override.yml" || die "override に新しいタグが入っていません。"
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

echo ""
echo "できました: 本番は denpa $VER (denpa-nvmpi:$VER) で動いています。"
if [ -n "$BK_DONE" ]; then
  echo "バックアップ: $BK"
fi
echo "戻すときは、override のタグを $CUR に戻して ~/denpa で docker compose up -d denpa を実行します。"
echo "新しい版の DB では旧版が起動できない場合があります。そのときはバックアップの"
echo "ボリューム tar.gz から復元してから戻してください。"
if [ -z "$BK_DONE" ]; then
  echo "今回はバックアップを取っていないので、その場合は DB を旧の状態には戻せません。"
  echo "録画ファイル自体はボリュームに残るので、動画ファイルとして取り出して再生できます。"
fi
echo "エージェントが作り直されていたら、選局できるか一度確認しておくと安心です。"
