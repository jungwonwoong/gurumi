// =====================================================================
// gurumi_kws.h  -  구루미 "구루미" 음성 인식 (온디바이스, 외부 라이브러리 없음)
//
//  마이크 소리(수집 때와 같은 앞단 처리 후) 1초
//    -> MFCC(특징 637개)  -> 작은 신경망(int8)  -> gurumi / noise / unknown 확률
//
//  앱의 GurumiMfcc.java / GurumiModel.java 와 같은 규격으로 계산한다.
//  규격 숫자(구간 길이, 필터 수 등)를 바꾸면 앱 쪽도 똑같이 바꿔야 한다.
//  Arduino 에 의존하지 않는 순수 C++ 이라 PC 에서 그대로 시험할 수 있다.
// =====================================================================
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

namespace gurumi {

static const int KWS_WINDOW = 16000;     // 1초
static const int KWS_SLICE = 4000;       // 0.25초마다 새로 판단
static const int KWS_FRAME_LEN = 400;
static const int KWS_FRAME_STRIDE = 320;
static const int KWS_NUM_FRAMES = 49;
static const int KWS_FFT = 512;
static const int KWS_BINS = 257;
static const int KWS_NMEL = 32;
static const int KWS_NMFCC = 13;
static const int KWS_NFEAT = 637;        // 49 x 13
static const int KWS_MAXH = 128;         // 은닉층 최대 크기
static const int KWS_MAXOUT = 8;

// ---------------------------------------------------------------------
// MFCC
// ---------------------------------------------------------------------
class MfccEngine {
 public:
  bool init() {
    const double GM_PI = 3.14159265358979323846;
    for (int i = 0; i < KWS_FRAME_LEN; i++) win_[i] = (float)(0.54 - 0.46 * cos(2.0 * GM_PI * i / (KWS_FRAME_LEN - 1)));
    for (int i = 0; i < KWS_FFT / 2; i++) {
      cos_[i] = (float)cos(2.0 * GM_PI * i / KWS_FFT);
      sin_[i] = (float)sin(2.0 * GM_PI * i / KWS_FFT);
    }
    for (int i = 0; i < KWS_FFT; i++) {
      int r = 0;
      for (int b = 0; b < 9; b++) if (i & (1 << b)) r |= 1 << (8 - b);
      rev_[i] = (uint16_t)r;
    }
    double lowMel = hzToMel(300.0), highMel = hzToMel(8000.0);
    double edge[KWS_NMEL + 2];
    for (int i = 0; i < KWS_NMEL + 2; i++) edge[i] = melToHz(lowMel + i * (highMel - lowMel) / (KWS_NMEL + 1));
    int total = 0;
    for (int m = 0; m < KWS_NMEL; m++) {
      double left = edge[m], center = edge[m + 1], right = edge[m + 2];
      int first = -1, last = -1;
      float w[KWS_BINS];
      for (int k = 0; k < KWS_BINS; k++) {
        double f = (double)k * 16000.0 / KWS_FFT;
        double v = 0.0;
        if (f > left && f <= center) v = (f - left) / (center - left);
        else if (f > center && f < right) v = (right - f) / (right - center);
        w[k] = 0.0f;
        if (v > 0.0) {
          w[k] = (float)v;
          if (first < 0) first = k;
          last = k;
        }
      }
      if (first < 0) return false;
      melStart_[m] = first;
      melLen_[m] = last - first + 1;
      melOff_[m] = total;
      if (total + melLen_[m] > MEL_W_MAX) return false;
      for (int k = first; k <= last; k++) melW_[total++] = w[k];
    }
    for (int k = 0; k < KWS_NMFCC; k++) {
      double sc = (k == 0) ? sqrt(1.0 / KWS_NMEL) : sqrt(2.0 / KWS_NMEL);
      for (int m = 0; m < KWS_NMEL; m++) dct_[k * KWS_NMEL + m] = (float)(sc * cos(GM_PI * k * (m + 0.5) / KWS_NMEL));
    }
    return true;
  }

