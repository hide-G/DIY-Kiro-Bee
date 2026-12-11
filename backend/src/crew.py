"""Kiro Crew への通知（任意）。

CREW_WEBHOOK_URL が空なら何もしない。設定されていれば、要約完了のたびに
Kiro Crew の POST /api/hooks/agent へノートを送る。失敗しても本処理には影響させない。
仕様: https://github.com/kirodotdev/KiroCrew/blob/main/src/kiro_crew/docs/inbound-webhooks.md
"""

import hashlib
import hmac
import json
import os
import time
import urllib.parse
import urllib.request

import common

MAX_MESSAGE_CHARS = 40000  # Crew 側の上限は 49,999 文字

INSTRUCTION = (
    "DIY Kiro Bee（腕時計型ボイスレコーダー）で新しい録音ノートが届きました。"
    "内容を確認し、ToDoがあれば整理して、次にやるべきことを3つ以内で提案してください。\n\n"
)


def notify(item: dict) -> None:
    url = os.environ.get("CREW_WEBHOOK_URL", "").strip()
    token = os.environ.get("CREW_WEBHOOK_TOKEN", "").strip()
    if not url or not token:
        return
    try:
        message = (INSTRUCTION + common.to_markdown(item))[:MAX_MESSAGE_CHARS]
        body = json.dumps(
            {
                "message": message,
                "sessionKey": f"hook:diy-kiro-bee:{item['id']}",
                "name": "DIY Kiro Bee",
                "deliver": True,
            },
            ensure_ascii=False,
        ).encode("utf-8")

        parsed = urllib.parse.urlparse(url)
        headers = {
            "Authorization": f"Bearer {token}",
            "Content-Type": "application/json",
            # Crew の CSRF 対策: Origin を送信先と同じにする
            "Origin": f"{parsed.scheme}://{parsed.netloc}",
        }
        secret = os.environ.get("CREW_WEBHOOK_SIGNING_SECRET", "").strip()
        if secret:
            ts = str(int(time.time()))
            signed = ts.encode() + b"." + body
            digest = hmac.new(secret.encode(), signed, hashlib.sha256).hexdigest()
            headers["X-KiroCrew-Timestamp"] = ts
            headers["X-KiroCrew-Signature"] = f"sha256={digest}"

        req = urllib.request.Request(url, data=body, headers=headers, method="POST")
        with urllib.request.urlopen(req, timeout=10) as res:  # noqa: S310 - URL は運用者が設定
            print(f"crew webhook: {res.status}")
    except Exception as exc:  # noqa: BLE001
        print(f"WARN crew webhook failed: {type(exc).__name__}: {exc}")
