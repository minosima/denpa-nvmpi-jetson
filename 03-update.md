# 3. denpa を更新した後、GPU を再び使えるようにする

## 前提: 更新の仕組みと、自前イメージとの関係

denpa の更新は install.sh の再実行です（`curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash`）。
install.sh は `~/denpa/compose.yml` を上書きしますが、`compose.override.yml` には触らず、
エージェントとの合言葉（AGENT_PAIR_TOKEN）も変わりません。

本番は override でイメージを `denpa-nvmpi:<版>` に固定してあるため、**install.sh を実行した
だけでは動くアプリは変わりません**。新しい版の自前イメージを作り、override のタグを
上げて初めて更新されます。順番は「公式の更新 → 自前イメージの作り直し → 検証 → 切り替え」です。

版は毎回追う必要はありません。必要なときにまとめて上げる運用で問題ありません。

## 手順

通常は、対話式の更新スクリプトを実行すれば済みます。

```bash
~/denpa-nvmpi/kit/scripts/update-denpa.sh
```

聞かれるのは、最初に表示される注意事項（全体で 20 分前後かかり、途中で
本番が 2 回再起動して、その間は録画・視聴ができません）への同意、
更新先の版（候補は GitHub で確認した最新）、このマシンの
LAN の IP アドレス（確認用 URL のため）、ボリュームのバックアップを取るか
（候補は「取らない」。更新でボリュームが消えることはなく、万一データベースが
壊れても録画ファイル自体は動画ファイルとして再生できます。戻せなくなるのは
ライブラリ情報です）、検証の目視確認と本番切り替えの可否だけです。スクリプトは以下の手順を順に行い、失敗したら段階の名前を
出して止まります。本番が切り替わるのは、最後の確認に y と答えた後だけです。
以下は、その内訳と、手作業で行う場合の手順です。

## 実行例（2026-11-30、本番の v2.63.0 → v2.68.0 更新）

update-denpa.sh を本番で実行し、最後まで通ることを確認しました。なお、この
実行で使ったのは、バックアップを常に取る版のスクリプトです。その後、
バックアップを取るかどうかを聞く版（既定は取らない）に直し、同じ
2026-11-30 の v2.68.0 → v2.68.2 更新で通しの実行を確認しました
（バックアップは「取らない」で実施。v2.68.0 から v2.68.2 では DB の
マイグレーションは増えていません）。さらにその後、最初に注意事項を
表示して進めてよいか聞く形に直しています。この注意事項の表示だけは、
まだ通しの実行をしていません。途中で出るエラーメッセージのうち、
次のものは想定内で、無視して問題ありません。

- 段階1の install.sh で、自前イメージ denpa-nvmpi の pull が
  「pull access denied for denpa-nvmpi」と出て止まる（公開されていない
  イメージのため。スクリプトはその前提で続行します）
- 検証スタックのログに「エージェントがありません」と出る（検証用は
  チューナーを繋がない構成のため）

段階4の確認は、検証用アドレス `http://<LAN の IP>:3001/settings/recording` を
ブラウザで開いて行います。録画設定に「nvmap (Jetson): Jetson (nvmpi):
H.265 / H.264」と出ていれば正常です。この検証用アドレスは、確認が済むと
検証スタックが止められて使えなくなります（本番はポート 3000 です）。

### 更新後にライブ視聴の調子が悪いとき

2026-11-30 の v2.68.2 更新の後、ライブ視聴でコマ落ちと画質の劣化が
出たことがあります。コーデック（H.264 / H.265）を切り替えるか、
解像度を切り替えると復旧しました。調子が悪いときは、まずこの
切り替えを試してください。

### Jetson Nano作業: 公式の更新を入れる

```bash
curl -fsSL https://raw.githubusercontent.com/danything/denpa/main/install.sh | bash
```

install.sh は途中で `docker compose pull` を実行します。自前イメージ
`denpa-nvmpi:<版>` は手元にしか無いイメージなので、そこで
「pull access denied for denpa-nvmpi」と出て止まります（2026-11-28 に v2.63.0 で実測、
終了コード18）。**本番は止まりません**（pull の段階で失敗するので、動いている
コンテナには触りません）。compose.yml は新しい版に書き換わった状態で残ります。

止まったら、エージェントだけ pull してから全体を上げ直して仕上げます。

```bash
cd ~/denpa
docker compose pull tuner-agent
docker compose up -d
```

この時点では本番の denpa は自前イメージのまま動き続けます（compose.yml が
新しくなっても、override のイメージ指定が優先されます）。

### Jetson Nano作業: 新しい版の自前イメージを作る

```bash
~/denpa-nvmpi/kit/scripts/build-images.sh <新しい版>
```

例: denpa 2.63.0 なら `build-images.sh 2.63.0`。所要は ffmpeg を作り直す場合で
約45分です。ffmpeg 側が前回と同じ版・同じ設定なら Docker の層キャッシュが効いて、
数分で終わります（v2.63.0 のとき実測）。
スクリプトは版のタグ（`v<版>`）でソースを取り直し、パッチを当て直して、3イメージを
新しい版のタグで作ります。素材（libnvmpi・Tegra ライブラリ・ffmpeg-tee）は版と
無関係なので、作り直しません。

### Jetson Nano作業: 検証用スタックで確かめる

`~/denpa-nvmpi/stack/compose.yml` の image を `denpa-nvmpi:<新しい版>` に書き換えます。

