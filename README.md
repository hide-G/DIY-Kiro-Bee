# DIY Kiro Bee ⌚ 腕時計型AIボイスレコーダー

M5Stack Core2 v1.1 + Watch Dev Kit と AWS で作る、Bee 風のAIノートテイカー。
録音すると自動で文字起こし・要約され、デバイス画面とデモサイトに表示されます。
JAWS-UG 神戸 #16「合言葉はBee」(2026-12-12) の LT デモ用です。

> **個人が趣味で作った非公式の DIY プロジェクトです。** AWS の Kiro や Amazon の Bee の公式製品・公式サービスではなく、両社とは関係ありません。名前の「DIY」は、公式ではなく手作りであることを示しています。

```
 ┌────────────┐ ① POST /recordings        ┌─────────────────────────┐
 │ Core2 v1.1 │ ─────────────────────────▶ │ API Gateway (APIキー)    │
 │ (腕時計)   │ ◀───── 録音ID+署名付きURL ─ │  └ Lambda: api           │
 │            │ ② PUT WAV (HTTPS)          └─────────────────────────┘
 │ 録音(PSRAM)│ ─────────────────────────▶  S3  recordings/{id}.wav
 │            │                                   │ ObjectCreated
 │            │                             Lambda: start_transcribe
 │            │                                   ▼
 │            │                             Amazon Transcribe (ja-JP)
 │            │                                   │ EventBridge: ジョブ完了
 │            │                             Lambda: summarize ── Bedrock(選択式)
 │ ③ 2秒おきに │                                   │
 │ GET /recordings/{id} ◀── status/文字起こし/要約 ┤  S3 items/{id}.json   → デモサイト
 └────────────┘                                   └  S3 notes/{id}.md      → Quick / Kiro Crew
```

- 処理はデバイスが待たなくても進みます（S3 イベント → Transcribe → EventBridge → 要約）。デバイスは結果を取りに行くだけです。
- 保存先は S3 だけです（DB なし）。音声と Transcribe 出力は **1日**、文字起こし・要約は **7日**（パラメータ `RetentionDays`）で自動削除されます。
- 録音はデバイスから **S3 署名付きURL へ直接 PUT** します（API Gateway と Lambda のペイロード上限を避けるため。後述）。

## 検証状況（正直に書いておきます）

| 項目 | 状況 |
|---|---|
| ファームウェアのビルド（PlatformIO, espressif32@6.12.0, M5Unified/M5GFX 0.3.1） | ✅ ビルド成功を確認 |
| バックエンド Lambda のロジック（S3 を moto で模擬、Transcribe/Bedrock はスタブ） | ✅ ローカルで確認 |
| CloudFormation テンプレートの静的検査（cfn-lint + SAM 変換） | ✅ エラー 0 |
| 実機（Core2 v1.1）での動作：画面・タッチ・マイク・振動・Wi-Fi・S3 アップロード | ⚠️ **未確認**（私の環境に実機がありません） |
| シェイク録音・傾き（ビルドのみ。しきい値と傾きの向きは実機で調整が必要） | ⚠️ **未確認** |
| 画面の上下反転（回転・タッチ座標・ボタンの左右入れ替え） | ⚠️ ビルドのみ。回転時のタッチ座標が合っているかは実機で確認 |
| Kiro のアニメーション | ✅ ドット絵の描画コードをパソコン上で実行し、各状態の画像を目視確認 / ⚠️ 実機での動きとなめらかさは未確認 |
| 要約モデルの切り替え（Haiku 4.5 / Nova 2 Lite / Amazon Ergo） | ✅ テンプレートの静的検査と、Ergo 形式の応答（推論ブロック付き）の取り出しをローカルで確認 / ⚠️ 実際の呼び出しは未確認 |
| AWS へのデプロイ、Bedrock 呼び出し、Transcribe の実時間 | ⚠️ **未確認**（認証情報がありません） |
| 「停止から1分以内に要約表示」 | ⚠️ **未計測**。下の「デモ前の確認」で `smoke_test.py` を使って計測してください |

## ⚠️ 仕様からのずれ（先に読んでください）

1. **最大録音は 180秒ではなく約110秒です。**
   ESP32 は PSRAM の先頭 4MiB しか通常のメモリとして使えません（Core2 の 8MB の後半は使えません）。
   16kHz/16bit/モノラルは 1秒 32KB なので、180秒（5.76MB）は入りません。
   ファームは起動時に空き容量から上限を自動計算し、起動画面に `最大録音 ○○秒` と表示します。LT の 30秒デモには影響しません。
