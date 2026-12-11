"""共通ヘルパー: S3 上の「録音1件の状態」(items/{id}.json) を読み書きする。

S3 のキー構成
  recordings/{id}.wav    デバイスがアップロードした音声
  transcripts/{id}.json  Amazon Transcribe の出力
  items/{id}.json        状態・文字起こし・要約（API とデモサイトが読む）
  notes/{id}.md          Markdown 版（Amazon Quick / Kiro Crew 連携用）
"""

import json
import os
import re
import time

import boto3
from botocore.config import Config

REGION = os.environ.get("AWS_REGION", "ap-northeast-1")
BUCKET = os.environ.get("BUCKET_NAME", "")

# 署名付きURLは SigV4 + リージョナルエンドポイントで発行する
s3 = boto3.client(
    "s3",
    region_name=REGION,
    config=Config(signature_version="s3v4", s3={"addressing_style": "virtual"}),
)

# 録音ID: 20261212-153012-ab12cd のような形式のみ許可（パス注入対策）
ID_PATTERN = re.compile(r"^[0-9]{8}-[0-9]{6}-[0-9a-f]{6}$")


def now_ms() -> int:
    return int(time.time() * 1000)


def is_valid_id(value: str) -> bool:
    return bool(value) and bool(ID_PATTERN.match(value))


def item_key(rec_id: str) -> str:
    return f"items/{rec_id}.json"


def get_item(rec_id: str):
    """items/{id}.json を返す。存在しなければ None。"""
    try:
        obj = s3.get_object(Bucket=BUCKET, Key=item_key(rec_id))
    except s3.exceptions.NoSuchKey:
        return None
    return json.loads(obj["Body"].read())


def put_item(item: dict) -> None:
    s3.put_object(
        Bucket=BUCKET,
        Key=item_key(item["id"]),
        Body=json.dumps(item, ensure_ascii=False).encode("utf-8"),
        ContentType="application/json; charset=utf-8",
    )


def update_item(rec_id: str, stage_time_key: str = None, **fields) -> dict:
    """状態を読み出して更新する。録音ごとに処理は直列なので競合は考えない。"""
    item = get_item(rec_id) or {"id": rec_id, "timeline": {}}
    item.update(fields)
    if stage_time_key:
        item.setdefault("timeline", {})[stage_time_key] = now_ms()
    put_item(item)
    return item


def summary_text(item: dict) -> str:
    """デバイス画面向けの要約テキスト（3行要約 + キーポイント）。"""
    lines = []
    if item.get("summary_lines"):
        lines.append("【3行要約】")
        for i, line in enumerate(item["summary_lines"], 1):
            lines.append(f"{i}. {line}")
    if item.get("key_points"):
        lines.append("")
        lines.append("【キーポイント】")
        for point in item["key_points"]:
            lines.append(f"・{point}")
    if item.get("todos"):
        lines.append("")
        lines.append("【ToDo】")
        for todo in item["todos"]:
            lines.append(f"□ {todo}")
    if not lines and item.get("summary_error"):
        lines.append(item["summary_error"])
    return "\n".join(lines)


def api_view(item: dict) -> dict:
    """API レスポンス: {"status","transcript","summary"} を基本形として追加情報を付ける。"""
    return {
        "id": item["id"],
        "status": item.get("status", "processing"),
        "stage": item.get("stage", ""),
        "transcript": item.get("transcript", ""),
        "summary": item.get("summary", ""),
        "title": item.get("title", ""),
        "summary_lines": item.get("summary_lines", []),
        "key_points": item.get("key_points", []),
        "todos": item.get("todos", []),
        "error": item.get("error", ""),
        "model": item.get("model", ""),
        "summary_ms": item.get("summary_ms", 0),
        "timeline": item.get("timeline", {}),
    }


def to_markdown(item: dict) -> str:
    """Amazon Quick のナレッジベース / Kiro Crew が読む Markdown。"""
    created = item.get("timeline", {}).get("created")
    when = time.strftime("%Y-%m-%d %H:%M:%S", time.gmtime((created or 0) / 1000 + 9 * 3600))
    out = [f"# {item.get('title') or '無題の録音'}", "", f"- id: {item['id']}", f"- recorded_at_jst: {when}", ""]
    if item.get("summary_lines"):
        out += ["## 3行要約", ""]
        out += [f"{i}. {line}" for i, line in enumerate(item["summary_lines"], 1)]
        out.append("")
    if item.get("key_points"):
        out += ["## キーポイント", ""]
        out += [f"- {p}" for p in item["key_points"]]
        out.append("")
    if item.get("todos"):
        out += ["## ToDo", ""]
        out += [f"- [ ] {t}" for t in item["todos"]]
        out.append("")
    out += ["## 文字起こし", "", item.get("transcript", ""), ""]
    return "\n".join(out)