  // pcm[0..16000) -> out[637]
  void compute(const int16_t* pcm, float* out) {
    const float inv = 1.0f / 32768.0f;
    for (int f = 0; f < KWS_NUM_FRAMES; f++) {
      const int16_t* p = pcm + f * KWS_FRAME_STRIDE;
      float xprev = 0.0f;
      for (int i = 0; i < KWS_FRAME_LEN; i++) {
        float x = (float)p[i] * inv;
        float y = (i == 0) ? x : x - 0.97f * xprev;
        xprev = x;
        re_[i] = y * win_[i];
      }
      for (int i = KWS_FRAME_LEN; i < KWS_FFT; i++) re_[i] = 0.0f;
      for (int i = 0; i < KWS_FFT; i++) im_[i] = 0.0f;
      fft();
      for (int k = 0; k < KWS_BINS; k++) power_[k] = re_[k] * re_[k] + im_[k] * im_[k];
      for (int m = 0; m < KWS_NMEL; m++) {
        float e = 0.0f;
        int s = melStart_[m], n = melLen_[m], o = melOff_[m];
        for (int k = 0; k < n; k++) e += power_[s + k] * melW_[o + k];
        logMel_[m] = logf(e + 1e-8f);
      }
      int ob = f * KWS_NMFCC;
      for (int k = 0; k < KWS_NMFCC; k++) {
        float acc = 0.0f;
        int d = k * KWS_NMEL;
        for (int m = 0; m < KWS_NMEL; m++) acc += logMel_[m] * dct_[d + m];
        out[ob + k] = acc;
      }
    }
  }

 private:
  static const int MEL_W_MAX = 1024;
  static double hzToMel(double hz) { return 2595.0 * log10(1.0 + hz / 700.0); }
  static double melToHz(double mel) { return 700.0 * (pow(10.0, mel / 2595.0) - 1.0); }

  void fft() {
    for (int i = 0; i < KWS_FFT; i++) {
      int j = rev_[i];
      if (j > i) {
        float t = re_[i]; re_[i] = re_[j]; re_[j] = t;
        t = im_[i]; im_[i] = im_[j]; im_[j] = t;
      }
    }
    for (int len = 2; len <= KWS_FFT; len <<= 1) {
      int half = len >> 1;
      int step = KWS_FFT / len;
      for (int i = 0; i < KWS_FFT; i += len) {
        for (int k = 0; k < half; k++) {
          float wr = cos_[k * step];
          float wi = -sin_[k * step];
          int a = i + k, b = a + half;
          float tr = re_[b] * wr - im_[b] * wi;
          float ti = re_[b] * wi + im_[b] * wr;
          re_[b] = re_[a] - tr;
          im_[b] = im_[a] - ti;
          re_[a] = re_[a] + tr;
          im_[a] = im_[a] + ti;
        }
      }
    }
  }

  float win_[KWS_FRAME_LEN];
  float cos_[KWS_FFT / 2], sin_[KWS_FFT / 2];
  uint16_t rev_[KWS_FFT];
  int melStart_[KWS_NMEL], melLen_[KWS_NMEL], melOff_[KWS_NMEL];
  float melW_[MEL_W_MAX];
  float dct_[KWS_NMFCC * KWS_NMEL];
  float re_[KWS_FFT], im_[KWS_FFT], power_[KWS_BINS], logMel_[KWS_NMEL];
};

// ---------------------------------------------------------------------
// CRC-32 (zip/Java 와 같은 값)
// ---------------------------------------------------------------------
static inline uint32_t crc32_ieee(const uint8_t* d, size_t n) {
  uint32_t c = 0xFFFFFFFFu;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int k = 0; k < 8; k++) c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
  }
  return ~c;
}

// ---------------------------------------------------------------------
// 모델 (파일 형식은 앱의 GurumiModel.java 설명 참고)
// ---------------------------------------------------------------------
class Model {
 public:
  Model() : buf_(nullptr), size_(0), valid_(false) {}
  ~Model() { release(); }

  // data 의 소유권을 넘겨받는다(성공/실패 모두). malloc 으로 만든 버퍼여야 한다.
  // 실패하면 false 와 이유(reason)를 돌려준다.
  bool load(uint8_t* data, size_t n, const char** reason) {
    release();
    const char* why = parse(data, n);
    if (why) {
      free(data);
      if (reason) *reason = why;
      return false;
    }
    buf_ = data; size_ = n; valid_ = true;
    return true;
  }

  bool valid() const { return valid_; }
  float threshold() const { return threshold_; }
  size_t size() const { return size_; }
  const uint8_t* data() const { return buf_; }

  void release() {
    valid_ = false;
    if (buf_) { free(buf_); buf_ = nullptr; }
    size_ = 0;
  }