2. **WAV は「POST で本文に載せる」のではなく、署名付きURLへの PUT にしました。**
   API Gateway 経由で Lambda に渡すバイナリは base64 化されて 6MB の上限を超えうるためです。`POST /recordings` が ID と署名付きURL（15分有効）を返し、デバイスがそのURLへ PUT します。レスポンス形式 `{"status","transcript","summary"}` は指定どおりです（`title` `todos` などを追加）。
3. **要約は `GET` ではなく文字起こし完了イベントで生成します。** 結果取得を速くするためです。`GET /recordings/{id}` は保存済みの結果を返すだけです。
4. **バッテリー残量は「--%」になる可能性があります。** Watch Dev Kit は本体の底を外して 700mAh 電池を M5-Bus 経由でつなぎます。Core2 の PMU(AXP2101) がその電池を認識しない場合、`BAT --%` と表示されます（電圧が取れたときだけ数値を出す作りです）。
5. **バイブレーション**は Core2 の `M5.Power.setVibration()` で鳴らしますが、Watch 化で底を外した状態で動くかは未確認です。

## ディレクトリ

```
backend/    SAM テンプレートと Lambda (Python 3.12)、smoke_test.py、Quick 用 OpenAPI
firmware/   PlatformIO プロジェクト (M5Unified + M5GFX)
docs/       Amazon Quick / Kiro Crew 連携
```

## 1. バックエンドのデプロイ（リージョン: ap-northeast-1）

