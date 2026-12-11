// PSRAM バッファへ 16kHz / 16bit / モノラル で録音し、WAV として保持する。
// マイクとスピーカーは I2S(CLK=GPIO0) を共有するため、録音中はスピーカーを使わない。
#pragma once

#include <Arduino.h>

class Recorder {
 public:
  static constexpr uint32_t kSampleRate = 16000;
  static constexpr size_t kWavHeaderSize = 44;

  // PSRAM にバッファを確保する（起動時に1回）。
  // ESP32 は PSRAM のうち先頭 4MiB しか通常のメモリとして使えない（Core2 の 8MB の後半は使えない）。
  // そのため maxSeconds を要求しても、空き容量から reserveBytes を除いた分に自動で切り詰める。
  bool begin(uint32_t maxSeconds, size_t reserveBytes);

  bool start();          // 録音開始（以前のデータは破棄）
  void update();         // 定期的に呼ぶ。録音キューへバッファを供給する
  void stop();           // 録音停止して WAV ヘッダを書く

  bool isRecording() const { return recording_; }
  bool reachedLimit() const { return recording_ && pos_ >= maxSamples_; }
  uint32_t elapsedMs() const;   // 録音済み時間
  uint32_t maxMs() const { return (uint32_t)((uint64_t)maxSamples_ * 1000 / kSampleRate); }
  uint8_t level() const { return level_; }      // 0-100 (音量メーター用)
  uint8_t peak() const { return peak_; }        // 0-100 (ピークホールド)

  bool hasData() const { return wavSize_ > kWavHeaderSize; }
  const uint8_t* wav() const { return buf_; }
  size_t wavSize() const { return wavSize_; }
  void discard() { wavSize_ = 0; }

 private:
  void writeHeader(size_t sampleCount);
  void normalize(size_t sampleCount);

  uint8_t* buf_ = nullptr;
  int16_t* samples_ = nullptr;
  size_t maxSamples_ = 0;
  size_t pos_ = 0;        // キューに積んだサンプル数
  size_t completed_ = 0;  // 録音が完了したサンプル数
  size_t wavSize_ = 0;
  bool recording_ = false;
  uint8_t level_ = 0;
  uint8_t peak_ = 0;
  uint32_t peakAt_ = 0;
};
