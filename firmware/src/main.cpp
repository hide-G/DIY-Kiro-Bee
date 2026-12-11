// DIY Kiro Bee: 腕時計型AIボイスレコーダー (M5Stack Core2 v1.1 + Watch Dev Kit)
//
//  待機(時計 + REC) → 録音(PSRAM) → S3へアップロード → Transcribe/Bedrock が処理 → 結果表示
//
//  仮想ボタン: A=左 / B=中央 / C=右 （画面下の3つの丸）
#include <M5Unified.h>
#include <SD.h>
#include <SPI.h>
#include <Preferences.h>
#include <WiFi.h>
#include <sys/time.h>
#include <time.h>

#include <vector>

#include "backend_client.h"
#include "config.h"
#include "kiro.h"
#include "recorder.h"

// ----------------------------------------------------------------- 状態
enum class Screen { Idle, Recording, Busy, Result, Error };
enum class Step { None, Create, Upload, Poll };  // 未完了の処理（再試行の再開位置）

static Recorder rec;
static M5Canvas canvas(&M5.Display);  // 結果表示のスクロール領域
static M5Canvas petCv(&M5.Display);   // Kiro のアニメーション用（320x104）

static Screen screen = Screen::Idle;
static Step pendingStep = Step::None;
static String recId;
static String uploadUrl;
static uint32_t uploadUrlAt = 0;
static uint32_t stoppedAt = 0;  // 録音停止の時刻 (millis)。「停止から何秒」の基準

static backend::Status result;
static bool hasResult = false;
static std::vector<String> summaryLines, transcriptLines;
static int tab = 0;      // 0=要約 1=全文
static int scrollY = 0;
static String errTitle, errMsg;
static bool sdOk = false;
static uint32_t vibOffAt = 0;
static bool flipped = false;       // 画面の上下反転（バンドを逆向きに付けたとき）
static uint32_t recStartedAt = 0;
static uint32_t happyUntil = 0;     // この時刻まで喜ぶ（ごはんを食べた直後）
static uint32_t pettedUntil = 0;    // この時刻までなでられている
static uint32_t levelUpUntil = 0;   // この時刻まで LEVEL UP 表示
static bool celebratePending = false;  // 結果画面を見ている間に食べた分。ホームに戻ったら喜ぶ
static bool levelUpPending = false;
static String busyTitle;  // 処理中画面で直前に描いたタイトル（変わったら全消去）

// 画面定数 (320x240)
static constexpr int kW = 320;
static constexpr int kContentX = 10, kContentY = 28, kContentW = 300, kContentH = 180;
static constexpr int kLineH = 20;
static constexpr int kPetH = 104;      // Kiro 表示領域の高さ
static constexpr int kHomePetY = 22;   // 待機画面での Kiro の位置
static constexpr uint16_t kGray = 0x8410;
static constexpr uint16_t kDarkGray = 0x2104;
static constexpr uint16_t kAccent = 0xFE40;  // 黄

// ----------------------------------------------------------------- ユーティリティ
static void pump() {
  M5.update();
  if (vibOffAt && millis() > vibOffAt) {
    M5.Power.setVibration(0);
    vibOffAt = 0;
  }
}

static void buzz(int times, uint32_t onMs = 90, uint32_t offMs = 90) {
  for (int i = 0; i < times; i++) {
    M5.Power.setVibration(200);
    delay(onMs);
    M5.Power.setVibration(0);
    if (i + 1 < times) delay(offMs);
  }
}

static String fmtMmSs(uint32_t ms) {
  char b[8];
  uint32_t s = ms / 1000;
  snprintf(b, sizeof(b), "%02u:%02u", (unsigned)(s / 60), (unsigned)(s % 60));
  return String(b);
}

static bool timeIsValid(struct tm* out = nullptr) {
  time_t now = time(nullptr);
  struct tm t;
  localtime_r(&now, &t);
  if (out) *out = t;
  return t.tm_year + 1900 >= 2024;
}

