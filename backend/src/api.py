"""API Gateway (REST, APIキー認証) のハンドラ。

POST /recordings        録音IDと S3 署名付きアップロードURLを返す (202)
GET  /recordings/{id}   状態・文字起こし・要約を返す
GET  /recordings        直近の録音一覧（Amazon Quick のアクション用）
"""

import json
import os
import secrets
import time

import common
from common import BUCKET, s3

UPLOAD_URL_EXPIRES = 900  # 秒
MAX_WAV_BYTES = 8 * 1024 * 1024  # 180秒 16kHz/16bit/mono = 約5.76MB。余裕を見て 8MB


def _response(status: int, body: dict):
    return {
        "statusCode": status,
        "headers": {"Content-Type": "application/json; charset=utf-8"},
        "body": json.dumps(body, ensure_ascii=False),
    }


def handler(event, context):
    method = event.get("httpMethod", "")
    path_params = event.get("pathParameters") or {}
    rec_id = path_params.get("id")

    try:
        if method == "POST" and not rec_id:
            return create_recording(event)
        if method == "GET" and rec_id:
            return get_recording(rec_id)
        if method == "GET":
            return list_recordings(event)
    except Exception as exc:  # noqa: BLE001 - デモ用途。詳細はログにのみ出す
        print(f"ERROR {type(exc).__name__}: {exc}")
        return _response(500, {"status": "error", "error": "internal error"})
    return _response(404, {"status": "error", "error": "not found"})


def create_recording(event):
    rec_id = time.strftime("%Y%m%d-%H%M%S", time.gmtime(time.time() + 9 * 3600)) + "-" + secrets.token_hex(3)
    key = f"recordings/{rec_id}.wav"
    url = s3.generate_presigned_url(
        "put_object",
        Params={"Bucket": BUCKET, "Key": key, "ContentType": "audio/wav"},
        ExpiresIn=UPLOAD_URL_EXPIRES,
    )
    common.put_item(
        {
            "id": rec_id,
            "status": "processing",
            "stage": "waiting_upload",
            "timeline": {"created": common.now_ms()},
        }
    )
    return _response(
        202,
        {
            "id": rec_id,
            "status": "processing",
            "upload_url": url,
            "upload_headers": {"Content-Type": "audio/wav"},
            "max_bytes": MAX_WAV_BYTES,
            "expires_in": UPLOAD_URL_EXPIRES,
        },
    )


def get_recording(rec_id: str):
    if not common.is_valid_id(rec_id):
        return _response(400, {"status": "error", "error": "invalid id"})
    item = common.get_item(rec_id)
    if item is None:
        return _response(404, {"status": "error", "error": "not found"})
    return _response(200, common.api_view(item))


def list_recordings(event):
    params = event.get("queryStringParameters") or {}
    try:
        limit = max(1, min(int(params.get("limit", "10")), 50))
    except ValueError:
        limit = 10
    keys = []
    paginator = s3.get_paginator("list_objects_v2")
    for page in paginator.paginate(Bucket=BUCKET, Prefix="items/"):
        keys += [o["Key"] for o in page.get("Contents", [])]
    keys.sort(reverse=True)  # ID の先頭が日時なので辞書順 = 新しい順
    items = []
    for key in keys[:limit]:
        rec_id = key[len("items/") : -len(".json")]
        item = common.get_item(rec_id)
        if item:
            items.append(common.api_view(item))
    return _response(200, {"recordings": items})
