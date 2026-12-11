#include "recorder.h"

#include <M5Unified.h>
#include <esp_heap_caps.h>
#include <math.h>

#include "config.h"

namespace {
constexpr size_t kChunk = 1024;  // 1回に積むサンプル数 (64ms)。描画中も途切れないよう余裕を持たせる

uint8_t levelFromRms(float rms) {
  if (rms < 1.0f) return 0;
  float db = 20.0f * log10f(rms / 32768.0f);  // -90dB ... 0dB
  float v = (db + 60.0f) / 60.0f * 100.0f;     // -60dB..0dB を 0..100 に
  if (v < 0) v = 0;
  if (v > 100) v = 100;
  return (uint8_t)v;
}

void put32(uint8_t* p, uint32_t v) {
  p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
}
void put16(uint8_t* p, uint16_t v) { p[0] = v & 0xff; p[1] = (v >> 8) & 0xff; }
}  // namespace

bool Recorder::begin(uint32_t maxSeconds, size_t reserveBytes) {
  size_t freeBlock = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM);
  if (freeBlock <= reserveBytes + kWavHeaderSize + kChunk * sizeof(int16_t) * 2) return false;
  size_t byMemory = (freeBlock - reserveBytes - kWavHeaderSize) / sizeof(int16_t);
  size_t bySeconds = (size_t)kSampleRate * maxSeconds;
  maxSamples_ = (min(byMemory, bySeconds) / kChunk) * kChunk;
  buf_ = (uint8_t*)heap_caps_malloc(kWavHeaderSize + maxSamples_ * sizeof(int16_t),
                                    MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf_) return false;
  samples_ = (int16_t*)(buf_ + kWavHeaderSize);
  return true;
}

bool Recorder::start() {
  if (!buf_ || recording_) return false;
  M5.Speaker.end();  // I2S を共有するのでスピーカーを止めてからマイクを開く
  auto cfg = M5.Mic.config();
  cfg.sample_rate = kSampleRate;
#ifdef MIC_MAGNIFICATION
  cfg.magnification = MIC_MAGNIFICATION;
#endif
  M5.Mic.config(cfg);
  if (!M5.Mic.begin()) return false;

  wavSize_ = 0;
  pos_ = 0;
  completed_ = 0;
  level_ = peak_ = 0;
  recording_ = true;
  update();
  return true;
}

void Recorder::update() {
  if (!recording_) return;

  // M5.Mic.record() は非同期。最大2本のバッファを積んでおけば途切れない。
  size_t inflight = M5.Mic.isRecording();
  while (inflight < 2 && pos_ + kChunk <= maxSamples_) {
    if (!M5.Mic.record(samples_ + pos_, kChunk, kSampleRate)) break;
    pos_ += kChunk;
    inflight++;
  }
  size_t queued = M5.Mic.isRecording();
  completed_ = pos_ >= queued * kChunk ? pos_ - queued * kChunk : 0;

  // 直近に完了した 1 チャンクの RMS を音量とする
  if (completed_ >= kChunk) {
    const int16_t* p = samples_ + completed_ - kChunk;
    float sum = 0;
    for (size_t i = 0; i < kChunk; i++) sum += (float)p[i] * p[i];
    uint8_t lv = levelFromRms(sqrtf(sum / kChunk));
    level_ = (level_ * 2 + lv * 3) / 5;  // 少しなめらかに
    uint32_t now = millis();
    if (level_ >= peak_ || now - peakAt_ > 800) {
      peak_ = level_;
      peakAt_ = now;
    }
  }
}

uint32_t Recorder::elapsedMs() const {
  return (uint32_t)((uint64_t)(recording_ ? completed_ : (wavSize_ > kWavHeaderSize ? (wavSize_ - kWavHeaderSize) / 2 : 0)) * 1000 / kSampleRate);
}

void Recorder::stop() {
  if (!recording_) return;
  // 積んだバッファが完了するまで待つ（最大でも数十ms）
  uint32_t t0 = millis();
  while (M5.Mic.isRecording() && millis() - t0 < 500) delay(1);
  size_t count = pos_;
  M5.Mic.end();
  recording_ = false;

#if MIC_NORMALIZE
  normalize(count);
#endif
  writeHeader(count);
}

void Recorder::normalize(size_t n) {
  int32_t maxAbs = 0;
  for (size_t i = 0; i < n; i++) {
    int32_t a = abs((int32_t)samples_[i]);
    if (a > maxAbs) maxAbs = a;
  }
  if (maxAbs < 200) return;  // ほぼ無音: 雑音を増幅しない
  float gain = 0.8f * 32767.0f / maxAbs;
  if (gain > 16.0f) gain = 16.0f;
  if (gain <= 1.05f) return;
  for (size_t i = 0; i < n; i++) {
    int32_t v = (int32_t)(samples_[i] * gain);
    samples_[i] = (int16_t)constrain(v, -32768, 32767);
  }
}

void Recorder::writeHeader(size_t n) {
  uint32_t dataBytes = (uint32_t)(n * sizeof(int16_t));
  uint8_t* h = buf_;
  memcpy(h, "RIFF", 4);
  put32(h + 4, 36 + dataBytes);
  memcpy(h + 8, "WAVEfmt ", 8);
  put32(h + 16, 16);              // fmt チャンクサイズ
  put16(h + 20, 1);               // PCM
  put16(h + 22, 1);               // モノラル
  put32(h + 24, kSampleRate);
  put32(h + 28, kSampleRate * 2); // byte rate
  put16(h + 32, 2);               // block align
  put16(h + 34, 16);              // bits per sample
  memcpy(h + 36, "data", 4);
  put32(h + 40, dataBytes);
  wavSize_ = kWavHeaderSize + dataBytes;
}
