"""録音 → 文字起こし → 要約 のパイプライン。

start_transcribe : S3 の recordings/*.wav 作成イベントで起動し、Transcribe ジョブを開始する
summarize        : Transcribe のジョブ完了イベントで起動し、Bedrock で要約して保存する
"""

import json
import os
import re
import urllib.parse

import boto3
from botocore.config import Config

import common
from common import BUCKET, REGION, s3

transcribe = boto3.client("transcribe", region_name=REGION)
# 推論モデル(Amazon Ergo など)は応答に時間がかかることがあるので、読み取りタイムアウトを長めにする
bedrock = boto3.client(
    "bedrock-runtime", region_name=REGION, config=Config(read_timeout=100, retries={"max_attempts": 2})
)

MODEL_ID = os.environ.get("BEDROCK_MODEL_ID", "jp.anthropic.claude-haiku-4-5-20251001-v1:0")
LANGUAGE_CODE = "ja-JP"


def inference_config(model_id: str) -> dict:
    """モデルごとの生成パラメータ。

    Amazon Ergo は推論モデルで、推論トークンも maxTokens に含まれる。小さくすると本文が空になる
    （モデルカードは 8192 以上を推奨）。temperature は指定しない。
    """
    if "ergo" in model_id:
        return {"maxTokens": 8192}
    return {"maxTokens": 1024, "temperature": 0.2}

SYSTEM_PROMPT = (
    "あなたは会話の録音を整理する日本語のノートテイカーです。"
    "与えられた文字起こしだけを根拠に、事実を足さずに要約してください。"
    "文字起こしには聞き間違いが含まれることがあるので、明らかな誤認識は文脈から自然に直して構いません。"
)

USER_PROMPT = """以下は録音の文字起こしです。次の JSON だけを出力してください（前後の説明やコードブロックは不要）。

{{
  "title": "20文字以内のタイトル",
  "summary_lines": ["要約1行目", "要約2行目", "要約3行目"],
  "key_points": ["重要な点を短い箇条書きで3〜6個"],
  "todos": ["言及された宿題・やるべきこと。無ければ空配列"]
}}

制約:
- summary_lines は必ず3要素。各要素は60文字以内の1文。
- key_points の各要素は40文字以内。
- 内容が極端に短い場合も、分かる範囲で同じ形式で出力する。

文字起こし:
<transcript>
{transcript}
</transcript>"""


# ---------------------------------------------------------------- start_transcribe
def start_transcribe(event, context):
    for record in event.get("Records", []):
        key = urllib.parse.unquote_plus(record["s3"]["object"]["key"])
        rec_id = key[len("recordings/") : -len(".wav")]
        if not common.is_valid_id(rec_id):
            print(f"skip unexpected key: {key}")
            continue
        try:
            transcribe.start_transcription_job(
                TranscriptionJobName=rec_id,
                LanguageCode=LANGUAGE_CODE,
                MediaFormat="wav",
                Media={"MediaFileUri": f"s3://{BUCKET}/{key}"},
                OutputBucketName=BUCKET,
                OutputKey=f"transcripts/{rec_id}.json",
            )
            common.update_item(rec_id, "uploaded", status="processing", stage="transcribing")
        except Exception as exc:  # noqa: BLE001
            print(f"ERROR start_transcription_job {rec_id}: {exc}")
            common.update_item(rec_id, status="error", stage="error", error=f"文字起こしを開始できません: {exc}")


# --------------------------------------------------------------------- summarize
def summarize(event, context):
    detail = event.get("detail", {})
    rec_id = detail.get("TranscriptionJobName", "")
    status = detail.get("TranscriptionJobStatus", "")
    if not common.is_valid_id(rec_id):
        return  # このシステム以外のジョブ
    item = common.get_item(rec_id)
    if item is None:
        return
    if item.get("status") == "done":
        return  # イベントの重複配信

    if status == "FAILED":
        job = transcribe.get_transcription_job(TranscriptionJobName=rec_id)["TranscriptionJob"]
        common.update_item(
            rec_id, status="error", stage="error",
            error=f"文字起こしに失敗: {job.get('FailureReason', 'unknown')}",
        )
        return

    transcript = read_transcript(rec_id)
    common.update_item(rec_id, "transcribed", stage="summarizing", transcript=transcript)

    fields = {"model": MODEL_ID}
    if len(transcript.strip()) < 3:
        fields |= {
            "title": "音声なし",
            "summary_lines": [],
            "key_points": [],
            "todos": [],
            "summary_error": "音声を認識できませんでした。マイクに近づいてもう一度録音してください。",
        }
    else:
        started = common.now_ms()
        try:
            fields |= call_bedrock(transcript)
            fields["summary_ms"] = common.now_ms() - started
        except Exception as exc:  # noqa: BLE001 - 要約失敗でも文字起こしは見せる
            print(f"ERROR bedrock {rec_id}: {type(exc).__name__}: {exc}")
            fields |= {
                "title": "(要約なし)",
                "summary_lines": [],
                "key_points": [],
                "todos": [],
                "summary_error": f"要約に失敗しました（文字起こしのみ表示）: {type(exc).__name__}",
            }

    item = common.update_item(rec_id, "summarized", status="done", stage="done", **fields)
    item["summary"] = common.summary_text(item)
    common.put_item(item)

    s3.put_object(
        Bucket=BUCKET,
        Key=f"notes/{rec_id}.md",
        Body=common.to_markdown(item).encode("utf-8"),
        ContentType="text/markdown; charset=utf-8",
    )

    import crew  # 遅延 import: 設定が無ければ何もしない

    crew.notify(item)


def read_transcript(rec_id: str) -> str:
    obj = s3.get_object(Bucket=BUCKET, Key=f"transcripts/{rec_id}.json")
    data = json.loads(obj["Body"].read())
    text = data["results"]["transcripts"][0]["transcript"]
    return clean_japanese(text)


def clean_japanese(text: str) -> str:
    """日本語の文字の間に入る余計な空白を取り除く。"""
    cjk = r"[\u3000-\u30ff\u3400-\u9fff\uff00-\uffef]"
    return re.sub(rf"(?<={cjk})\s+(?={cjk})", "", text).strip()


def call_bedrock(transcript: str) -> dict:
    response = bedrock.converse(
        modelId=MODEL_ID,
        system=[{"text": SYSTEM_PROMPT}],
        messages=[{"role": "user", "content": [{"text": USER_PROMPT.format(transcript=transcript[:30000])}]}],
        inferenceConfig=inference_config(MODEL_ID),
    )
    # 推論モデルは先頭が reasoningContent になるので、text ブロックを探す
    blocks = response["output"]["message"]["content"]
    text = next((b["text"] for b in blocks if "text" in b), None)
    if text is None:
        raise ValueError(f"no text block (stopReason={response.get('stopReason')})")
    return parse_summary_json(text)


def parse_summary_json(text: str) -> dict:
    """モデル出力から JSON を取り出して形を整える。"""
    match = re.search(r"\{.*\}", text, re.DOTALL)
    if not match:
        raise ValueError("no JSON in model output")
    data = json.loads(match.group(0))

    def str_list(value, limit):
        if not isinstance(value, list):
            return []
        return [str(v).strip() for v in value if str(v).strip()][:limit]

    return {
        "title": str(data.get("title", "")).strip()[:40],
        "summary_lines": str_list(data.get("summary_lines"), 3),
        "key_points": str_list(data.get("key_points"), 8),
        "todos": str_list(data.get("todos"), 8),
    }
