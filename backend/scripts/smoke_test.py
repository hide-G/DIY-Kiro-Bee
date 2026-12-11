#!/usr/bin/env python3
"""デバイス無しでバックエンドを通し確認し、停止→要約までの所要時間を測る。

使い方:
  python3 scripts/smoke_test.py --api-url https://xxxx.execute-api.ap-northeast-1.amazonaws.com/prod \
      --api-key <APIキー> --wav sample.wav

sample.wav は 16kHz / 16bit / モノラル の日本語音声（30秒程度）。macOS なら:
  say -v Kyoko -o sample.wav --data-format=LEI16@16000 "来週のLTの準備について話します。..."
"""

import argparse
import json
import sys
import time
import urllib.error
import urllib.request


def call(method, url, key=None, data=None, headers=None):
    req = urllib.request.Request(url, data=data, method=method, headers=headers or {})
    if key:
        req.add_header("x-api-key", key)
    try:
        with urllib.request.urlopen(req, timeout=30) as res:  # noqa: S310
            return res.status, res.read()
    except urllib.error.HTTPError as e:
        return e.code, e.read()


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--api-url", required=True)
    ap.add_argument("--api-key", required=True)
    ap.add_argument("--wav", required=True)
    ap.add_argument("--timeout", type=int, default=150)
    args = ap.parse_args()
    base = args.api_url.rstrip("/")

    wav = open(args.wav, "rb").read()
    t0 = time.time()

    status, body = call("POST", f"{base}/recordings", args.api_key, b"{}", {"Content-Type": "application/json"})
    if status != 202:
        sys.exit(f"POST /recordings failed: {status} {body[:200]!r}")
    created = json.loads(body)
    rec_id = created["id"]
    print(f"[{time.time()-t0:5.1f}s] 録音ID取得: {rec_id}")

    status, body = call("PUT", created["upload_url"], None, wav, created["upload_headers"])
    if status != 200:
        sys.exit(f"upload failed: {status} {body[:300]!r}")
    print(f"[{time.time()-t0:5.1f}s] アップロード完了 ({len(wav)/1024:.0f} KB)")
    t_upload = time.time()

    last_stage = None
    while time.time() - t_upload < args.timeout:
        status, body = call("GET", f"{base}/recordings/{rec_id}", args.api_key)
        if status != 200:
            sys.exit(f"GET failed: {status} {body[:200]!r}")
        data = json.loads(body)
        if data["stage"] != last_stage:
            last_stage = data["stage"]
            print(f"[{time.time()-t0:5.1f}s] stage={last_stage} status={data['status']}")
        if data["status"] == "done":
            print(f"\n=== 完了: アップロード完了から {time.time()-t_upload:.1f} 秒 ===")
            print("要約モデル:", data.get("model") or "(不明)", f"({data.get('summary_ms', 0)/1000:.1f} 秒)")
            print("タイトル:", data["title"])
            print(data["summary"] or "(要約なし)")
            print("\n--- 文字起こし ---")
            print(data["transcript"])
            tl = data.get("timeline", {})
            if tl.get("created") and tl.get("summarized"):
                print(f"\nサーバー側 POST→要約完了: {(tl['summarized']-tl['created'])/1000:.1f} 秒")
            return
        if data["status"] == "error":
            sys.exit(f"error: {data['error']}")
        time.sleep(2)
    sys.exit("timeout")


if __name__ == "__main__":
    main()