static void wrapText(lgfx::LGFXBase& g, const String& text, int maxW, std::vector<String>& out) {
  out.clear();
  String line;
  int w = 0;
  size_t i = 0, n = text.length();
  const char* s = text.c_str();
  while (i < n) {
    uint8_t c = (uint8_t)s[i];
    size_t len = c < 0x80 ? 1 : ((c >> 5) == 6 ? 2 : ((c >> 4) == 14 ? 3 : ((c >> 3) == 30 ? 4 : 1)));
    if (i + len > n) len = n - i;
    if (c == '\r') { i++; continue; }
    if (c == '\n') { out.push_back(line); line = ""; w = 0; i++; continue; }
    String ch = text.substring(i, i + len);
    int cw = g.textWidth(ch);
    if (w + cw > maxW && line.length()) { out.push_back(line); line = ""; w = 0; }
    line += ch;
    w += cw;
    i += len;
  }
  if (line.length() || out.empty()) out.push_back(line);
}

static bool tappedIn(int x, int y, int w, int h) {
  auto t = M5.Touch.getDetail();
  return t.wasPressed() && t.x >= x && t.x < x + w && t.y >= y && t.y < y + h;
}

// 仮想ボタン A/B/C。物理ボタン（画面の外側のタッチ領域）は本体基準で左=A・右=C。
// 画面を反転すると、ユーザーから見て左右が入れ替わるので A と C を入れ替える。
// 画面下端のラベル行（y>=216）を直接タップしても同じ動作にする（反転時は物理ボタンが画面の上側に来るため）。
static bool footerTap(int idx) {
  auto t = M5.Touch.getDetail();
  return t.wasPressed() && t.y >= 216 && t.x >= idx * (kW / 3) && t.x < (idx + 1) * (kW / 3);
}
static bool btnA() { return (flipped ? M5.BtnC : M5.BtnA).wasPressed() || footerTap(0); }
static bool btnB() { return M5.BtnB.wasPressed() || footerTap(1); }
static bool btnC() { return (flipped ? M5.BtnA : M5.BtnC).wasPressed() || footerTap(2); }

static bool anyTap() { return M5.Touch.getDetail().wasPressed() || M5.BtnA.wasPressed() || M5.BtnB.wasPressed() || M5.BtnC.wasPressed(); }

// 画面下の仮想ボタンに対応するラベル
static void drawFooter(const char* a, const char* b, const char* c) {
  auto& d = M5.Display;
  d.fillRect(0, 218, kW, 22, TFT_BLACK);
  d.setFont(&fonts::efontJA_16);
  d.setTextDatum(middle_center);
  d.setTextColor(kAccent, TFT_BLACK);
  d.drawString(a, 53, 226);
  d.drawString(b, 160, 226);
  d.drawString(c, 267, 226);
}

// ----------------------------------------------------------------- Wi-Fi / 時刻 / SD
static bool connectWifi(uint32_t timeoutMs) {
  if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(WIFI_SSID, WIFI_PASSWORD);
  uint32_t t0 = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - t0 < timeoutMs) {
    delay(100);
    pump();
  }
  return WiFi.status() == WL_CONNECTED;
}

static bool syncTime() {
  configTzTime(TZ_INFO, NTP_SERVER, "pool.ntp.org");
  struct tm t;
  if (!getLocalTime(&t, 10000)) return false;
  time_t now = time(nullptr);
  M5.Rtc.setDateTime(gmtime(&now));  // RTC は UTC で保持する
  return true;
}

static void loadTimeFromRtc() {
  auto dt = M5.Rtc.getDateTime();
  if (!dt.isValid() || dt.date.year < 2024) return;
  struct tm t = {};
  t.tm_year = dt.date.year - 1900;
  t.tm_mon = dt.date.month - 1;
  t.tm_mday = dt.date.date;
  t.tm_hour = dt.time.hours;
  t.tm_min = dt.time.minutes;
  t.tm_sec = dt.time.seconds;
  setenv("TZ", "UTC0", 1);
  tzset();
  struct timeval tv = {mktime(&t), 0};
  settimeofday(&tv, nullptr);
  setenv("TZ", TZ_INFO, 1);
  tzset();
}

static void sdInit() {
#if ENABLE_SD_BACKUP
  SPI.begin(18, 38, 23, 4);  // SCK, MISO, MOSI, CS（LCD と共有）
  sdOk = SD.begin(GPIO_NUM_4, SPI, 25000000);
#endif
}

