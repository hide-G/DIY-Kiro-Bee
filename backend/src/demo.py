"""LT 用デモサイト（Lambda Function URL）。ログイン無し・読み取り専用。

GET /                 デモ画面 (HTML)
GET /api/recordings   直近の録音一覧 (JSON)

音声は返さない。文字起こしと要約のみ。DEMO_SITE_ENABLED=false で無効化できる。
"""

import json
import os

import api
import common

HTML_PATH = os.path.join(os.path.dirname(__file__), "demo.html")
ENABLED = os.environ.get("DEMO_SITE_ENABLED", "true").lower() == "true"


def handler(event, context):
    if not ENABLED:
        return {"statusCode": 404, "body": "disabled"}
    http = event.get("requestContext", {}).get("http", {})
    method = http.get("method", "GET")
    path = event.get("rawPath", "/")
    if method != "GET":
        return {"statusCode": 405, "body": "method not allowed"}

    if path == "/":
        with open(HTML_PATH, encoding="utf-8") as f:
            html = f.read()
        return {
            "statusCode": 200,
            "headers": {
                "Content-Type": "text/html; charset=utf-8",
                "Cache-Control": "no-store",
                "X-Content-Type-Options": "nosniff",
                "Referrer-Policy": "no-referrer",
            },
            "body": html,
        }

    if path == "/api/recordings":
        res = api.list_recordings({"queryStringParameters": {"limit": "10"}})
        return {
            "statusCode": 200,
            "headers": {"Content-Type": "application/json; charset=utf-8", "Cache-Control": "no-store"},
            "body": res["body"],
        }

    return {"statusCode": 404, "body": "not found"}