### 前提
- AWS CLI と [AWS SAM CLI](https://docs.aws.amazon.com/serverless-application-model/latest/developerguide/install-sam-cli.html)、Python 3.12 のビルド環境（または `sam build --use-container`）
- `aws configure` 済み（デプロイ先アカウントとリージョンを確認: `aws sts get-caller-identity`）

### Bedrock のモデルを使えるようにする
1. Bedrock のサーバーレスモデルは自動で有効になります。**Anthropic のモデルだけ、初回に用途入力フォーム(FTU)の提出が必要**です。
   マネジメントコンソール → Amazon Bedrock → モデルカタログ → **Claude Haiku 4.5** を開き、プレイグラウンドで開くと用途の入力画面が出ます。提出するとすぐ使えます。
   （Organizations の管理アカウントで提出すると配下のアカウントにも適用されます）
2. 要約に使うモデルは、デプロイ時のパラメータ `SummaryModel` で選べます（下の表）。`BedrockModelId` にモデルID/推論プロファイルIDを直接指定すると、そちらが優先されます。
3. 初回呼び出し時は AWS Marketplace の購読が裏で走り、最大15分ほどかかることがあります。**LT 当日ではなく、前日までに1回呼んでおいてください。**
4. 動作確認:
   ```bash
   aws bedrock-runtime converse --region ap-northeast-1 \
     --model-id jp.anthropic.claude-haiku-4-5-20251001-v1:0 \
     --messages '[{"role":"user","content":[{"text":"こんにちは"}]}]'
   ```
   `AccessDeniedException` になる場合の原因は主に3つです。①IAM 権限 ②Marketplace 購読の完了待ち ③FTU フォーム未提出。

### 要約モデルを選ぶ

| `SummaryModel` | モデル | 推論の範囲 | 備考 |
|---|---|---|---|
| `haiku-4-5`（既定） | Claude Haiku 4.5 `jp.anthropic.claude-haiku-4-5-20251001-v1:0` | 東京・大阪に閉じる | 初回に Anthropic の用途入力(FTU)が必要。料金は入力 $1.1 / 出力 $5.5（100万トークンあたり） |
| `nova-2-lite` | Amazon Nova 2 Lite `jp.amazon.nova-2-lite-v1:0` | 東京・大阪に閉じる | Amazon のモデル。FTU は不要のはず（未確認） |
| `ergo` | **Amazon Ergo** `global.amazon.ergo-1.0` | **Global のみ**（東京から選べるのはこれだけ。処理が日本国外になりうる） | 2026-12-01 に Bedrock で提供開始のオープンウェイトモデル。料金は入力 $1 / 出力 $3 |

モデルを切り替えるには、再デプロイします（約1分）。

```bash
sam deploy --parameter-overrides SummaryModel=ergo
```

- **Amazon Ergo は推論モデルです。** 回答の前に考える時間（推論トークン）があるため、Haiku より遅くなる可能性があります。推論トークンも出力として課金されます。バックエンドは `maxTokens` を 8192（モデルカードの推奨値）にし、`reasoningContent` を読み飛ばして本文だけを取り出します。
- **Ergo はリージョン内推論に対応していません。** 東京から選べる推論プロファイルは Global だけで、リクエストが日本国外で処理される場合があります。データを国内に閉じたい場合は `haiku-4-5` か `nova-2-lite` を使ってください。([検証記事](https://blog.serverworks.co.jp/bedrock-amazon-ergo-tokyo-region))
- **どのモデルで要約したかと、要約にかかった秒数**は、デモサイトの各カードと `smoke_test.py` の出力に出ます。LT でモデルを比べるときに使えます。
- 受け入れ条件（停止から1分以内）は、モデルごとに `smoke_test.py` で測り直してください。Ergo は未計測です。
- 要約に失敗した場合（アクセス権や上限など）は、文字起こしだけを表示します。

### デプロイ
```bash
cd backend
sam build
sam deploy
```
`samconfig.toml` にリージョンとスタック名(`diy-kiro-bee`)が入っているので、そのまま実行できます。

完了すると Outputs に次が出ます。

| Output | 使い道 |
|---|---|
| `ApiBaseUrl` | `firmware/src/config.h` の `API_BASE_URL` |
| `GetApiKeyCommand` | 実行して出た値を `config.h` の `API_KEY` に設定 |
| `DemoSiteUrl` | LT で映すデモサイト（ログインなし） |
| `BucketName` | 録音・文字起こし・ノート(`notes/*.md`) の保存先 |

APIキーの取得:
```bash
aws cloudformation describe-stacks --stack-name diy-kiro-bee --region ap-northeast-1 \
  --query "Stacks[0].Outputs[?OutputKey=='GetApiKeyCommand'].OutputValue" --output text | bash
```

### バックエンドだけで通し確認（デバイス無し）
```bash
# macOS なら日本語の音声ファイルを作れます
say -v Kyoko -o sample.wav --data-format=LEI16@16000 "来週のジェイオーズユージー神戸のLTで、自作のビーを発表します。資料を明日までに作る必要があります。"

python3 scripts/smoke_test.py --api-url <ApiBaseUrl> --api-key <APIキー> --wav sample.wav
```
アップロード完了から要約までの秒数が出ます。**これが受け入れ条件（停止から1分以内）の目安です。** 初回はコールドスタートで遅くなるので、2回続けて測ってください。

## 2. ファームウェア

### 構成
- PlatformIO + Arduino。`platform = espressif32@6.12.0`、`board = m5stack-core2`、`board_build.partitions = default_16MB.csv`、`-DBOARD_HAS_PSRAM`
- **M5Unified + M5GFX（0.3.1 に固定）** を使います。Core2 v1.1 は PMU が AXP2101 なので旧 `M5Core2` ライブラリは使いません。PMU・LCD(ILI9342C/E) は M5Unified の自動検出に任せています。M5GFX は ILI9342E 対応の 0.2.27 以上が必要で、0.3.1 はこれを満たします。
- 録音は `M5.Mic`。マイクとスピーカーは I2S(GPIO0) を共有するため、スピーカーは起動時に無効にしています。
- 日本語表示は M5GFX 内蔵の `efontJA`。
- 注意: M5Unified/M5GFX 0.3.x では `setRotation(1)` が横向きではなくなりました（0 が正位置）。このコードは `setRotation` を呼びません。

### config.h を作る
```bash
cd firmware
cp src/config.h.example src/config.h
# エディタで Wi-Fi の SSID/パスワード、API_BASE_URL、API_KEY を書く
```
`config.h` は `.gitignore` 済みで、リポジトリには `config.h.example` だけが入ります。Wi-Fi は 2.4GHz のみです。

### ビルドと書き込み
```bash
pip install platformio     # 未導入なら
pio run                    # ビルド
pio run -t upload          # 書き込み（Core2 を USB 接続）
pio device monitor         # シリアルログ
```
書き込めない場合は、USB ケーブルがデータ対応か、他のシリアルモニタがポートを掴んでいないかを確認してください（Core2 の USB シリアルは CH9102F です）。

### 画面と操作

| 画面 | 内容 | 操作 |
|---|---|---|
| 待機 | Kiro、時刻(NTP→RTC)、日付、Wi-Fi、バッテリー、Lv とおなかゲージ、REC ボタン | **Kiro をタップ** / REC ボタン / 中央の仮想ボタン / **手首をシャカシャカ振る**で録音開始。Kiro をなでる（ドラッグ）とハートが出る。本体を傾けると Kiro が傾けた方を見る。左ボタン: 未送信があれば「再送」、なければ「前回」の結果 |
| 録音 | Kiro が腕をバタバタ、経過時間 / 上限、音量メーター、ピーク線 | 画面タップ or 中央ボタンで停止。上限に達したら自動停止。音が大きいほど速く動く |
| 送信・処理中 | Kiro のアニメ、アップロード進捗、**停止からの経過秒**、文字起こし中/要約中 | 自動 |
| 結果 | 要約 / 全文のタブ（ドラッグでスクロール） | 左: 要約⇔全文、中央: ホーム、右: 新規 REC |
| エラー | 原因を日本語で表示。録音データは保持 | 左: 再試行（失敗した手順から再開）、中央: ホーム |

### 画面の上下反転（バンドを逆向きに付けたとき）

- **待機画面で時計（数字）を約1.2秒長押し**すると、画面が180°回ります。もう一度長押しで元に戻ります。向きは本体に保存され、再起動しても残ります。
- 最初から反転して使うなら、`config.h` の `SCREEN_FLIP` を `1` にします。
- 反転すると、画面下の3つの物理ボタンは**画面の上側**に来て、左右も入れ替わります。このため、画面の下端に出ているラベル（A/B/C の3分割）を**画面上で直接タップ**しても同じ操作になります。物理ボタンも、反転に合わせて左右を入れ替えてあります。
- Kiro の傾き（視線）も、反転に合わせて左右を逆にしています。

### モーション（IMU）

本体の加速度センサー(MPU6886)を使います。

- **手首を振って録音開始。** 待機画面と結果画面で、1.5秒以内に強く3回振ると始まります。振り終わるのを待ってから録音を始めるので、振った音は入りません。
- 録音中に振っても止まりません（腕を動かして話すと誤停止するため）。停止はタップです。`SHAKE_STOPS_RECORDING 1` にすると振って止められます。
- 待機中に本体を傾けると、Kiro が傾けた方を見て体を寄せます。逆向きになる場合は `TILT_INVERT 1` にしてください。
- 反応が鈍い・敏感すぎる場合は `SHAKE_THRESHOLD_G`（既定 1.0）と `SHAKE_PEAKS`（既定 3）を調整します。不要なら `ENABLE_SHAKE_TO_RECORD 0`。
- LT の登壇中に腕を振って誤作動しないよう、会場では確認してから使ってください。

### Kiro たまごっち

Kiro 風のゴースト（自作のドット絵、`firmware/src/kiro.cpp`）が処理の状態に合わせて動きます。

| 状態 | 動き |
|---|---|
| 待機 | ふわふわ浮いて、ときどきまばたき。ときどき手を上げる |
| 録音中 | 目を見開いて**腕をバタバタ**。音が大きいほど速く、耳のまわりに音波が出る |
| アップロード | 雲に向かって点が流れる |
| 文字起こし・要約中 | きょろきょろして、もぐもぐする |
| 完了（ホームに戻ったとき） | ジャンプしてハートときらきら |
| エラー | 目が×になって震える |

育て方:
- **録音がごはんです。** 結果が届くとおなかが +40（最大100）。時間が経つと10分で1ポイント減ります。
- おなかが 25 未満で「ぐぅ…」としょんぼり、0 で寝ます。状態は本体に保存され、再起動しても残ります。
- 録音3回ごとにレベルアップ（最大 Lv9）。Lv2 でほっぺ、Lv3 でリボン、Lv5 で王冠が付きます。
- 時刻が分からない間（NTP と RTC のどちらも使えない）は、おなかは減りません。

ドット絵は Kiro のロゴそのものではなく、似せて自作したものです。公式ロゴを使う場合は Kiro のブランドガイドラインを確認してください。

録音の開始・停止時に振動します（停止は2回）。microSD があれば `/diy-kiro-bee/日時.wav` にバックアップを保存し、無くても動きます（PSRAM のみ）。

## 3. LT 当日の手順（持ち時間 5分 + 切替1分）

**前日まで**
1. Bedrock のモデルを1回呼んで通す。`smoke_test.py` を2回通して秒数を控える。
2. 会場と同じ条件を想定して、スマホのテザリングで Wi-Fi 接続を試す（会場 Wi-Fi は不安定になりがちです）。`config.h` にはテザリングの SSID を書いておくのが安全です。
3. **成功した場合の画面収録動画を撮っておく**（ライブが失敗したときの保険）。
4. 腕時計を充電。デモサイトをブラウザで開き、LIVE 表示が出ることを確認。

**当日**
1. 会場に着いたら Wi-Fi で起動し、待機画面に時刻が出るのを確認。
2. 本番直前に**1回だけ試し録音**（Lambda と Bedrock のウォームアップ）。
3. 登壇: デモサイトを画面に映す → 腕時計の REC をタップ → 30秒話す → タップで停止。画面に停止からの経過秒が出て、デモサイトに ①送信 → ②文字起こし → ③要約 が順に進みます。
4. 話す内容の例: 「来週のLTでBeeの自作について話します。デモは30秒で、資料は明日までに仕上げる必要があります。」→ 要約と ToDo が出ます。

**LT が終わったら** `DemoSiteEnabled=false` にして再デプロイするか、下の削除手順で全部消してください。

```bash
sam deploy --parameter-overrides DemoSiteEnabled=false
```

## 4. Amazon Quick / Kiro Crew との連携

`docs/integrations.md` を参照してください。S3 の `notes/*.md` が連携の起点です。

## 5. コストと削除

- 常時課金されるリソースはありません（Lambda/API Gateway/S3/Transcribe/Bedrock は使った分だけ）。デモ規模ではごく少額です。API の利用プランで 1日 2,000 リクエストの上限をかけています。
- 保存データは自動削除（音声 1日、文字起こしと要約 7日）。
- Kiro Crew を Lightsail で動かす場合は**別料金（最小 月$24、推奨 8GB 以上）**で、削除するまで課金が続きます。LT 後に削除してください。

### すべて削除する
```bash
# S3 は中身があると CloudFormation で消せないので、先に空にする
aws s3 rm s3://diy-kiro-bee-<アカウントID>-ap-northeast-1 --recursive --region ap-northeast-1
cd backend
sam delete --stack-name diy-kiro-bee --region ap-northeast-1
```
Transcribe のジョブ履歴は 90日で自動的に消えます。Bedrock の FTU フォームの提出は取り消し不要です。

## 6. 公開範囲とセキュリティ上の注意

- **デモサイトはログインなし**です。URL（Lambda Function URL）を知っている人は直近 10件の文字起こしと要約を読めます。音声は返しません。LT 以外では `DemoSiteEnabled=false` にしてください。他人の個人情報や機密を録音しない運用にしてください。
- デバイス用 API は API キー必須（使用量プラン付き）。キーは `config.h` にだけ書き、リポジトリに入れません。
- 署名付きURLは録音ごとに発行され、15分で失効します。S3 バケットは公開されません（パブリックアクセスブロック有効、SSE 有効）。
- TLS は Amazon Root CA 1 で検証します（`TLS_INSECURE 1` は切り分け用です）。

## 7. トラブルシューティング

| 症状 | 確認すること |
|---|---|
| 起動画面に `IMU: 見つかりません` | シェイク録音と傾きが無効になるだけで、録音は使えます。純正ファームの起動画面でも `I2C IMU6886 Find failed` と出る場合は、IMU が I2C で応答していません（本体側の問題の可能性）。Watch キット側の接続や、本体を組み直して再確認してください |
| 起動時に `Wi-Fi: 接続できません` | 2.4GHz か、SSID/パスワード。テザリングは「互換性を優先」設定に |
| `APIキーが無効です(403)` | `config.h` の `API_KEY`。`GetApiKeyCommand` の値か |
| `S3 エラー: SignatureDoesNotMatch` | `Content-Type: audio/wav` を変えていないか。端末の時刻が大きくずれていないか |
| TLS 接続に失敗 | 時刻が同期しているか（証明書の検証に必要）。切り分けに `TLS_INSECURE 1` |
| 結果が「要約に失敗しました」 | Bedrock の FTU・Marketplace 購読・`BedrockModelId`。文字起こしだけは表示されます |
| 画面が乱れる / SD 関連 | `ENABLE_SD_BACKUP 0` にして再書き込み（SD と LCD は SPI を共有しています） |
| 音が小さく認識されない | `MIC_NORMALIZE 1`（既定）か、`MIC_MAGNIFICATION` を上げる。口元 20cm 以内で話す |