static void sdSave() {
  if (!sdOk || !rec.hasData()) return;
  SD.mkdir("/diy-kiro-bee");
  char name[48];
  struct tm t;
  if (timeIsValid(&t)) {
    snprintf(name, sizeof(name), "/diy-kiro-bee/%04d%02d%02d_%02d%02d%02d.wav", t.tm_year + 1900, t.tm_mon + 1,
             t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
  } else {
    snprintf(name, sizeof(name), "/diy-kiro-bee/%lu.wav", (unsigned long)millis());
  }
  File f = SD.open(name, FILE_WRITE);
  if (!f) return;
  const uint8_t* p = rec.wav();
  size_t left = rec.wavSize();
  while (left) {
    size_t n = min((size_t)16384, left);
    size_t w = f.write(p, n);
    if (w == 0) break;
    p += w;
    left -= w;
  }
  f.close();
}

// ----------------------------------------------------------------- モーション (IMU)
static uint32_t shakeFirstAt = 0, shakeLastPeakAt = 0, shakeIgnoreUntil = 0;
static int shakeCount = 0;
static float tiltSmooth = 0.0f;

static bool readAccel(float& x, float& y, float& z) {
  if (!M5.Imu.isEnabled()) return false;
  M5.Imu.update();
  return M5.Imu.getAccel(&x, &y, &z);
}

// 重力からのズレ(g)。静止していれば 0 に近い
static float motionDeviation() {
  float x, y, z;
  if (!readAccel(x, y, z)) return 0.0f;
  return fabsf(sqrtf(x * x + y * y + z * z) - 1.0f);
}

static void ignoreShakeFor(uint32_t ms) {
  shakeIgnoreUntil = millis() + ms;
  shakeCount = 0;
}

// 強い動きを SHAKE_PEAKS 回、1.5秒以内に検出したら true（向きには依存しない）
static bool detectShake() {
#if ENABLE_SHAKE_TO_RECORD
  uint32_t now = millis();
  if (now < shakeIgnoreUntil) return false;
  float dev = motionDeviation();
  if (dev > SHAKE_THRESHOLD_G && now - shakeLastPeakAt > 120) {
    shakeLastPeakAt = now;
    if (shakeCount == 0 || now - shakeFirstAt > 1500) {
      shakeFirstAt = now;
      shakeCount = 0;
    }
    if (++shakeCount >= SHAKE_PEAKS) {
      shakeCount = 0;
      return true;
    }
  } else if (shakeCount && now - shakeFirstAt > 1500) {
    shakeCount = 0;
  }
#endif
  return false;
}

// 振り終わるまで待つ（振った音を録音の先頭に入れないため）。最大 maxMs
static void waitUntilCalm(uint32_t maxMs) {
  uint32_t t0 = millis(), calmSince = millis();
  while (millis() - t0 < maxMs) {
    pump();
    if (motionDeviation() > 0.25f) calmSince = millis();
    if (millis() - calmSince > 250) break;
    delay(10);
  }
}

// 本体の左右の傾き -1.0〜1.0（+ = 右が下がっている）。軸の向きは TILT_INVERT で反転できる
static float tilt01() {
#if ENABLE_TILT_GAZE
  float x, y, z;
  if (!readAccel(x, y, z)) return 0.0f;
  float v = constrain(-x, -1.0f, 1.0f);
#if TILT_INVERT
  v = -v;
#endif
  if (flipped) v = -v;  // 本体を180°回して付けているので左右が逆になる
  tiltSmooth = tiltSmooth * 0.8f + v * 0.2f;
  return tiltSmooth;
#else
  return 0.0f;
#endif
}

// ----------------------------------------------------------------- Kiro（たまごっち）
static void drawPetFrame(int y, kiro::Act act, float level01 = 0.0f, float tilt = 0.0f) {
  kiro::draw(petCv, act, millis(), level01, tilt);
  petCv.pushSprite(0, y);
}

static kiro::Act homeAct() {
  uint32_t now = millis();
  if (now < happyUntil) return kiro::Act::Happy;
  if (now < pettedUntil) return kiro::Act::Petted;
  return kiro::Act::Idle;
}

// Kiro をタップ → 録音開始 / なでる（ドラッグ）→ ハート
static bool inKiroZone(int x, int y) { return x >= 70 && x < 250 && y >= kHomePetY && y < kHomePetY + kPetH; }

// ----------------------------------------------------------------- 画面の向き
static void applyRotation() { M5.Display.setRotation(flipped ? 2 : 0); }  // 0=正位置 2=180°

static void showIdle();

static void setFlip(bool on) {
  flipped = on;
  Preferences ui;
  ui.begin("ui", false);
  ui.putBool("flip", flipped);
  ui.end();
  applyRotation();
  buzz(1, 80);
  tiltSmooth = 0;
  showIdle();
}

// ----------------------------------------------------------------- 画面: 待機
static void drawIdleStatic() {
  auto& d = M5.Display;
  d.fillScreen(TFT_BLACK);
  d.fillRoundRect(100, 198, 120, 20, 10, TFT_RED);
  d.fillCircle(124, 208, 6, TFT_WHITE);
  d.setFont(&fonts::efontJA_16);
  d.setTextDatum(middle_left);
  d.setTextColor(TFT_WHITE, TFT_RED);
  d.drawString("REC", 140, 208);
  const char* a = pendingStep != Step::None ? "再送" : (hasResult ? "前回" : "");
  drawFooter(a, "REC", "");
}

static void drawIdleDynamic() {
  auto& d = M5.Display;
  // 上部ステータスバー: Wi-Fi / Kiro のレベルとおなか / バッテリー
  d.setFont(&fonts::efontJA_16);
  d.setTextDatum(middle_left);
  bool wifi = WiFi.status() == WL_CONNECTED;
  d.setTextColor(wifi ? TFT_GREEN : TFT_RED, TFT_BLACK);
  d.drawString(wifi ? "Wi-Fi OK " : "Wi-Fi NG ", 4, 10);

  char lvText[8];
  snprintf(lvText, sizeof(lvText), "Lv%d ", kiro::level());
  d.setTextColor(kAccent, TFT_BLACK);
  d.drawString(lvText, 100, 10);
  kiro::drawHearts(d, 140, 4);

  int lv = M5.Power.getBatteryLevel();
  bool known = lv >= 0 && lv <= 100 && M5.Power.getBatteryVoltage() > 2500;
  char b[16];
  if (known) snprintf(b, sizeof(b), "BAT %d%%%s", lv, M5.Power.isCharging() ? "+" : " ");
  else snprintf(b, sizeof(b), "BAT --%%  ");
  d.setTextDatum(middle_right);
  d.setTextColor(known && lv <= 20 ? TFT_RED : TFT_WHITE, TFT_BLACK);
  d.drawString(b, kW - 4, 10);

  // 時計
  struct tm t;
  bool ok = timeIsValid(&t);
  char hm[8];
  if (ok) snprintf(hm, sizeof(hm), "%02d:%02d", t.tm_hour, t.tm_min);
  else snprintf(hm, sizeof(hm), "--:--");
  d.setFont(&fonts::Font7);
  d.setTextDatum(middle_center);
  d.setTextColor(TFT_WHITE, TFT_BLACK);
  d.drawString(hm, 160, 152);

  static const char* wd[] = {"日", "月", "火", "水", "木", "金", "土"};
  char date[40];
  d.setFont(&fonts::efontJA_16);
  if (millis() < levelUpUntil) {
    snprintf(date, sizeof(date), "★ LEVEL UP! Lv%d ★      ", kiro::level());
    d.setTextColor(kAccent, TFT_BLACK);
  } else {
    if (ok) snprintf(date, sizeof(date), "%04d/%02d/%02d (%s)   ", t.tm_year + 1900, t.tm_mon + 1, t.tm_mday, wd[t.tm_wday]);
    else snprintf(date, sizeof(date), "時刻未設定            ");
    d.setTextColor(kGray, TFT_BLACK);
  }
  d.drawString(date, 160, 184);
}

// ----------------------------------------------------------------- 画面: 録音
static constexpr int kRecPetY = 32;
static constexpr int kMeterY = 148, kMeterH = 26;

static void drawRecordingStatic() {
  auto& d = M5.Display;
  d.fillScreen(TFT_BLACK);
  d.drawRect(20, kMeterY - 2, 280, kMeterH + 4, kGray);
  d.setFont(&fonts::efontJA_16);
  d.setTextDatum(middle_center);
  d.setTextColor(kGray, TFT_BLACK);
  d.drawString("タップで停止", 160, 194);
  drawFooter("", "停止", "");
}

static void drawRecordingDynamic() {
  auto& d = M5.Display;
  bool blink = (millis() / 500) % 2 == 0;
  d.fillCircle(30, 16, 9, blink ? TFT_RED : TFT_BLACK);
  d.setFont(&fonts::efontJA_24);
  d.setTextDatum(middle_left);
  d.setTextColor(TFT_RED, TFT_BLACK);
  d.drawString("REC", 48, 16);

  String el = fmtMmSs(rec.elapsedMs()) + " / " + fmtMmSs(rec.maxMs());
  d.setTextDatum(middle_right);
  d.setTextColor(TFT_WHITE, TFT_BLACK);
  d.drawString(el, kW - 12, 16);

  // Kiro が腕をバタバタ（音量が大きいほど速い）
  drawPetFrame(kRecPetY, kiro::Act::Listening, rec.level() / 100.0f);

  // 音量レベルメーター
  int w = 276;
  int fill = rec.level() * w / 100;
  uint16_t col = rec.level() > 85 ? TFT_RED : (rec.level() > 60 ? kAccent : TFT_GREEN);
  d.fillRect(22, kMeterY, fill, kMeterH, col);
  d.fillRect(22 + fill, kMeterY, w - fill, kMeterH, TFT_BLACK);
  int pk = 22 + rec.peak() * w / 100;
  d.drawFastVLine(min(pk, 22 + w - 1), kMeterY, kMeterH, TFT_WHITE);
}

// ----------------------------------------------------------------- 画面: 処理中
static void drawBusy(const String& title, int percent, const String& detail,
                     kiro::Act act = kiro::Act::Thinking) {
  auto& d = M5.Display;
  if (busyTitle != title) {
    d.fillScreen(TFT_BLACK);
    busyTitle = title;
  }
  drawPetFrame(2, act);

  d.setFont(&fonts::efontJA_24);
  d.setTextDatum(middle_center);
  d.setTextColor(TFT_WHITE, TFT_BLACK);
  d.drawString(title + "    ", 160, 120);

  // 停止からの経過時間（受け入れ条件: 1分以内）
  d.setFont(&fonts::Font7);
  d.setTextColor(kAccent, TFT_BLACK);
  d.drawString(fmtMmSs(millis() - stoppedAt), 160, 166);

  if (percent >= 0) {
    d.drawRect(30, 196, 260, 14, kGray);
    d.fillRect(32, 198, (256 * percent) / 100, 10, TFT_GREEN);
    d.fillRect(32 + (256 * percent) / 100, 198, 256 - (256 * percent) / 100, 10, TFT_BLACK);
  } else {
    d.fillRect(30, 196, 262, 16, TFT_BLACK);
  }
  d.setFont(&fonts::efontJA_16);
  d.setTextColor(kGray, TFT_BLACK);
  d.drawString(detail + "                ", 160, 228);
}

static void onUploadProgress(size_t sent, size_t total) {
  pump();
  drawBusy("アップロード中", (int)((uint64_t)sent * 100 / total), String((unsigned)(sent / 1024)) + " / " + String((unsigned)(total / 1024)) + " KB",
            kiro::Act::Uploading);
}

// ----------------------------------------------------------------- 画面: 結果 / エラー
static void renderContent() {
  canvas.fillSprite(TFT_BLACK);
  canvas.setFont(&fonts::efontJA_16);
  canvas.setTextDatum(top_left);
  auto& lines = tab == 0 ? summaryLines : transcriptLines;
  for (size_t i = 0; i < lines.size(); i++) {
    int y = (int)i * kLineH - scrollY;
    if (y < -kLineH || y > kContentH) continue;
    bool heading = lines[i].startsWith("【") || lines[i].startsWith("■");
    canvas.setTextColor(heading ? kAccent : TFT_WHITE);
    canvas.drawString(lines[i], 0, y);
  }
  int total = (int)lines.size() * kLineH;
  if (total > kContentH) {
    int barH = max(12, kContentH * kContentH / total);
    int barY = (kContentH - barH) * scrollY / (total - kContentH);
    canvas.fillRect(kContentW - 3, barY, 3, barH, kGray);
  }
  canvas.pushSprite(kContentX, kContentY);
}

static int maxScroll() {
  auto& lines = tab == 0 ? summaryLines : transcriptLines;
  return max(0, (int)lines.size() * kLineH - kContentH);
}

static void drawResult() {
  auto& d = M5.Display;
  d.fillScreen(TFT_BLACK);
  d.fillRect(0, 0, kW, 24, kDarkGray);
  d.setFont(&fonts::efontJA_16);
  d.setTextDatum(middle_center);
  d.setTextColor(tab == 0 ? kAccent : kGray, kDarkGray);
  d.drawString("要約", 80, 12);
  d.setTextColor(tab == 1 ? kAccent : kGray, kDarkGray);
  d.drawString("全文", 240, 12);
  d.drawFastHLine(tab == 0 ? 40 : 200, 23, 80, kAccent);
  renderContent();
  drawFooter(tab == 0 ? "全文" : "要約", "ホーム", "新規REC");
}

static void showResult() {
  screen = Screen::Result;
  tab = 0;
  scrollY = 0;
  drawResult();
}

static void showError(const String& title, const String& msg) {
  screen = Screen::Error;
  errTitle = title;
  errMsg = msg;
  auto& d = M5.Display;
  d.fillScreen(TFT_BLACK);
  d.fillRect(0, 0, kW, 28, TFT_RED);
  d.setFont(&fonts::efontJA_16);
  d.setTextDatum(middle_left);
  d.setTextColor(TFT_WHITE, TFT_RED);
  d.drawString(title, 8, 14);
  std::vector<String> lines;
  wrapText(d, msg, kW - 16, lines);
  d.setTextColor(TFT_WHITE, TFT_BLACK);
  for (size_t i = 0; i < lines.size() && i < 3; i++) {
    String line = lines[i];
    if (i == 2 && lines.size() > 3) line += "…";
    d.drawString(line, 8, 146 + i * kLineH);
  }
  d.setTextColor(kGray, TFT_BLACK);
  if (pendingStep != Step::None) d.drawString("録音データは保持しています", 8, 206);
  drawFooter(pendingStep != Step::None ? "再試行" : "", "ホーム", "");
  drawPetFrame(30, kiro::Act::Error);  // 以降のアニメーションは loop() が更新する
}

static void showIdle() {
  screen = Screen::Idle;
  if (celebratePending) {  // 結果を見ている間に食べた分を、ホームに戻ったときに喜ぶ
    happyUntil = millis() + 5000;
    celebratePending = false;
  }
  if (levelUpPending) {
    levelUpUntil = millis() + 8000;
    levelUpPending = false;
  }
  drawIdleStatic();
  drawIdleDynamic();
}

static void buildResultLines() {
  String s;
  if (result.title.length()) s += "■ " + result.title + "\n\n";
  s += result.summary.length() ? result.summary : "(要約なし)";
  canvas.setFont(&fonts::efontJA_16);
  wrapText(canvas, s, kContentW - 8, summaryLines);
  wrapText(canvas, result.transcript.length() ? result.transcript : "(文字起こしなし)", kContentW - 8, transcriptLines);
}

static const char* stageLabel(const String& stage) {
  if (stage == "transcribing") return "文字起こし中";
  if (stage == "summarizing") return "要約中";
  if (stage == "waiting_upload") return "音声を受信中";
  return "処理中";
}

// ----------------------------------------------------------------- パイプライン（送信 → 結果取得）
static void runPipeline() {
  screen = Screen::Busy;
  busyTitle = "";
  drawBusy("Wi-Fi確認中", -1, "");
  if (!connectWifi(15000)) {
    showError("Wi-Fiに接続できません", String("SSID: ") + WIFI_SSID + "\n電波とパスワードを確認してください。");
    return;
  }
  String err;

  // 署名付きURLは15分で失効するので、古ければ取り直す
  if (pendingStep == Step::Upload && millis() - uploadUrlAt > 12UL * 60 * 1000) pendingStep = Step::Create;

  if (pendingStep == Step::Create) {
    drawBusy("準備中", -1, "録音IDを取得");
    backend::Created c;
    if (!backend::createRecording(c, err)) {
      showError("サーバーに接続できません", err);
      return;
    }
    recId = c.id;
    uploadUrl = c.uploadUrl;
    uploadUrlAt = millis();
    pendingStep = Step::Upload;
  }

  if (pendingStep == Step::Upload) {
    drawBusy("アップロード中", 0, "");
    if (!backend::uploadWav(uploadUrl, rec.wav(), rec.wavSize(), onUploadProgress, err)) {
      if (err.indexOf("AccessDenied") >= 0 || err.indexOf("Expired") >= 0) pendingStep = Step::Create;
      showError("アップロード失敗", err);
      return;
    }
    pendingStep = Step::Poll;
  }

  // 結果のポーリング
  uint32_t pollStart = millis();
  int fails = 0;
  backend::Status st;
  String stage = "waiting_upload";
  while (true) {
    if (millis() - pollStart > POLL_TIMEOUT_MS) {
      showError("時間切れ", "結果が届きません。再試行すると続きから確認します。");
      return;
    }
    if (backend::fetchStatus(recId, st, err)) {
      fails = 0;
      if (st.state == "done") break;
      if (st.state == "error") {
        pendingStep = Step::Create;  // 再試行は録音IDの取得からやり直す
        showError("処理に失敗しました", st.error.length() ? st.error : "サーバー側でエラーが発生しました");
        return;
      }
      stage = st.stage;
    } else if (++fails >= 5) {
      showError("結果を取得できません", err);
      return;
    }
    uint32_t until = millis() + POLL_INTERVAL_MS;
    while (millis() < until) {
      pump();
      drawBusy(stageLabel(stage), -1, String("ID ") + recId.substring(9),
               stage == "waiting_upload" ? kiro::Act::Uploading : kiro::Act::Thinking);
      delay(50);
    }
  }

  result = st;
  hasResult = true;
  pendingStep = Step::None;
  buildResultLines();
  if (kiro::feed()) levelUpPending = true;  // 録音がごはん。レベルアップしたら知らせる
  celebratePending = true;
  buzz(2, 120, 100);
  showResult();
}

// ----------------------------------------------------------------- 録音の開始 / 停止
static void startRecording() {
  buzz(1, 120);   // 振動ノイズを録らないよう、マイクを開く前に鳴らす
  delay(60);
  if (!rec.start()) {
    showError("録音を開始できません", "マイクの初期化に失敗しました。");
    return;
  }
  pendingStep = Step::None;
  recStartedAt = millis();
  ignoreShakeFor(2000);  // 開始時の振動や、振り終わりの動きを拾わない
  screen = Screen::Recording;
  drawRecordingStatic();
}

static void stopRecording() {
  rec.stop();
  buzz(2);
  ignoreShakeFor(2000);
  stoppedAt = millis();
  if (rec.elapsedMs() < 1000) {
    showError("録音が短すぎます", "1秒以上録音してください。");
    return;
  }
  pendingStep = Step::Create;
  if (sdOk) {
    screen = Screen::Busy;
    drawBusy("SDに保存中", -1, "");
    sdSave();
  }
  runPipeline();
}

// ----------------------------------------------------------------- 起動
static void bootLog(const String& s, uint16_t color = TFT_WHITE) {
  M5.Display.setTextColor(color, TFT_BLACK);
  M5.Display.println(s);
}

void setup() {
  auto cfg = M5.config();
  cfg.internal_spk = false;  // 録音とスピーカーは I2S を共有。使わない
  cfg.internal_mic = true;
  M5.begin(cfg);

  {  // 保存済みの画面の向き（無ければ config.h の SCREEN_FLIP）
    Preferences ui;
    ui.begin("ui", true);
    flipped = ui.getBool("flip", SCREEN_FLIP != 0);
    ui.end();
  }
  applyRotation();
  M5.Touch.setHoldThresh(1200);  // 時計の長押し（画面反転）を誤って起動しないよう少し長めに

  M5.Display.setBrightness(120);
  M5.Display.setFont(&fonts::efontJA_16);
  M5.Display.setTextDatum(top_left);
  M5.Display.setCursor(0, 0);
  M5.Display.fillScreen(TFT_BLACK);
  bootLog("DIY Kiro Bee 起動中...", kAccent);

  // 録音バッファは先に確保する。結果表示用キャンバス(約108KB)と TLS 用に余裕を残す。
  if (!rec.begin(MAX_RECORD_SECONDS, 640 * 1024)) {
    bootLog("PSRAM確保に失敗", TFT_RED);
    bootLog("platformio.ini の -DBOARD_HAS_PSRAM を確認", TFT_RED);
    while (true) delay(1000);
  }
  bootLog(String("PSRAM OK: 最大録音 ") + (rec.maxMs() / 1000) + "秒",
          rec.maxMs() / 1000 < MAX_RECORD_SECONDS ? TFT_YELLOW : TFT_WHITE);

  canvas.setColorDepth(16);
  canvas.setPsram(true);
  canvas.createSprite(kContentW, kContentH);
  petCv.setColorDepth(16);
  petCv.setPsram(true);
  petCv.createSprite(kW, kPetH);
  kiro::begin();

#if ENABLE_SD_BACKUP
  sdInit();
  bootLog(sdOk ? "microSD: あり (バックアップ保存)" : "microSD: なし (PSRAMのみ)");
#endif

  bootLog(M5.Imu.isEnabled() ? "IMU: あり (シェイク/傾き)" : "IMU: 見つかりません (シェイク/傾きは無効)",
          M5.Imu.isEnabled() ? TFT_WHITE : TFT_YELLOW);

  bootLog(String("Wi-Fi: ") + WIFI_SSID + " に接続中...");
  if (connectWifi(20000)) {
    bootLog("Wi-Fi: 接続OK", TFT_GREEN);
    bootLog("NTP: 時刻同期中...");
    if (syncTime()) bootLog("NTP: 同期OK (RTC更新)", TFT_GREEN);
    else {
      bootLog("NTP: 失敗。RTCの時刻を使います", TFT_YELLOW);
      loadTimeFromRtc();
    }
  } else {
    bootLog("Wi-Fi: 接続できません", TFT_RED);
    loadTimeFromRtc();
  }
  delay(800);
  showIdle();
}

void loop() {
  pump();
  static uint32_t lastTick = 0;

  switch (screen) {
    case Screen::Idle: {
      auto t = M5.Touch.getDetail();
      bool shaken = detectShake();
      if (t.wasHold() && t.y >= 128 && t.y < 196) {
        setFlip(!flipped);  // 時計の長押しで画面の上下を入れ替える
      } else if (btnB() || tappedIn(80, 192, 160, 24) || (t.wasClicked() && inKiroZone(t.x, t.y)) || shaken) {
        if (shaken) waitUntilCalm(1500);
        startRecording();  // Kiro をタップ / 手首を振っても録音が始まる
      } else if (btnA()) {
        if (pendingStep != Step::None) runPipeline();
        else if (hasResult) showResult();
      } else {
        if (t.isDragging() && inKiroZone(t.x, t.y)) pettedUntil = millis() + 1200;  // なでなで
        static uint32_t lastFrame = 0, lastSec = 0;
        if (millis() - lastFrame > 66) {
          lastFrame = millis();
          drawPetFrame(kHomePetY, homeAct(), 0.0f, tilt01());
        }
        if (millis() - lastSec > 1000) {
          lastSec = millis();
          kiro::tick();
          drawIdleDynamic();
        }
      }
      break;
    }

    case Screen::Recording:
      rec.update();
      if (millis() - lastTick > 66) {
        lastTick = millis();
        drawRecordingDynamic();
      }
      if ((millis() - recStartedAt > 500 && anyTap()) || rec.reachedLimit()
#if SHAKE_STOPS_RECORDING
          || (millis() - recStartedAt > 2000 && detectShake())
#endif
      ) {
        stopRecording();
      }
      break;

    case Screen::Result: {
      auto t = M5.Touch.getDetail();
      if (t.isDragging() && t.y < 212) {
        int ns = constrain(scrollY - t.deltaY(), 0, maxScroll());
        if (ns != scrollY) {
          scrollY = ns;
          renderContent();
        }
      }
      bool shaken = detectShake();
      if (btnA() || tappedIn(0, 0, kW, 24)) {
        tab = 1 - tab;
        scrollY = 0;
        drawResult();
      } else if (btnB()) {
        showIdle();
      } else if (btnC() || shaken) {
        if (shaken) waitUntilCalm(1500);
        startRecording();
      }
      break;
    }

    case Screen::Error: {
      if (btnA() && pendingStep != Step::None) runPipeline();
      else if (btnB()) showIdle();
      else if (millis() - lastTick > 66) {
        lastTick = millis();
        drawPetFrame(30, kiro::Act::Error);
      }
      break;
    }

    case Screen::Busy:
      break;
  }
  delay(5);
}
