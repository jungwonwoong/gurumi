// =====================================================================PU6050()
// gurumi_audio_match.h
//
// 구루미 마이크 "앞단 처리(front-end)" 공용 코드.
//
//  - 녹음(음성 수집)할 때: 앱으로 보낼 ADPCM 코드를 만든다.
//  - 추론(음성 인식)할 때: 같은 처리를 거친 소리를 AI 모델에 넣는다.
//
// 두 곳이 "똑같은 코드"를 쓰므로, 학습 데이터(앱에서 수집)와
// 실시간 추론 입력의 소리가 같아진다.
//
//   마이크 원본(16bit) -> DC 제거 -> 4배 증폭 -> 4bit IMA-ADPCM 압축
//                                              -> (압축을 푼 소리 = 앱이 저장하는 소리)
//
// 순수 C++ 이므로 PC에서도 테스트할 수 있다 (Arduino 의존성 없음).
// =====================================================================
#pragma once
#include <stdint.h>

static inline const int *gurumiAdpcmStepTable() {
  static const int t[89] = {
      7, 8, 9, 10, 11, 12, 13, 14, 16, 17,
      19, 21, 23, 25, 28, 31, 34, 37, 41, 45,
      50, 55, 60, 66, 73, 80, 88, 97, 107, 118,
      130, 143, 157, 173, 190, 209, 230, 253, 279, 307,
      337, 371, 408, 449, 494, 544, 598, 658, 724, 796,
      876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066,
      2272, 2499, 2749, 3024, 3327, 3660, 4026, 4428, 4871, 5358,
      5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899,
      15289, 16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767};
  return t;
}

static inline const int *gurumiAdpcmIndexTable() {
  static const int t[16] = {-1, -1, -1, -1, 2, 4, 6, 8,
                            -1, -1, -1, -1, 2, 4, 6, 8};
  return t;
}

class GurumiMicFrontEnd {
 public:
  GurumiMicFrontEnd() { reset(); }

  // 녹음/추론을 새로 시작할 때 호출 (필터와 ADPCM 상태 초기화)
  void reset() {
    lastX_ = 0.0f;
    lastY_ = 0.0f;
    predicted_ = 0;
    stepIndex_ = 0;
  }

  // 마이크 원본 샘플 1개 -> ADPCM 4비트 코드(0~15) 반환
  uint8_t encode(int16_t raw) {
    // 1) DC 제거 (고역 통과 필터)
    float x = (float)raw;
    float y = x - lastX_ + 0.995f * lastY_;
    lastX_ = x;
    lastY_ = y;

    // 2) 4배 증폭 + 클램핑
    int32_t amplified = (int32_t)(y * 4.0f);
    if (amplified > 32767) amplified = 32767;
    else if (amplified < -32768) amplified = -32768;
    int16_t sample = (int16_t)amplified;

    // 3) IMA-ADPCM 인코딩
    int predictor = predicted_;
    int step = gurumiAdpcmStepTable()[stepIndex_];
    int diff = sample - predictor;
    uint8_t nibble = 0;

    if (diff < 0) { nibble |= 8; diff = -diff; }
    int delta = step >> 3;
    if (diff >= step) { nibble |= 4; diff -= step; delta += step; }
    step >>= 1;
    if (diff >= step) { nibble |= 2; diff -= step; delta += step; }
    step >>= 1;
    if (diff >= step) { nibble |= 1; delta += step; }

    if (nibble & 8) predictor -= delta;
    else predictor += delta;

    if (predictor > 32767) predictor = 32767;
    else if (predictor < -32768) predictor = -32768;

    predicted_ = predictor;
    stepIndex_ += gurumiAdpcmIndexTable()[nibble];
    if (stepIndex_ < 0) stepIndex_ = 0;
    else if (stepIndex_ > 88) stepIndex_ = 88;

    return nibble;
  }

  // 방금 encode() 한 샘플을 앱이 디코딩했을 때 얻게 되는 값
  // (IMA-ADPCM은 인코더 내부 예측값 == 디코더 출력값)
  int16_t lastDecoded() const { return (int16_t)predicted_; }

  // 추론용: 원본 샘플 -> "앱에 저장되는 것과 똑같은" 샘플
  int16_t process(int16_t raw) {
    encode(raw);
    return lastDecoded();
  }

 private:
  float lastX_, lastY_;
  int predicted_;
  int stepIndex_;
};