  // 특징 637개(MFCC 그대로) -> 확률 nOut 개
  void predict(const float* feat, float* probs) {
    for (int i = 0; i < nIn_; i++) {
      int c = i % KWS_NMFCC;
      x_[i] = (feat[i] - mean_[c]) / std_[c];
    }
    for (int j = 0; j < h1_; j++) {
      float sum = 0.0f;
      const int8_t* w = w1_ + (size_t)j * nIn_;
      for (int i = 0; i < nIn_; i++) sum += (float)w[i] * x_[i];
      float z = sum * s1_[j] + b1_[j];
      a1_[j] = z > 0.0f ? z : 0.0f;
    }
    for (int j = 0; j < h2_; j++) {
      float sum = 0.0f;
      const int8_t* w = w2_ + (size_t)j * h1_;
      for (int i = 0; i < h1_; i++) sum += (float)w[i] * a1_[i];
      float z = sum * s2_[j] + b2_[j];
      a2_[j] = z > 0.0f ? z : 0.0f;
    }
    float z3[KWS_MAXOUT];
    float mx = -1e30f;
    for (int k = 0; k < nOut_; k++) {
      float sum = 0.0f;
      const int8_t* w = w3_ + (size_t)k * h2_;
      for (int i = 0; i < h2_; i++) sum += (float)w[i] * a2_[i];
      z3[k] = sum * s3_[k] + b3_[k];
      if (z3[k] > mx) mx = z3[k];
    }
    float den = 0.0f;
    for (int k = 0; k < nOut_; k++) { z3[k] = expf(z3[k] - mx); den += z3[k]; }
    for (int k = 0; k < nOut_; k++) probs[k] = z3[k] / den;
  }

 private:
  static uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | (p[1] << 8)); }
  static float rdf(const uint8_t* p) { float f; memcpy(&f, p, 4); return f; }

  const char* parse(const uint8_t* d, size_t n) {
    if (n < 64) return "short";
    uint32_t stored = (uint32_t)d[n - 4] | ((uint32_t)d[n - 3] << 8) | ((uint32_t)d[n - 2] << 16) | ((uint32_t)d[n - 1] << 24);
    if (crc32_ieee(d, n - 4) != stored) return "crc";
    if (d[0] != 'G' || d[1] != 'M' || d[2] != 'D' || d[3] != 'L') return "magic";
    if (d[4] != 1) return "version";
    nIn_ = rd16(d + 6); h1_ = rd16(d + 8); h2_ = rd16(d + 10); nOut_ = rd16(d + 12);
    int frames = rd16(d + 14), nm = rd16(d + 16);
    if (frames != KWS_NUM_FRAMES || nm != KWS_NMFCC || nIn_ != KWS_NFEAT) return "shape";
    if (h1_ < 1 || h1_ > KWS_MAXH || h2_ < 1 || h2_ > KWS_MAXH || nOut_ < 2 || nOut_ > KWS_MAXOUT) return "dims";
    size_t need = 24 + 8 * KWS_NMFCC + 8 * (size_t)(h1_ + h2_ + nOut_)
                + (size_t)h1_ * nIn_ + (size_t)h2_ * h1_ + (size_t)nOut_ * h2_ + 4;
    if (need != n) return "size";
    size_t o = 20;
    threshold_ = rdf(d + o); o += 4;
    for (int i = 0; i < KWS_NMFCC; i++, o += 4) mean_[i] = rdf(d + o);
    for (int i = 0; i < KWS_NMFCC; i++, o += 4) std_[i] = rdf(d + o);
    for (int i = 0; i < h1_; i++, o += 4) s1_[i] = rdf(d + o);
    for (int i = 0; i < h1_; i++, o += 4) b1_[i] = rdf(d + o);
    w1_ = (const int8_t*)(d + o); o += (size_t)h1_ * nIn_;
    for (int i = 0; i < h2_; i++, o += 4) s2_[i] = rdf(d + o);
    for (int i = 0; i < h2_; i++, o += 4) b2_[i] = rdf(d + o);
    w2_ = (const int8_t*)(d + o); o += (size_t)h2_ * h1_;
    for (int i = 0; i < nOut_; i++, o += 4) s3_[i] = rdf(d + o);
    for (int i = 0; i < nOut_; i++, o += 4) b3_[i] = rdf(d + o);
    w3_ = (const int8_t*)(d + o); o += (size_t)nOut_ * h2_;
    for (int i = 0; i < KWS_NMFCC; i++) if (!(std_[i] > 1e-6f)) return "std";
    return nullptr;
  }

  uint8_t* buf_; size_t size_; bool valid_;
  int nIn_ = 0, h1_ = 0, h2_ = 0, nOut_ = 0;
  float threshold_ = 0.85f;
  float mean_[KWS_NMFCC], std_[KWS_NMFCC];
  float s1_[KWS_MAXH], b1_[KWS_MAXH], s2_[KWS_MAXH], b2_[KWS_MAXH], s3_[KWS_MAXOUT], b3_[KWS_MAXOUT];
  const int8_t *w1_ = nullptr, *w2_ = nullptr, *w3_ = nullptr;
  float x_[KWS_NFEAT], a1_[KWS_MAXH], a2_[KWS_MAXH];
};

