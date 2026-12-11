// AWS バックエンド(API Gateway + S3)との HTTPS 通信。
#pragma once

#include <Arduino.h>

namespace backend {

struct Created {
  String id;
  String uploadUrl;
};

struct Status {
  String state;       // "processing" | "done" | "error"
  String stage;       // waiting_upload | transcribing | summarizing | done
  String transcript;
  String summary;
  String title;
  String error;
};

using ProgressFn = void (*)(size_t sent, size_t total);

// POST /recordings: 録音IDと署名付きアップロードURLを受け取る
bool createRecording(Created& out, String& err);

// 署名付きURLへ WAV を PUT する（進捗コールバック付き）
bool uploadWav(const String& url, const uint8_t* data, size_t size, ProgressFn progress, String& err);

// GET /recordings/{id}: 戻り値 false は通信失敗（ステータスは out を見る）
bool fetchStatus(const String& id, Status& out, String& err);

}  // namespace backend