```bash
cd ~/denpa-nvmpi/stack
docker compose up -d
docker logs denpa-nvmpi-denpa-1 | grep hwenc
```

「[hwenc] デバイスが 1 個見つかり、1 個で GPU エンコードできます」と出て、
`http://<LAN の IP>:3001/settings/recording` に「nvmap (Jetson): Jetson (nvmpi): H.265 / H.264」
と表示されることを確認します。余裕があれば、録画や変換を1本試して GPU で処理されることも
見ておきます。確認が済んだら検証スタックは止めておきます（ボリュームは残ります）。

```bash
docker compose down
```

### Jetson Nano作業: 本番を切り替える

切り替え前に、本番のボリュームのバックアップを取るかどうかを確認します
（既定は取らない。update-denpa.sh も同じ動きです。取る場合は 02 の
「バックアップを取る」と同じ方法で取ります）。新しい版は DB のマイグレーションを
足すことがあり（v2.63.0 では 0050・0051 が増えた）、マイグレーションが適用された
後の DB では前の版のイメージが起動時の DB 検証で落ちる可能性があります。
その場合、戻すにはイメージのタグだけでなく、ボリュームのバックアップからの
復元が要ります。バックアップを取っていないときは、その復元はできません
（録画ファイル自体はボリュームに残ります）。

`~/denpa/compose.override.yml` の image のタグを新しい版に書き換えます。

```bash
cd ~/denpa
docker compose up -d denpa
docker logs denpa-denpa-1 | grep hwenc
curl -s -o /dev/null -w "%{http_code}\n" http://<LAN の IP>:3000/api/health
```

### 戻し方

override のタグを前の版に戻して `docker compose up -d denpa` を実行します。
前の版のイメージが残っている限り、それで戻ります。公式イメージに戻すときは
override の `image:` と `devices:` と `volumes:`（NVENC ファームウェアのマウント。
2026-11-27 に必須と判明し、02-gpu-enable.md に理由を記載）を消して同じコマンドを実行します。

## パッチが当たらないとき

上流の変更でパッチが当たらなくなった場合、スクリプトはその段階で止まります。
慌てず、どちらのパッチかを見分けてください。

### アプリ側パッチ（denpa-nvmpi-app.patch）が当たらない

対象は v2.63.0 の時点で19ファイルです。まとまりは4つあります。

- nvmpi 本体: `src/lib/hw.ts`、`src/lib/server/config.ts`、`src/lib/server/hwenc.ts`
- デインターレース切替と申告: `src/lib/server/settings.ts`、`src/lib/server/live.ts`、
  `src/lib/server/encoder.ts`、`src/routes/settings/recording/` の2ファイル
- コマ数測定の CUDA 化: `src/lib/server/fps.ts`、`src/lib/server/encoder.ts`
  （`encoder.ts` はデインターレースと共用）
- コーデック全表示と解像度の固定: `src/lib/live-choice.ts`、`src/lib/player/core.svelte.ts`、
  `src/lib/components/player/` の3ファイル、`src/lib/server/viewing.ts`、
  `src/routes/live/` の3ファイル、`src/routes/chase/[id]/+page.svelte`

新しい版のソースで対象ファイルがどう変わったかを見て、追加分を当て直し、
差分を取り直してキットのパッチを差し替えます。

```bash
cd ~/denpa-nvmpi/work-<版>/src
git diff -- . ':(exclude)bun.lock' > ~/denpa-nvmpi/kit/patches/denpa-nvmpi-app.patch
```

（当て直した後の状態で `git diff` を取ると、新しいパッチになります。
bun.lock はビルドや実行のたびに変わるだけのものなので、パッチには含めません。
含めたままだと、次の版で bun.lock の部分だけ当たらずに全体が失敗します
（2026-11-30 に v2.68.0 で実測。ソース18ファイルはそのまま当たりました））

### ffmpeg 側パッチ（ffmpeg-nvmpi.patch）が当たらない、または組み上がらない

FFmpeg の版が上がっている可能性があります。見る場所は2つです。

- `docker/Dockerfile.ffmpeg-nvmpi` の `FFMPEG_VERSION` と、コーデック・フィルタの一覧が、
  新しい版の denpa の Dockerfile（ffmpeg 段）と合っているか
- パッチの当たる場所（configure、libavcodec/Makefile、libavcodec/allcodecs.c の周辺）が
  新しい FFmpeg でどう変わったか

## エージェントの版に注意（v2.63.0 の asicen 問題）

サーバとエージェントは別々に版が上がります。**v2.63.0 のエージェントは PX-W3U2 を
開けません**（2026-11-28 実測）。エージェントが asicen-userland の子プロセスを
`--device` だけで起動するところ、子の側が「--device requires --instance」と
エラーを返して終了します。そのため、当面は override でエージェントだけ
2.61.0 に固定しています（サーバ 2.63.0 との組み合わせは動作確認済み）。

```yaml
  tuner-agent:
    image: ghcr.io/danything/denpa-agent:2.61.0
```

エージェントの新しい版が出たら、まず検証環境か短時間の差し替えで選局できるかを
確かめてから、この固定を外してください。

### DB のマイグレーションが増えていても大丈夫な理由

アプリは一式（build・drizzle・server.js など）を差し替える作りなので、版の途中で
マイグレーションが増えていても、コードとマイグレーションは常に同じ版で揃います。
build だけを差し替えると、コードが求める列をマイグレーションが作らず、起動時の
DB 検証で落ちます（2.61.0 で 0049 が増えたときに実測）。