// ---------------------------------------------------------------------
// 1초 창을 0.25초마다 밀어 가며 판단하는 스트리밍 도우미
// ---------------------------------------------------------------------
class StreamWindow {
 public:
  StreamWindow() : filled_(0) { memset(buf_, 0, sizeof(buf_)); }
  void reset() { filled_ = 0; memset(buf_, 0, sizeof(buf_)); }
  // 0.25초(4000샘플) 조각을 뒤에 붙이고 앞쪽을 버린다
  void push(const int16_t* slice) {
    memmove(buf_, buf_ + KWS_SLICE, (size_t)(KWS_WINDOW - KWS_SLICE) * sizeof(int16_t));
    memcpy(buf_ + (KWS_WINDOW - KWS_SLICE), slice, (size_t)KWS_SLICE * sizeof(int16_t));
    if (filled_ < KWS_WINDOW) filled_ += KWS_SLICE;
  }
  bool ready() const { return filled_ >= KWS_WINDOW; }
  const int16_t* window() const { return buf_; }
 private:
  int16_t buf_[KWS_WINDOW];
  int filled_;
};

// ---------------------------------------------------------------------
// 앱에서 BLE 로 보낸 모델 조각을 모으는 수신기 (누락된 조각을 알려 다시 받을 수 있다)
//   조각 크기 64바이트 고정, 마지막 조각만 짧을 수 있다.
// ---------------------------------------------------------------------
// 메모리 확보: ESP32 에서는 PSRAM 이 켜져 있으면 PSRAM 을 먼저 쓰고, 없으면 일반 메모리를 쓴다
#ifdef ARDUINO
#include "esp_heap_caps.h"
static inline void* gmAlloc(size_t n) {
  void* p = heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = malloc(n);
  return p;
}
#else
static inline void* gmAlloc(size_t n) { return malloc(n); }
#endif

class ModelReceiver {
 public:
  static const int CHUNK = 64;
  static const size_t MAX_SIZE = 65536;

  ModelReceiver() : buf_(nullptr), got_(nullptr), size_(0), nChunks_(0) {}
  ~ModelReceiver() { abort(); }

  bool begin(size_t size) {
    abort();
    if (size < 64 || size > MAX_SIZE) return false;
    buf_ = (uint8_t*)gmAlloc(size);
    nChunks_ = (int)((size + CHUNK - 1) / CHUNK);
    got_ = (uint8_t*)calloc((size_t)nChunks_, 1);
    if (!buf_ || !got_) { abort(); return false; }
    size_ = size;
    return true;
  }
  bool active() const { return buf_ != nullptr; }
  size_t size() const { return size_; }

  bool put(int seq, const uint8_t* data, int len) {
    if (!buf_ || seq < 0 || seq >= nChunks_) return false;
    int expect = (seq == nChunks_ - 1) ? (int)(size_ - (size_t)seq * CHUNK) : CHUNK;
    if (len != expect) return false;
    memcpy(buf_ + (size_t)seq * CHUNK, data, (size_t)len);
    got_[seq] = 1;
    return true;
  }

  // 아직 못 받은 조각 번호를 최대 maxn 개 out 에 담고, 전체 누락 수를 돌려준다
  int missing(int* out, int maxn) const {
    int cnt = 0;
    for (int i = 0; i < nChunks_; i++) {
      if (!got_[i]) {
        if (cnt < maxn) out[cnt] = i;
        cnt++;
      }
    }
    return cnt;
  }

