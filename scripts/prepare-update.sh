#!/bin/bash
# denpa の新しい版への更新を、本番の入れ替えの直前まで非対話で進める。
#
# 使い方 (Jetson Nano のターミナルで):
#   ~/denpa-nvmpi/kit/scripts/prepare-update.sh <denpaの版>
#   例: ~/denpa-nvmpi/kit/scripts/prepare-update.sh 2.72.0
#   (引数は denpa の版。git のタグは v2.72.0 の形なので、v は付けない)
#   確認用 URL の LAN IP は自動で拾う。違う IP を使いたいときは
#   LAN_IP=<このマシンの LAN IP> のように環境変数で指定する。
#
# やること (手順書 03-update.md の手順のうち、入れ替えの前まで):
#   0. 前提の確認: 本番で処理待ち・実行中のジョブが無いことと、空き容量。
#      ジョブがある場合は何もせず止まる (ビルドは CPU を長時間使うため、
#      エンコードや視聴と重ねない)。録画の最中でないことも、実行する人が
#      確かめてから実行すること (段階 1 で本番コンテナが作り直される
#      場合があり、その録画が切れる可能性がある)
#   1. 公式の更新 (install.sh)。自前イメージは pull できないので途中で
#      止まるのが正常。エージェントだけ pull して上げ直す。この間も本番の
#      アプリは自前イメージのまま (override が版を固定しているため)
#   2. 新しい版の自前イメージ作成 (build-images.sh に委ねる。所要は
#      ffmpeg を作り直す場合で約 45 分、層キャッシュが効けば数分。
#      パッチが当たらなければ、そこで止まる = 先にパッチの移植が要る)
#   3. 検証スタック (ポート 3001) で起動し、hwenc の行と応答を確認して
#      止める
#
# やらないこと:
#   - 本番の入れ替え (世代スナップショットの作成、override のタグ
#     書き換え、docker compose up -d denpa) は行わない。最後に残りの
#     手順を表示するので、内容を確認してから人が行う
#   - libnvmpi や Tegra ライブラリなどの素材の作り直し (版と無関係の
#     ため。03-update.md 参照)
#
# 途中で失敗したら、段階の名前を出して止まる。本番のアプリは最後まで
# 今の版のまま動き続ける。
set -uo pipefail

VER="${1:?使い方: prepare-update.sh <denpaの版> (例: 2.72.0。v は付けない)}"
BASE="$HOME/denpa-nvmpi"
KIT="$BASE/kit"
DENPA_DIR="$HOME/denpa"
STACK="$BASE/stack"
LAN_IP="${LAN_IP:-$(hostname -I | awk '{print $1}')}"

fail() { echo "止まりました: $1" >&2; exit 1; }

echo "=== [0/3] 前提の確認 (denpa v$VER への更新の準備) ==="
[ -d "$KIT/scripts" ] || fail "キットが $KIT にありません"
[ -f "$KIT/patches/denpa-nvmpi-app.patch" ] || fail "アプリ側パッチがありません: $KIT/patches/denpa-nvmpi-app.patch"
[ -d "$STACK" ] || fail "検証スタックがありません: $STACK"
docker ps --format '{{.Names}}' | grep -qx 'denpa-denpa-1' \
  || fail "本番の denpa コンテナ (denpa-denpa-1) が動いていません"
jobs=$(docker exec denpa-denpa-1 bun -e '
const { Database } = require("bun:sqlite");
const db = new Database("/data/denpa.db", { readonly: true });
const rows = db.query("SELECT id, state FROM encode_jobs WHERE state IN (?,?)").all("queued", "running");
console.log(JSON.stringify(rows));
') || fail "本番のジョブ状態を確認できませんでした"
[ "$jobs" = "[]" ] || fail "本番に処理待ち・実行中のジョブがあります: $jobs (終わってから実行してください)"
free_gb=$(df -BG --output=avail "$HOME" | tail -1 | tr -dc '0-9')
[ "${free_gb:-0}" -ge 10 ] || fail "空き容量が ${free_gb}GB しかありません (目安として 10GB 以上要ります)"
echo "本番にジョブはありません。空き容量 ${free_gb}GB。確認用の LAN IP: $LAN_IP"

echo "=== [1/3] 公式の更新 (install.sh) ==="
curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash
# install.sh は自前イメージの pull で止まるのが正常 (03-update.md)。
# エージェントだけ pull して上げ直して仕上げる
(cd "$DENPA_DIR" && docker compose pull tuner-agent && docker compose up -d) \
  || fail "公式の更新の仕上げ (エージェントの pull と上げ直し)"
code=$(curl -s -o /dev/null -w "%{http_code}" "http://$LAN_IP:3000/api/health" || true)
[ "$code" = "200" ] || fail "本番の応答確認が $code でした (200 を期待)"
echo "本番は今の版のまま応答しています (health 200)"

echo "=== [2/3] 自前イメージの作成 (build-images.sh $VER) ==="
"$KIT/scripts/build-images.sh" "$VER" \
  || fail "自前イメージの作成 (build-images.sh)。パッチが当たらない場合は、先にパッチの移植が必要です (03-update.md の「パッチが当たらないとき」)"

echo "=== [3/3] 検証スタックで確認 (ポート 3001) ==="
sed -i "s|image: denpa-nvmpi:.*|image: denpa-nvmpi:$VER|" "$STACK/compose.yml"
grep -q "image: denpa-nvmpi:$VER" "$STACK/compose.yml" \
  || fail "検証スタックのイメージ指定を $VER に書き換えられませんでした: $STACK/compose.yml"
(cd "$STACK" && docker compose up -d) || fail "検証スタックの起動"
code=""
for i in $(seq 1 30); do
  code=$(curl -s -o /dev/null -w "%{http_code}" "http://$LAN_IP:3001/api/health" || true)
  [ "$code" = "200" ] && break
  sleep 4
done
# hwenc の行は応答開始より数秒遅れて出る (実測で約 4 秒)。応答だけ見て
# すぐ探すと取りこぼすので、最大約 60 秒は待ちながら探す
hwenc=""
for i in $(seq 1 15); do
  hwenc=$( (cd "$STACK" && docker compose logs --no-color 2>/dev/null) | grep -m1 "hwenc" || true)
  [ -n "$hwenc" ] && break
  sleep 4
done
(cd "$STACK" && docker compose down >/dev/null 2>&1 || true)
[ "$code" = "200" ] || fail "検証スタックの応答確認が $code でした (200 を期待)"
[ -n "$hwenc" ] || fail "検証スタックのログに hwenc の行がありませんでした"
echo "検証スタックの hwenc: $hwenc"

cat <<EOF

ここまでで止まります。本番は今の版のまま動いています。
残りは入れ替えだけです。内容を確認してから、手順書 03-update.md の
「Jetson Nano作業: 本番を切り替える」を行ってください
(世代スナップショット → ~/denpa/compose.override.yml のタグを $VER に
書き換え → docker compose up -d denpa → hwenc と health の確認)。
設定画面をブラウザで見たい場合は、検証スタックをもう一度上げると
http://$LAN_IP:3001/settings/recording で確認できます。
EOF
