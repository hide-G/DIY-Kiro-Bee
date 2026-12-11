// Kiro 風のゴーストを育てる「たまごっち」機能。
//  - 録音が完了するとごはん（おなか）が増え、録音の回数でレベルが上がる
//  - 時間が経つとおなかが減る（10分で1ポイント。100 → 0 まで約16時間）
//  - 状態（待機・録音・アップロード・処理中・完了・エラー）に合わせてドット絵が動く
// ドット絵は自作のゴースト（16x16）をコードで描いている。画像ファイルは使わない。
#pragma once

#include <M5Unified.h>

namespace kiro {

enum class Act {
  Idle,       // 待機。おなかの状態で表情が変わる
  Listening,  // 録音中。腕をバタバタさせる
  Uploading,  // アップロード中
  Thinking,   // 文字起こし・要約中
  Happy,      // 完了。ジャンプしてハート
  Error,      // エラー。目が×
  Petted,     // なでられている
};

void begin();                 // NVS(Preferences) から状態を読み込む
void tick();                  // 1秒に1回ほど呼ぶ。時刻が確定したら基準時刻を保存する

int hunger();                 // 0-100 (100 = まんぷく)
int hearts();                 // 0-5 （おなかゲージ表示用）
int level();                  // 1-9
uint32_t feedCount();         // これまでの録音回数
bool feed();                  // 録音完了で呼ぶ。レベルアップしたら true

// 1コマ描画。cv 全体を背景色で塗ってからゴーストを描く。
// level01: 録音中の音量 0.0-1.0（腕の動きの速さに使う）
// tilt: 本体の傾き -1.0(左)〜1.0(右)。待機中の視線と体の傾きに使う
void draw(lgfx::LGFXBase& cv, Act act, uint32_t ms, float level01, float tilt = 0.0f);

// おなかゲージ（ハート5個）を描く
void drawHearts(lgfx::LGFXBase& g, int x, int y);

}  // namespace kiro