  // 완성된 버퍼를 넘겨준다(소유권 이전). 이후 수신기는 비어 있게 된다.
  uint8_t* release(size_t* n) {
    uint8_t* p = buf_;
    if (n) *n = size_;
    buf_ = nullptr; size_ = 0; nChunks_ = 0;
    if (got_) { free(got_); got_ = nullptr; }
    return p;
  }

  void abort() {
    if (buf_) free(buf_);
    if (got_) free(got_);
    buf_ = nullptr; got_ = nullptr; size_ = 0; nChunks_ = 0;
  }

 private:
  uint8_t* buf_; uint8_t* got_;
  size_t size_; int nChunks_;
};

// "0A1B" 같은 16진 문자열 -> 바이트. 잘못된 글자가 있으면 -1
static inline int hexDecode(const char* s, int nchars, uint8_t* out) {
  if (nchars & 1) return -1;
  for (int i = 0; i < nchars; i += 2) {
    int v = 0;
    for (int k = 0; k < 2; k++) {
      char c = s[i + k];
      int d;
      if (c >= '0' && c <= '9') d = c - '0';
      else if (c >= 'A' && c <= 'F') d = c - 'A' + 10;
      else if (c >= 'a' && c <= 'f') d = c - 'a' + 10;
      else return -1;
      v = (v << 4) | d;
    }
    out[i / 2] = (uint8_t)v;
  }
  return nchars / 2;
}

// ---------------------------------------------------------------------
// BLE 모델 전송 프로토콜 (앱 -> 구루미 명령 문자열, 구루미 -> 앱 응답 "GM:...")
//   MODEL_START:<바이트수>        -> GM:READY (또는 GM:ERR:size)
//   MODEL_DATA:<번호 4자리 16진><데이터 16진>   (조각 64바이트, 응답 없음)
//   MODEL_END                     -> 빠진 조각이 있으면 GM:MISS:<빠진 개수>:<번호,번호,...>
//                                    모두 받았으면 COMPLETE (저장/검증 후 .ino 가 GM:OK 또는 GM:ERR:... 응답)
// ---------------------------------------------------------------------
class ModelTransfer {
 public:
  enum Action { NONE = 0, REPLY = 1, COMPLETE = 2 };

  bool receiving() const { return rx_.active(); }
  void abort() { rx_.abort(); }

  // reply: 응답 문자열을 담을 버퍼. COMPLETE 이면 *buf 에 완성된 파일(소유권 이전), *size 에 크기
  Action handle(const char* cmd, char* reply, size_t replyMax, uint8_t** buf, size_t* size) {
    if (strncmp(cmd, "MODEL_START:", 12) == 0) {
      long n = atol(cmd + 12);
      if (n < 64 || n > (long)ModelReceiver::MAX_SIZE) snprintf(reply, replyMax, "GM:ERR:size");
      else if (rx_.begin((size_t)n)) snprintf(reply, replyMax, "GM:READY");
      else snprintf(reply, replyMax, "GM:ERR:mem");
      return REPLY;
    }
    if (strncmp(cmd, "MODEL_DATA:", 11) == 0) {
      if (!rx_.active()) return NONE;
      const char* p = cmd + 11;
      size_t len = strlen(p);
      if (len < 6) return NONE;
      uint8_t seqb[2];
      if (hexDecode(p, 4, seqb) != 2) return NONE;
      int seq = (seqb[0] << 8) | seqb[1];
      uint8_t tmp[ModelReceiver::CHUNK];
      if (len - 4 > 2 * (size_t)ModelReceiver::CHUNK) return NONE;
      int n = hexDecode(p + 4, (int)(len - 4), tmp);
      if (n > 0) rx_.put(seq, tmp, n);
      return NONE;
    }
    if (strcmp(cmd, "MODEL_END") == 0) {
      if (!rx_.active()) { snprintf(reply, replyMax, "GM:ERR:nostart"); return REPLY; }
      int miss[40];
      int total = rx_.missing(miss, 40);
      if (total > 0) {
        int o = snprintf(reply, replyMax, "GM:MISS:%d:", total);
        for (int i = 0; i < total && i < 40 && o > 0 && (size_t)o < replyMax - 8; i++)
          o += snprintf(reply + o, replyMax - (size_t)o, i ? ",%d" : "%d", miss[i]);
        return REPLY;
      }
      *buf = rx_.release(size);
      return COMPLETE;
    }
    return NONE;
  }

 private:
  ModelReceiver rx_;
};

}  // namespace gurumi
