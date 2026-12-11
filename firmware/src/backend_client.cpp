#include "backend_client.h"

#include <ArduinoJson.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>

#include "config.h"
#include "root_ca.h"

namespace backend {
namespace {

void setupTls(WiFiClientSecure& client) {
#if TLS_INSECURE
  client.setInsecure();
#else
  client.setCACert(AMAZON_ROOT_CA1);
#endif
}

// 通信エラーを画面に出せる短い日本語にする
String describeHttp(int code) {
  if (code == 403) return "APIキーが無効です(403)";
  if (code == 429) return "リクエスト過多です(429)";
  if (code >= 500) return String("サーバーエラー(") + code + ")";
  if (code < 0) return String("通信エラー: ") + HTTPClient::errorToString(code);
  return String("HTTP ") + code;
}

// path は "/recordings" のように / から始める
bool requestJson(const char* method, const String& path, const char* body, JsonDocument& doc, int& code,
                 String& err) {
  WiFiClientSecure client;
  setupTls(client);
  client.setTimeout(20);  // 秒

  HTTPClient http;
  http.setReuse(false);
  http.setTimeout(20000);
  if (!http.begin(client, String(API_BASE_URL) + path)) {
    err = "接続を開始できません";
    return false;
  }
  http.addHeader("x-api-key", API_KEY);
  http.addHeader("Content-Type", "application/json");

  code = (strcmp(method, "POST") == 0) ? http.POST((uint8_t*)body, strlen(body)) : http.GET();
  if (code <= 0) {
    err = describeHttp(code);
    http.end();
    return false;
  }
  String payload = http.getString();
  http.end();

  if (code / 100 != 2) {
    err = describeHttp(code);
    return false;
  }
  DeserializationError je = deserializeJson(doc, payload);
  if (je) {
    err = String("応答を解析できません: ") + je.c_str();
    return false;
  }
  return true;
}

}  // namespace

bool createRecording(Created& out, String& err) {
  JsonDocument doc;
  int code = 0;
  if (!requestJson("POST", "/recordings", "{}", doc, code, err)) return false;
  out.id = doc["id"].as<String>();
  out.uploadUrl = doc["upload_url"].as<String>();
  if (out.id.isEmpty() || out.uploadUrl.isEmpty()) {
    err = "アップロードURLを取得できません";
    return false;
  }
  return true;
}

bool fetchStatus(const String& id, Status& out, String& err) {
  JsonDocument doc;
  int code = 0;
  if (!requestJson("GET", String("/recordings/") + id, nullptr, doc, code, err)) return false;
  out.state = doc["status"].as<String>();
  out.stage = doc["stage"].as<String>();
  out.transcript = doc["transcript"].as<String>();
  out.summary = doc["summary"].as<String>();
  out.title = doc["title"].as<String>();
  out.error = doc["error"].as<String>();
  return true;
}

bool uploadWav(const String& url, const uint8_t* data, size_t size, ProgressFn progress, String& err) {
  // https://host/path?query を分解する
  int schemeEnd = url.indexOf("://");
  if (schemeEnd < 0) {
    err = "アップロードURLが不正です";
    return false;
  }
  int hostStart = schemeEnd + 3;
  int pathStart = url.indexOf('/', hostStart);
  if (pathStart < 0) {
    err = "アップロードURLが不正です";
    return false;
  }
  String host = url.substring(hostStart, pathStart);
  String target = url.substring(pathStart);  // パス + クエリ(署名)。加工しない

  WiFiClientSecure client;
  setupTls(client);
  client.setTimeout(20);
  if (!client.connect(host.c_str(), 443)) {
    err = "S3 に接続できません";
    return false;
  }

  client.print(String("PUT ") + target + " HTTP/1.1\r\n");
  client.print(String("Host: ") + host + "\r\n");
  client.print("Content-Type: audio/wav\r\n");  // 署名付きURLの発行時と同じ値にする
  client.print(String("Content-Length: ") + size + "\r\n");
  client.print("Connection: close\r\n\r\n");

  constexpr size_t kBlock = 4096;
  size_t sent = 0;
  uint32_t lastProgress = 0;
  uint32_t stallSince = millis();
  while (sent < size) {
    size_t n = min(kBlock, size - sent);
    size_t w = client.write(data + sent, n);
    if (w == 0) {
      if (!client.connected() || millis() - stallSince > 20000) {
        err = "アップロード中に切断されました";
        client.stop();
        return false;
      }
      delay(5);
      continue;
    }
    stallSince = millis();
    sent += w;
    if (progress && millis() - lastProgress > 100) {
      progress(sent, size);
      lastProgress = millis();
    }
  }
  if (progress) progress(size, size);

  // 応答のステータス行を読む
  uint32_t t0 = millis();
  while (client.connected() && !client.available() && millis() - t0 < 20000) delay(10);
  String statusLine = client.readStringUntil('\n');
  if (statusLine.indexOf(" 200") < 0) {
    // S3 のエラー XML から <Code> を拾う
    String body;
    t0 = millis();
    while ((client.connected() || client.available()) && body.length() < 800 && millis() - t0 < 3000) {
      if (client.available()) body += (char)client.read();
      else delay(5);
    }
    int a = body.indexOf("<Code>");
    int b = body.indexOf("</Code>");
    String code = (a >= 0 && b > a) ? body.substring(a + 6, b) : statusLine;
    err = String("S3 エラー: ") + code;
    client.stop();
    return false;
  }
  client.stop();
  return true;
}

}  // namespace backend
