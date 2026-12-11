#include "kiro.h"

#include <Preferences.h>
#include <math.h>
#include <time.h>

namespace kiro {
namespace {

// ---------------------------------------------------------------- 状態の保存
Preferences prefs;
uint32_t count_ = 0;     // 録音回数
uint8_t base_ = 70;      // fedAt 時点のおなか
uint32_t fedAt_ = 0;     // 最後にごはんを食べた時刻 (epoch 秒)。0 = 未確定

constexpr uint32_t kMinValidEpoch = 1700000000;  // 2023-11 以降なら時刻が合っているとみなす
constexpr uint32_t kSecondsPerPoint = 600;       // 10分で1ポイント減る

bool clockValid() { return (uint32_t)time(nullptr) > kMinValidEpoch; }

void save() {
  prefs.putUInt("count", count_);
  prefs.putUChar("base", base_);
  prefs.putUInt("fedAt", fedAt_);
}

// ---------------------------------------------------------------- ドット絵
// 体 16x16。X が白。下の2行（すそ）は2種類を交互に使ってゆらゆらさせる。
const char* kBody[14] = {
    "................",
    ".....XXXXXX.....",
    "...XXXXXXXXXX...",
    "..XXXXXXXXXXXX..",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
    ".XXXXXXXXXXXXXX.",
};
const char* kSkirtA[2] = {".XXXX.XXXX.XXXX.", ".XX.XX.XX.XX.XX."};
const char* kSkirtB[2] = {".XXX.XXXX.XXXXX.", "..XX.XX..XX.XX.."};

const char* kHeart[6] = {
    ".XX.XX.",
    "XXXXXXX",
    "XXXXXXX",
    ".XXXXX.",
    "..XXX..",
    "...X...",
};

struct Ctx {
  lgfx::LGFXBase* g;
  int ox, oy, s;  // 16x16 グリッドの左上と1ドットの大きさ
};

// 1ドットの塗り（グリッド座標。はみ出しも描ける）
void px(const Ctx& c, int gx, int gy, int gw, int gh, uint16_t col) {
  c.g->fillRect(c.ox + gx * c.s, c.oy + gy * c.s, gw * c.s, gh * c.s, col);
}

void bitmapRows(const Ctx& c, const char* const* rows, int n, int gy0, uint16_t col) {
  for (int r = 0; r < n; r++) {
    const char* line = rows[r];
    int x = 0;
    while (line[x]) {
      if (line[x] == 'X') {
        int e = x;
        while (line[e] == 'X') e++;
        px(c, x, gy0 + r, e - x, 1, col);
        x = e;
      } else {
        x++;
      }
    }
  }
}

void heart(lgfx::LGFXBase& g, int x, int y, int scale, uint16_t col) {
  for (int r = 0; r < 6; r++)
    for (int cidx = 0; cidx < 7; cidx++)
      if (kHeart[r][cidx] == 'X') g.fillRect(x + cidx * scale, y + r * scale, scale, scale, col);
}

enum class Eyes { Open, Blink, Happy, X, Wide, Sleep, Droop };
enum class Mouth { None, Smile, Open, Flat, Wavy };

void drawEyes(const Ctx& c, Eyes e, int gaze, uint16_t ink) {
  int lx = 4 + gaze, rx = 10 + gaze;
  switch (e) {
    case Eyes::Open:
      px(c, lx, 6, 2, 3, ink);
      px(c, rx, 6, 2, 3, ink);
      break;
    case Eyes::Wide:
      px(c, lx - 1, 5, 3, 4, ink);
      px(c, rx - 1, 5, 3, 4, ink);
      px(c, lx - 1, 5, 1, 1, 0xFFFF);  // ハイライト
      px(c, rx - 1, 5, 1, 1, 0xFFFF);
      break;
    case Eyes::Blink:
      px(c, lx, 8, 2, 1, ink);
      px(c, rx, 8, 2, 1, ink);
      break;
    case Eyes::Sleep:
      px(c, lx - 1, 8, 3, 1, ink);
      px(c, rx - 1, 8, 3, 1, ink);
      break;
    case Eyes::Happy:  // ^ ^
      for (int k = 0; k < 2; k++) {
        int x0 = k == 0 ? lx - 1 : rx - 1;
        px(c, x0, 8, 1, 1, ink);
        px(c, x0 + 1, 7, 1, 1, ink);
        px(c, x0 + 2, 8, 1, 1, ink);
      }
      break;
    case Eyes::X:
      for (int k = 0; k < 2; k++) {
        int x0 = k == 0 ? lx - 1 : rx - 1;
        px(c, x0, 6, 1, 1, ink);
        px(c, x0 + 2, 6, 1, 1, ink);
        px(c, x0 + 1, 7, 1, 1, ink);
        px(c, x0, 8, 1, 1, ink);
        px(c, x0 + 2, 8, 1, 1, ink);
      }
      break;
    case Eyes::Droop:  // しょんぼり: 小さめで下がった目
      px(c, lx, 7, 2, 2, ink);
      px(c, rx, 7, 2, 2, ink);
      px(c, lx + 2, 6, 1, 1, ink);  // 内側を上げて「しょんぼり」の八の字にする
      px(c, rx - 1, 6, 1, 1, ink);
      break;
  }
}

void drawMouth(const Ctx& c, Mouth m, uint16_t ink) {
  switch (m) {
    case Mouth::None: break;
    case Mouth::Smile:
      px(c, 6, 10, 1, 1, ink);
      px(c, 7, 11, 2, 1, ink);
      px(c, 9, 10, 1, 1, ink);
      break;
    case Mouth::Open: px(c, 7, 10, 2, 2, ink); break;
    case Mouth::Flat: px(c, 7, 11, 2, 1, ink); break;
    case Mouth::Wavy:
      px(c, 6, 11, 1, 1, ink);
      px(c, 7, 10, 1, 1, ink);
      px(c, 8, 11, 1, 1, ink);
      px(c, 9, 10, 1, 1, ink);
      break;
  }
}

// 腕: 左右の体の横に 2x3。y は上端（グリッド）
void drawArms(const Ctx& c, int y, uint16_t col) {
  px(c, -1, y, 2, 3, col);
  px(c, 15, y, 2, 3, col);
}

void drawAccessories(const Ctx& c, int lv, lgfx::LGFXBase& g) {
  if (lv >= 2) {  // ほっぺ
    uint16_t pink = g.color565(255, 150, 175);
    px(c, 3, 9, 2, 1, pink);
    px(c, 11, 9, 2, 1, pink);
  }
  if (lv >= 3) {  // リボン
    uint16_t rb = g.color565(255, 90, 140);
    px(c, 9, 0, 2, 2, rb);
    px(c, 12, 0, 2, 2, rb);
    px(c, 11, 1, 1, 1, rb);
  }
  if (lv >= 5) {  // 王冠
    uint16_t gold = g.color565(255, 215, 0);
    px(c, 4, 0, 6, 1, gold);
    px(c, 4, -1, 1, 1, gold);
    px(c, 6, -1, 2, 1, gold);
    px(c, 9, -1, 1, 1, gold);
  }
}

void sparkle(lgfx::LGFXBase& g, int x, int y, int r, uint16_t col) {
  g.drawFastHLine(x - r, y, 2 * r + 1, col);
  g.drawFastVLine(x, y - r, 2 * r + 1, col);
}

}  // namespace

// ---------------------------------------------------------------- 公開 API
void begin() {
  prefs.begin("kiro", false);
  count_ = prefs.getUInt("count", 0);
  base_ = prefs.getUChar("base", 70);
  fedAt_ = prefs.getUInt("fedAt", 0);
}

void tick() {
  if (fedAt_ == 0 && clockValid()) {  // 初めて時刻が分かったら、そこから減り始める
    fedAt_ = (uint32_t)time(nullptr);
    save();
  }
}

int hunger() {
  if (fedAt_ == 0 || !clockValid()) return base_;
  uint32_t now = (uint32_t)time(nullptr);
  if (now < fedAt_) return base_;
  int h = (int)base_ - (int)((now - fedAt_) / kSecondsPerPoint);
  return h < 0 ? 0 : h;
}

int hearts() { return (hunger() + 19) / 20; }

int level() {
  int lv = 1 + (int)(count_ / 3);
  return lv > 9 ? 9 : lv;
}

uint32_t feedCount() { return count_; }

bool feed() {
  int before = level();
  int h = hunger() + 40;
  base_ = h > 100 ? 100 : h;
  fedAt_ = clockValid() ? (uint32_t)time(nullptr) : 0;
  count_++;
  save();
  return level() > before;
}

void drawHearts(lgfx::LGFXBase& g, int x, int y) {
  int n = hearts();
  for (int i = 0; i < 5; i++) {
    uint16_t col = i < n ? g.color565(255, 80, 120) : g.color565(70, 70, 90);
    heart(g, x + i * 16, y, 2, col);
  }
}

void draw(lgfx::LGFXBase& g, Act act, uint32_t ms, float lvl, float tilt) {
  const uint16_t bg = g.color565(24, 24, 72);
  const uint16_t ink = g.color565(20, 20, 50);
  g.fillScreen(bg);

  const int W = g.width(), H = g.height();
  const int s = max(2, H / 19);  // 1ドットの大きさ（高さ 104 → 5）
  Ctx c{&g, (W - 16 * s) / 2, (H - 16 * s) / 2 + s, s};

  const int lv = level();
  const int h = hunger();
  const bool hungry = h > 0 && h < 25;
  const bool starving = h == 0;

  // ---- 動き（体の位置）
  int bob = (int)(sinf(ms / 450.0f) * s * 0.8f);  // ふわふわ
  int shake = 0;
  int lean = 0;
  float t = (ms % 1000) / 1000.0f;

  Eyes eyes = Eyes::Open;
  Mouth mouth = Mouth::Smile;
  int gaze = 0;
  int armY = 9;  // 腕の上端。9=下げている / 6=横 / 2=上
  bool blink = (ms % 3300) < 140;

  switch (act) {
    case Act::Idle:
      if (starving) {
        eyes = Eyes::Sleep; mouth = Mouth::None; bob = (int)(sinf(ms / 900.0f) * s * 0.5f);
      } else if (hungry) {
        eyes = Eyes::Droop; mouth = Mouth::Wavy; armY = 9;
      } else if (h < 60) {
        eyes = blink ? Eyes::Blink : Eyes::Open; mouth = Mouth::Flat;
      } else {
        eyes = blink ? Eyes::Blink : Eyes::Open; mouth = Mouth::Smile;
        armY = ((ms / 700) % 4 == 3) ? 6 : 9;  // ときどき手を上げる
      }
      break;

    case Act::Listening: {
      eyes = Eyes::Wide;
      mouth = lvl > 0.5f ? Mouth::Open : Mouth::Smile;
      // 音量が大きいほど速くバタバタ（周期 90〜220ms）
      uint32_t period = (uint32_t)(220 - 130 * constrain(lvl, 0.0f, 1.0f));
      armY = ((ms / period) % 2) ? 2 : 8;
      bob = (int)(sinf(ms / (period * 0.5f)) * s * 0.6f);
      break;
    }

    case Act::Uploading:
      eyes = Eyes::Open; mouth = Mouth::Smile;
      gaze = 1;  // 右（雲）を見る
      armY = ((ms / 150) % 2) ? 3 : 7;
      break;

    case Act::Thinking:
      eyes = Eyes::Open; mouth = Mouth::Flat;
      gaze = ((ms / 700) % 3) - 1;  // きょろきょろ
      armY = 6;
      if ((ms / 400) % 2) mouth = Mouth::Open;  // もぐもぐ
      break;

    case Act::Happy: {
      eyes = Eyes::Happy; mouth = Mouth::Open;
      armY = ((ms / 160) % 2) ? 2 : 4;
      float p = fabsf(sinf(ms / 220.0f));
      bob = -(int)(p * s * 2);  // ジャンプ（王冠が画面上端で切れない高さ）
      break;
    }

    case Act::Error:
      eyes = Eyes::X; mouth = Mouth::Wavy; armY = 9;
      shake = (int)(sinf(ms / 35.0f) * s * 0.7f);
      break;

    case Act::Petted:
      eyes = Eyes::Happy; mouth = Mouth::Smile;
      armY = ((ms / 220) % 2) ? 5 : 7;
      bob = (int)(sinf(ms / 120.0f) * s * 0.6f);
      break;
  }

  // 待機中は本体を傾けると、傾けた方を見て体も少し寄る
  if (act == Act::Idle && !starving) {
    float tl = constrain(tilt, -1.0f, 1.0f);
    gaze = tl > 0.35f ? 1 : (tl < -0.35f ? -1 : 0);
    lean = (int)(tl * s * 1.5f);
  }

  c.ox += shake + lean;
  c.oy += bob;

  // ---- 影
  int shadowW = 12 * s - abs(bob) / 2;
  g.fillEllipse(W / 2, c.oy + 16 * s - bob + s, shadowW / 2, s, g.color565(14, 14, 44));

  // ---- 体
  const uint16_t white = 0xFFFF;
  bitmapRows(c, kBody, 14, 0, white);
  bool wave = (ms / 320) % 2;
  bitmapRows(c, wave ? kSkirtB : kSkirtA, 2, 14, white);

  drawArms(c, armY, white);
  drawEyes(c, eyes, gaze, ink);
  drawMouth(c, mouth, ink);
  drawAccessories(c, lv, g);

  // ---- 演出
  g.setFont(&fonts::efontJA_16);
  g.setTextDatum(middle_center);

  switch (act) {
    case Act::Idle:
      if (starving) {
        g.setTextColor(g.color565(180, 200, 255), bg);
        int zy = (int)((ms / 40) % 40);
        g.drawString("Z", W / 2 + 56, c.oy + 4 * s - zy / 2);
        g.drawString("z", W / 2 + 70, c.oy + 2 * s - zy / 2);
      } else if (hungry && (ms / 600) % 2) {
        g.setTextColor(TFT_WHITE, bg);
        g.drawString("ぐぅ…", W / 2 + 62, c.oy + 5 * s);
      }
      break;

    case Act::Listening: {
      // 耳（音波）。音量に合わせて弧が増える
      uint16_t col = g.color565(120, 200, 255);
      int arcs = 1 + (int)(constrain(lvl, 0.0f, 1.0f) * 3);
      for (int i = 0; i < arcs; i++) {
        int r = 6 * s + i * s * 2;
        g.drawArc(c.ox - s * 2, c.oy + 7 * s, r, r + 2, 150, 210, col);
        g.drawArc(c.ox + 18 * s, c.oy + 7 * s, r, r + 2, 330, 30, col);
      }
      break;
    }

    case Act::Uploading: {
      // 雲に向かって点が流れる
      uint16_t col = g.color565(150, 210, 255);
      int cx = W / 2 + 62, cy = c.oy + 4 * s;
      g.fillCircle(cx, cy, 9, col);
      g.fillCircle(cx + 11, cy + 3, 7, col);
      g.fillCircle(cx - 10, cy + 4, 6, col);
      for (int i = 0; i < 3; i++) {
        float p = fmodf(t + i * 0.33f, 1.0f);
        g.fillCircle(c.ox + 17 * s + (int)(p * 36), c.oy + 8 * s - (int)(p * 18), 3, TFT_WHITE);
      }
      break;
    }

    case Act::Thinking: {
      int dots = 1 + (ms / 450) % 3;
      g.setTextColor(TFT_WHITE, bg);
      String d = "";
      for (int i = 0; i < dots; i++) d += "・";
      g.setTextDatum(middle_left);
      g.drawString(d, W / 2 + 46, c.oy + 2 * s);
      break;
    }

    case Act::Happy:
    case Act::Petted:
      for (int i = 0; i < 3; i++) {
        float p = fmodf((ms / 1100.0f) + i * 0.33f, 1.0f);
        int hx = W / 2 + (i - 1) * 40 + (int)(sinf(p * 6.28f + i) * 6);
        int hy = c.oy + 2 * s - (int)(p * 34);
        heart(g, hx - 7, hy, 2, g.color565(255, 90, 130));
      }
      if (act == Act::Happy) {
        uint16_t gold = g.color565(255, 230, 120);
        if ((ms / 200) % 2) sparkle(g, W / 2 - 62, c.oy + 3 * s, 5, gold);
        else sparkle(g, W / 2 + 64, c.oy + 5 * s, 5, gold);
      }
      break;

    case Act::Error: {
      uint16_t drop = g.color565(120, 200, 255);  // 汗
      g.fillCircle(c.ox + 14 * s, c.oy + 3 * s, 3, drop);
      break;
    }
  }
}

}  // namespace kiro
