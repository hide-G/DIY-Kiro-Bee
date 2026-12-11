# Amazon Quick / Kiro Crew との連携

連携の起点は、要約が完了するたびに S3 へ書き出される Markdown です。

```
s3://diy-kiro-bee-<アカウントID>-ap-northeast-1/notes/20261212-153012-ab12cd.md
```

中身は「タイトル / 3行要約 / キーポイント / ToDo(チェックボックス) / 文字起こし」です。デフォルトで 7日後に削除されます（`RetentionDays`）。

> ⚠️ このページの Quick / Crew 側の手順は、公式ドキュメントを読んで組み立てたものです。実際の環境では試していません。LT の前に一度通してください。

---

## A. Amazon Quick

### A-1. S3 ナレッジベース（おすすめ・コード不要）

録音ノートを Quick のチャットで検索できるようにします。「先週の録音で決めたことは？」のように聞けます。

1. Quick のコンソールで **統合 (Integrations) → ナレッジベース → Amazon S3** を選ぶ。
2. 対象バケットに `diy-kiro-bee-<アカウントID>-ap-northeast-1` を指定。
3. コンテンツは **特定のコンテンツを追加** を選び、プレフィックスに `notes/` を指定（`items/` の JSON や音声を取り込まないため。フィルターは大文字小文字を区別）。
4. ナレッジベースをスペース（Space）に追加し、エージェントに割り当てる。

注意:
- 同期はリアルタイムではありません。LT では**事前に同期した状態**を見せるか、同期の手動実行を使ってください。
- Quick に S3 を読ませる権限設定（IAM ロールなど）は画面の案内に従ってください。
- Quick の契約・料金の条件は私は確認できていません。事前にアカウントで使えるか確認してください。

### A-2. カスタムアクション（API を直接呼ぶ・リアルタイム）

Quick のエージェントから、DIY Kiro Bee の API を直接呼べます。「いま録音した内容は？」に即答できます。

1. `backend/openapi-quick.yaml` の `servers.url` を `ApiBaseUrl` に書き換える。
2. Quick の **統合 → アクション → OpenAPI** で、このファイルをアップロード。
3. 認証は **API キー**、ヘッダー名 `x-api-key`、値は DIY Kiro Bee の API キー。
4. エージェントにアクションを追加して、「DIY Kiro Bee の最新の録音を教えて」と聞く。

参考: [Quick のカスタムアクションコネクタ（AWS ブログ）](https://aws.amazon.com/blogs/machine-learning/use-amazon-quick-suite-custom-action-connectors-to-upload-text-files-to-google-drive-using-openapi-specification/)

---

## B. Kiro Crew

Kiro Crew は、自分のサーバーで動き続けるオープンソースのエージェントです。Slack などから指示でき、スケジュール実行もできます。
[Kiro Crew ドキュメント](https://kiro.dev/docs/crew/) / [Lightsail 向けガイド](https://docs.aws.amazon.com/lightsail/latest/userguide/amazon-lightsail-quick-start-guide-kiro-crew.html)

### B-0. Lightsail に Kiro Crew を立てる（LT で触れるポイント）

2026-11-21 から、Lightsail のブループリントに **Kiro Crew** が追加されています（東京リージョンでも選べます）。

1. Lightsail コンソール → インスタンスの作成 → Linux/Unix → ブループリント **Kiro Crew**。
2. プランは **8GB 以上**を推奨（4GB が最小。小さいとメモリ警告が出ます）。
3. 作成後、ブラウザ SSH で `kirocrew token` を実行 → 出力された URL（`https://<IP>/?token=...`）をブラウザで開く。
4. `kiro-cli login --use-device-flow` で Kiro にサインイン。
5. 終わったらインスタンスを**削除**（課金が続きます）。

注意: 既定では公開 IP から誰でもアクセスできる状態です。ファイアウォールで自分の IP に絞ってください。

### B-1. Crew から S3 を読みに行く（プル型・おすすめ）

Crew 側から外へ出る通信だけで済み、公開ポートの問題がありません。

1. Crew が使う認証情報に、`notes/` の読み取りだけを許可する IAM ポリシーを付ける（Lightsail インスタンスでは IAM ユーザーのアクセスキーを `aws configure` で設定）。

   ```json
   {
     "Version": "2012-10-17",
     "Statement": [
       { "Effect": "Allow", "Action": "s3:ListBucket",
         "Resource": "arn:aws:s3:::diy-kiro-bee-<アカウントID>-ap-northeast-1",
         "Condition": { "StringLike": { "s3:prefix": ["notes/*"] } } },
       { "Effect": "Allow", "Action": "s3:GetObject",
         "Resource": "arn:aws:s3:::diy-kiro-bee-<アカウントID>-ap-northeast-1/notes/*" }
     ]
   }
   ```

2. Crew のダッシュボードのチャットで、スケジュールをお願いする（自然文で登録できます）。

   > 毎分、`aws s3 sync s3://diy-kiro-bee-<アカウントID>-ap-northeast-1/notes/ ~/diy-kiro-bee-notes/` を実行して、新しく届いたノートがあれば内容を読み、ToDo を3つ以内に整理して Slack で知らせて。処理済みのファイル名は覚えておいて、同じノートを2回通知しないで。

### B-2. バックエンドから Crew へ Webhook で送る（プッシュ型・任意）

Crew には外部から1ターン実行させる `POST /api/hooks/agent` があります。
[仕様](https://github.com/kirodotdev/KiroCrew/blob/main/src/kiro_crew/docs/inbound-webhooks.md)

- Crew のダッシュボードの Webhooks ページでトークンを発行する（新規トークンは HMAC 署名が必須。署名シークレットは表示されるときに控える）。
- デプロイ時にパラメータを渡す:

  ```bash
  sam deploy --parameter-overrides \
    CrewWebhookUrl=https://<Lightsail のIP>/api/hooks/agent \
    CrewWebhookToken=<トークン> \
    CrewWebhookSigningSecret=<署名シークレット>
  ```

- 要約が完了するたびに、`backend/src/crew.py` がノートを Crew へ送ります（失敗しても本処理は止まりません。CloudWatch Logs に `WARN crew webhook failed` が出ます）。

**未確認の点**: Crew のゲートウェイは既定でループバックにのみ待ち受けます。Lightsail ブループリントでは Apache が 443 で受けて転送しているため、`/api/hooks/agent` が外から届くかは実機で確認が必要です。届かない場合は B-1（プル型）を使ってください。

### B-3. Slack 経由

Lambda から Slack に投稿し、Crew が同じチャンネルで拾う方法もあります。Crew は Slack、Discord、Telegram などに対応しています。LT で見せやすい反面、Slack アプリの設定が増えます。
