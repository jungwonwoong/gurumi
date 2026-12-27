// =====================================================================
// 구루미 펌웨어  (BLE 음성 수집 + 앱에서 학습한 "구루미" 모델을 받아 스스로 알아듣기)
//
//  - 외부 AI 라이브러리가 필요 없다. (gurumi_kws.h = MFCC + 작은 신경망, 이 폴더에 함께 있어야 함)
//  - 앱의 [머신러닝] 화면에서 학습 -> BLE 로 모델(gurumi_model.bin)을 받아 플래시(SPIFFS)에 저장
//  - 모델이 없으면 "구루미" 인식은 쉬고, 음성 수집·주행 등 다른 기능은 그대로 동작한다.
//  - 보드 설정: Tools > Partition Scheme 에서 SPIFFS 가 있는 항목(기본값 포함)을 선택
// =====================================================================
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "freertos/semphr.h"
#include "freertos/stream_buffer.h"
#include "esp_timer.h"
#include "gurumi_audio_match.h"        // 수집/추론이 함께 쓰는 마이크 앞단 처리
#include <new>
#include "gurumi_kws.h"                // MFCC + 신경망 + 모델 수신

#include <Wire.h>
#include <Adafruit_GFX.h>
#include <Adafruit_SSD1306.h>
#include <Adafruit_MPU6050.h>
#include <Adafruit_Sensor.h>
#include <math.h>
#include <WiFi.h>
#include <WebServer.h>
#include "gurumi_cam.h"             // 카메라는 별도 파일 (sensor_t 이름 충돌 방지)
#include <SPIFFS.h>
#include "pitches.h"

// Seeed Studio 공식 오디오 라이브러리
#include <ESP_I2S.h>

I2SClass I2S;

// XIAO ESP32-S3 D0 핀 지정
const int SPKR = D7;

enum SoundType {
    HAPPY,
    CUTE,
    SAD,
    SURPRISED,
    UH_OH,
    CUDDLY,
    SLEEPY,
    CONFUSED
};

#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>

#define SERVICE_UUID        "4fafc201-1fb5-459e-8fcc-c5c9c331914b"
#define CHARACTERISTIC_UUID "beb5483e-36e1-4688-b7f5-ea07361b26a8"
#define AUDIO_CHAR_UUID     "beb5483f-36e1-4688-b7f5-ea07361b26a8"

// 구루미마다 다르게 정하세요. (8글자 이내, 앱 규칙: G001~G999 / Gurumi... / G-숫자)
#define GURUMI_BLE_NAME     "G000"
// 눈(카메라)을 켤 때 구루미가 만드는 Wi-Fi.  이름 = 블루투스 이름 + "-EYE"  (예: G001-EYE)
#define GURUMI_EYE_SSID     GURUMI_BLE_NAME "-EYE"
#define GURUMI_EYE_PASS     "gurumi1234"   // 8글자 이상

#define OLED_SDA 5
#define OLED_SCL 6
#define SCREEN_WIDTH 128
#define SCREEN_HEIGHT 64
#define OLED_ADDRESS 0x3C

// 모터 드라이버 IN1 은 D0(GPIO1)에서 GPIO43(D6/TX)으로 옮겼다. D0 에는 라이트(LED)를 연결함.
//  ※ GPIO43 은 원래 시리얼 TX 핀이다. Tools > USB CDC On Boot 를 "Enabled" 로 두어야
//    시리얼 출력이 USB 로 나가고 이 핀이 모터 전용이 된다. (Disabled 면 시리얼 글자 때문에 모터가 떨림)
#define MOTOR_A1 43
#define MOTOR_A2 2
#define MOTOR_B1 3
#define MOTOR_B2 4
const unsigned long DEADMAN_MS  = 150;  // 주행 중 이 시간 동안 F/B 신호가 없으면 자동 정지 (앱은 40ms 마다 보냄 -> 3번 연속 빠지면 정지)

// =====================================================
// [주행 정지 처리]
//  - 정지(S) 신호는 BLE 수신 즉시(loop 를 기다리지 않고) 모터를 끈다.
//  - S 보다 먼저 와서 아직 처리 안 된(밀려 있던) F/B/P 명령은 버린다. (세대 번호로 구분)
//  - "터치"(P:) 시간과 "누르고 있기" 안전 정지(DEADMAN)는 하드웨어 타이머가 처리한다.
//    => loop() 가 효과음·화면 갱신으로 잠깐 멈춰도 정지가 늦어지지 않는다.
// =====================================================
volatile bool motorActive = false;           // "누르고 있기" 주행 중
volatile bool motorsRunning = false;         // 어떤 방식이든 모터가 돌고 있음 (충격 감지 오작동 방지용)
volatile unsigned long motorQuietUntil = 0;  // 모터 멈춘 직후 잠깐은 충격 감지 안 함
float battMv = 0;                            // 걸러진 배터리 전압 (mV), 0 = 아직 모름 (배터리 부분 참고)
int battPct = -1;                            // 배터리 0~100 %, -1 = 아직 모름
bool oledOk = false;                         // OLED 가 켜져 있음 (OLED 지키기 참고)
int battRawMv = 0;                           // 걸러지기 전 배터리 전압 (mV) - 표시가 안 나올 때 원인 찾기용
bool battBolt = false;                       // 번개 표시: 충전 중이거나(전압이 꾸준히 오름) 배터리가 충분함(4.1V 이상)
volatile uint32_t rxCmdGen = 0;              // BLE 로 받은 명령 순번
volatile uint32_t stopCmdGen = 0;            // 마지막 정지 신호의 순번
uint32_t currentCmdGen = 0;                  // 지금 loop 에서 처리 중인 명령의 순번
SemaphoreHandle_t motorMutex = nullptr;

void setMotorA(int speed);
void setMotorB(int speed);
void controlMotors(String cmd);
void sound(SoundType song);

// =====================================================
// [G-세팅]  앱의 G-세팅 화면에서 바꾸는 값들. 플래시(NVS)에 저장되어 껐다 켜도 유지된다.
//  BLE 명령:  GSET?                 -> GM:GS:키=값,... (설정 + 현재 상태)
//             GSET:키=값[,키=값...]  -> 설정 변경 후 GM:GS:... 로 응답
//             GTEST:BZ              -> 부저 테스트 소리
//  키: gy=자이로(0/1) bz=부저(0/1) mc=마이크(0/1, 끄면 음성 수집 녹음도 안 됨) kw="구루미" 판별(0/1)
//      fs=얼굴 종류(0=기본 1=눈만 2=눈썹 3=내가 그린 얼굴) es=눈 크기(24~44) pp=눈알 크기(3~10)
//      eg=눈 사이 간격(46~76) bl=깜빡임(0/1) mo=입(0=웃음 1=일자 2=동그라미) bw=눈썹(0=기본 1=화남 2=걱정)
//      lb=라이트 밝기(1~100 %)
//  상태(응답에만 있음): lo=라이트 켜짐(0/1) mf=내가 그린 얼굴 있음(0/1)
//  상태(응답에만 있음): bv=배터리 전압(mV, 0=모름) bp=배터리(%, -1=모름) ba=걸러지기 전 전압(mV, 원인 찾기용) bc=번개 표시(1)
//  상태(응답에만 있음): hg=자이로 센서 있음 hm=마이크 있음 md=음성 모델 있음 p/r=기울기(도) k=구루미 확률(%)
// =====================================================
#include <Preferences.h>
struct GSettings {
  bool gyro = true, buzzer = true, mic = true, kws = true;
  int face = 0, eye = 38, pupil = 7, gap = 60, blink = 1, mouth = 0, brow = 0;
  int light = 60;                   // lb = 라이트 밝기 (1~100 %)
};
GSettings gs;
Preferences gsPrefs;
bool gsDirty = false;               // 바뀐 값이 있으면 잠시 뒤 한 번에 저장 (슬라이더를 끄는 동안 플래시를 계속 쓰지 않도록)
unsigned long gsDirtyAt = 0;

// =====================================================
// [내가 그린 얼굴]  (fs=3)  활동지에 그린 기쁨·놀람·졸림 얼굴 3장 (각 128x64, 1024바이트)
//   gurumi_oled_design 페이지에서 만들고, 앱 G-세팅 -> 얼굴 표정 [가져오기] 로 보낸다.
//   BLE 명령 (줄 서지 않고 받는 즉시 처리):
//     FACE:BEGIN            받기 시작 (받은 조각 기록을 비움)
//     FACE:<k>:<n>:<hex128> 얼굴 k(0=기쁨 1=놀람 2=졸림)의 n번째 조각(0~15, 64바이트)
//     FACE:SAVE             다 받았으면 적용(fs=3)하고 플래시에 저장 -> GM:FACE:OK
//                           빠진 조각이 있으면 -> GM:FACE:ERR:<빠진 개수> (앱이 다시 보냄)
//   보이는 규칙: 평소 = 기쁨(눈 깜빡임은 자동으로 만든 감은 눈 그림),  부딪히거나 흔들리면 = 놀람,  30초 동안 가만히 있으면 = 졸림
//              기울이면 얼굴이 조금 따라 움직인다
// =====================================================
static uint8_t myFaces[3][1024];
static uint8_t myFacesBuf[3][1024];
static volatile uint64_t myFacesGot = 0;     // 받은 조각 (48비트)
bool myFacesValid = false;
static uint8_t myBlink[1024];                // 기쁨 얼굴의 눈 감은 그림 (깜빡임용, 자동으로 만든다)

// 기쁨 얼굴에서 "눈"을 찾아 감은 눈(가로 선)으로 바꾼 그림을 만든다
//  2x2 픽셀을 한 칸으로 묶은 64x32 칸에서 이어진 덩어리를 찾고,
//  위쪽(가운데 줄이 36픽셀보다 위)에 있고 높이가 4픽셀 이상인 것 = 눈
//  -> 그 덩어리를 지우고 가운데 줄에 3픽셀 굵기 가로선만 남김 (입은 아래쪽이라 그대로)
//  ※ 작업 메모리는 약 6KB 로 작게 (내부 메모리가 모자라 재부팅되거나 계산을 못 하는 일이 없게)
#define BLINK_GW 64
#define BLINK_GH 32
#define BLINK_MAX_COMP 250
static uint8_t blinkLab[BLINK_GW * BLINK_GH];
static uint16_t blinkStk[BLINK_GW * BLINK_GH];
static int makeBlinkFace() {
  const uint8_t *f = myFaces[0];
  memcpy(myBlink, f, sizeof(myBlink));
  auto px = [&](int x, int y) { return (f[y * 16 + (x >> 3)] >> (7 - (x & 7))) & 1; };
  auto cellOn = [&](int cx, int cy) {
    int x = cx * 2, y = cy * 2;
    return px(x, y) | px(x + 1, y) | px(x, y + 1) | px(x + 1, y + 1);
  };
  memset(blinkLab, 0, sizeof(blinkLab));
  uint8_t mnr[BLINK_MAX_COMP + 1], mxr[BLINK_MAX_COMP + 1], mnc[BLINK_MAX_COMP + 1], mxc[BLINK_MAX_COMP + 1];
  int n = 0;
  for (int cy = 0; cy < BLINK_GH; cy++) for (int cx = 0; cx < BLINK_GW; cx++) {
    int i = cy * BLINK_GW + cx;
    if (blinkLab[i] || n >= BLINK_MAX_COMP || !cellOn(cx, cy)) continue;
    int id = ++n, sp = 0;
    mnr[id] = mxr[id] = cy; mnc[id] = mxc[id] = cx;
    blinkLab[i] = id; blinkStk[sp++] = i;
    while (sp) {
      int p = blinkStk[--sp], py = p / BLINK_GW, pxx = p % BLINK_GW;
      if (py < mnr[id]) mnr[id] = py;
      if (py > mxr[id]) mxr[id] = py;
      if (pxx < mnc[id]) mnc[id] = pxx;
      if (pxx > mxc[id]) mxc[id] = pxx;
      for (int dy = -1; dy <= 1; dy++) for (int dx = -1; dx <= 1; dx++) {
        int qy = py + dy, qx = pxx + dx;
        if (qy < 0 || qy >= BLINK_GH || qx < 0 || qx >= BLINK_GW) continue;
        int q = qy * BLINK_GW + qx;
        if (blinkLab[q] || !cellOn(qx, qy)) continue;
        blinkLab[q] = id; blinkStk[sp++] = q;
      }
    }
  }
  int eyes = 0;
  for (int id = 1; id <= n; id++) {
    int top = mnr[id] * 2, bot = mxr[id] * 2 + 1;              // 픽셀 단위
    int left = mnc[id] * 2, right = mxc[id] * 2 + 1;
    int mid = (top + bot) / 2;
    if (mid >= 36 || bot - top < 3) continue;                  // 입이거나 이미 가는 선이면 그대로
    eyes++;
    for (int y = top; y <= bot; y++) for (int x = left; x <= right; x++)
      if (blinkLab[(y >> 1) * BLINK_GW + (x >> 1)] == id) myBlink[y * 16 + (x >> 3)] &= ~(0x80 >> (x & 7));
    for (int y = max(0, mid - 1); y <= min(63, mid + 1); y++) for (int x = left; x <= right; x++)
      myBlink[y * 16 + (x >> 3)] |= 0x80 >> (x & 7);
  }
  Serial.printf("[FACE] 깜빡임 그림: 덩어리 %d개 중 눈 %d개\n", n, eyes);
  return eyes;
}
volatile bool myFacesDirty = false;          // 플래시에 저장할 것이 있음
volatile unsigned long lastActivityAt = 0;   // 마지막으로 움직이거나 명령을 받은 시각 (졸림 얼굴용)
#define MY_FACE_SLEEPY_MS 30000UL

// =====================================================
// [구루미 라이트]  D0(GPIO1) 에 LED.  BLE 명령 (줄 서지 않고 받는 즉시 적용):
//   LIGHT:ON        저장된 밝기(lb)로 켜기        LIGHT:OFF       끄기
//   LIGHT:<1~100>   그 밝기로 켜기
//   LIGHT:P:<1~100> 미리보기 (G-세팅 슬라이더를 누르고 있는 동안)
//   LIGHT:PEND      미리보기 끝 -> 원래 상태(켜짐/꺼짐)로 되돌림
// =====================================================
#define LIGHT_PIN D0
volatile bool lightOn = false;      // LIGHT:ON 등으로 켠 상태
volatile int  lightLevel = 0;       // 켤 때 밝기 (%)
volatile bool lightPreview = false; // 슬라이더 미리보기 중

// 밝기 % -> PWM (사람 눈에 고르게 밝아지도록 제곱 곡선)
static void lightWrite(int pct) {
  pct = constrain(pct, 0, 100);
  int pwm = (pct * pct * 255) / 10000;
  if (pct > 0 && pwm < 1) pwm = 1;
  analogWrite(LIGHT_PIN, pwm);
}

static void lightRestore() {        // 미리보기가 아닐 때의 원래 상태로
  lightWrite(lightOn ? lightLevel : 0);
}

// "LIGHT:..." 처리. 처리했으면 true
static bool handleLightCmd(const char *c) {
  if (strncmp(c, "LIGHT:", 6) != 0) return false;
  const char *a = c + 6;
  if (!strcmp(a, "ON"))        { lightOn = true;  lightLevel = gs.light; if (!lightPreview) lightRestore(); }
  else if (!strcmp(a, "OFF"))  { lightOn = false; if (!lightPreview) lightRestore(); }
  else if (!strcmp(a, "PEND")) { lightPreview = false; lightRestore(); }
  else if (!strncmp(a, "P:", 2)) { lightPreview = true; lightWrite(atoi(a + 2)); }
  else {
    int v = atoi(a);
    if (v > 0) { lightOn = true; lightLevel = constrain(v, 1, 100); }
    else lightOn = false;
    if (!lightPreview) lightRestore();
  }
  return true;
}

// [모터 세기]
//  MOTOR_SLOW_DECAY 1 : DRV8833 "slow decay" PWM. 꺼지는 순간마다 브레이크가 걸리는 방식이라
//                      세기와 실제 빠르기가 거의 비례하고, 낮은 세기에서도 힘이 남는다. (미세 조향·미세 이동에 유리)
//                   0 : 예전 방식 "fast decay" (세기가 낮으면 힘이 확 빠져서 갑자기 멈추는 구간이 생김)
#define MOTOR_SLOW_DECAY 1
#define MOTOR_MIN_PWM    70   // 0이 아닌 속도는 이 세기부터 시작 (0~255). 속도 1~2에서 안 움직이면 올리고, 너무 빠르면 내리세요

// 속도 % (-100~100) -> 모터 세기 (-255~255)
static int percentToPwm(int p) {
  if (p > 100) p = 100;
  if (p < -100) p = -100;
  if (p == 0) return 0;
  int mag = MOTOR_MIN_PWM + (255 - MOTOR_MIN_PWM) * abs(p) / 100;
  return (p > 0) ? mag : -mag;
}

#define PULSE_MIN_MS 20
#define PULSE_MAX_MS 1000
esp_timer_handle_t driveTimer = nullptr;     // 이 타이머가 울리면 모터 정지 (터치 시간 / 안전 정지 겸용)

static void motorLock()   { if (motorMutex) xSemaphoreTake(motorMutex, portMAX_DELAY); }
static void motorUnlock() { if (motorMutex) xSemaphoreGive(motorMutex); }

void cancelDriveTimer() {
  if (driveTimer != nullptr) esp_timer_stop(driveTimer);
}

void armDriveTimer(unsigned long ms) {
  if (driveTimer == nullptr) return;
  esp_timer_stop(driveTimer);
  esp_timer_start_once(driveTimer, (uint64_t)ms * 1000ULL);
}

// [정지 방식]  모터 드라이버 DRV8833
//  - 두 입력 핀이 모두 LOW  = 풀어놓기(coast): 바퀴가 관성으로 조금 더 굴러간다
//  - 두 입력 핀이 모두 HIGH = 브레이크(brake): 모터 양 끝을 이어서 바로 멈춘다 (멈춰 있는 동안 전기를 쓰지 않음)
//  1 = 정지할 때 브레이크 (햄스터봇처럼 딱 멈춤),  0 = 예전처럼 풀어놓기
#define MOTOR_BRAKE_ON_STOP 1

static void brakeMotors() {
  analogWrite(MOTOR_A1, 255); analogWrite(MOTOR_A2, 255);
  analogWrite(MOTOR_B1, 255); analogWrite(MOTOR_B2, 255);
}

// 잠금 없이 모터를 끈다 (이미 motorLock 을 잡은 곳에서 사용)
static void motorsOffUnlocked() {
  cancelDriveTimer();
#if MOTOR_BRAKE_ON_STOP
  brakeMotors();
#else
  setMotorA(0);
  setMotorB(0);
#endif
  motorActive = false;
  motorsRunning = false;
  motorQuietUntil = millis() + 400;
}

static void onDriveTimer(void *arg) {   // 하드웨어 타이머: 정해진 시간이 지나면 정지
  motorLock();
  motorsOffUnlocked();
  motorUnlock();
}

void stopMotors() {
  motorLock();
  motorsOffUnlocked();
  motorUnlock();
}

Adafruit_SSD1306 display(SCREEN_WIDTH, SCREEN_HEIGHT, &Wire, -1);
void oledFastRefresh();   // 아래에 있음 (폰 카메라로 찍을 때 울렁거림 줄이기)
Adafruit_MPU6050 mpu;

// =====================================================
// [블록 코딩: 칸 가기 / 돌기]  구루미가 자이로(MPU6050)로 방향을 재면서 스스로 움직인다
//  폰의 블록 실행기(gurumi_blockly_phone.html)가 보낸다. 줄(큐)에 차례로 세워 하나씩 한다.
//   MV:<번호>,<1|-1>,<ms>,<세기%>          ms 동안 곧게 가기 (1 앞 / -1 뒤, 자이로로 방향 유지)
//   TN:<번호>,<각도>,<세기%>,<예비ms>      제자리 돌기 (+ 왼쪽, - 오른쪽). 자이로가 없으면 예비ms 동안 돌기
//  하나 끝날 때마다 GM:DONE:<번호> 를 앱에 알린다.
//  S,0(멈춤) / BLE 끊김이 오면 하던 것과 줄에 선 것을 모두 버리고 바로 선다.
//  연달아 돌기·가기를 하면 "계획 방향"을 이어서 쓰므로 오차가 쌓이지 않는다 (시뮬레이션과 같음).
// =====================================================
#define YAW_INVERT          0     // 왼쪽 돌기를 오른쪽으로 잘못 재면 1 (보통은 스스로 알아채서 바꿈)
#define STEP_HEADING_KP     2.5f  // 곧게 갈 때 방향이 1도 틀어지면 바퀴 차이를 몇 % 줄지
#define STEP_HEADING_MAX    15    // 방향 바로잡기 최대 바퀴 차이 (%)
#define STEP_TURN_SLOW_DEG  25.0f // 남은 각도가 이보다 작으면 천천히
#define STEP_TURN_MIN_PCT   30    // 천천히 돌 때·바로잡을 때 세기 (%). 바퀴가 안 돌면 올리세요
#define STEP_TURN_TOL_DEG   3.0f  // 다 돈 뒤 이보다 많이 어긋나면 바로잡음
#define STEP_TURN_MAX_MS    5000  // 안전: 한 번 돌기 최대 시간
#define STEP_MOVE_MAX_MS    15000 // 안전: 한 번 가기 최대 시간
#define STEP_SETTLE_MS      250   // 멈춘 뒤 자리 잡을 때까지
#define STEP_WATCHDOG_MS    300   // loop 가 이 시간 넘게 멈추면(효과음 등) 바퀴를 세운다
#define STEP_QUEUE          6

float yawDeg = 0, yawRateDps = 0, gyroBiasZ = 0;   // 방향(도, 왼쪽으로 돌면 +), 도는 빠르기(도/초)
int yawSign = YAW_INVERT ? -1 : 1;
unsigned long lastYawUs = 0;
// 장애물 피해 가기: 앱이 YAW:ON 을 보내면 3초 동안 방향(자이로)을 50ms 마다 알려 준다 (GM:YAW:<0.1도 단위>)
#define YAW_STREAM_MS       50
#define YAW_STREAM_HOLD_MS  3000
unsigned long yawStreamUntil = 0, lastYawSent = 0;

struct GStep { uint8_t kind; int id; int a, b, c; uint32_t gen; };   // kind 1 = 가기, 2 = 돌기
GStep stepQ[STEP_QUEUE];
int stepQHead = 0, stepQCount = 0;
GStep stepCur;
volatile bool stepActive = false;
volatile uint32_t stepCancelGen = 0;   // 이 순번보다 먼저 받은 칸 가기·돌기는 버림
volatile bool planValid = false;       // 계획 방향(planYaw)을 이어서 쓸 수 있는지
float planYaw = 0;
int stepPhase = 0, stepFixes = 0, stepFixDir = 0;
unsigned long stepStartAt = 0, stepPhaseAt = 0;
float stepTarget = 0, stepStartYaw = 0;
bool stepGyro = false;

// =====================================================
// [OLED 그림]  폰이 이모지를 128x64 흑백 그림으로 바꿔서 보낸다 (줄 서지 않고 바로 받음)
//   IMG:<0~15>:<16진수 128글자>   한 조각 = 4줄(64바이트). Adafruit drawBitmap 형식(가로 줄, 왼쪽이 높은 비트)
//   IMG:ON   모은 그림을 보여 주기 (IMG:OFF 할 때까지)       IMG:OFF  원래 얼굴로
// =====================================================
static uint8_t oledImgBuf[1024];
static uint8_t oledImg[1024];
volatile bool oledImgOn = false;

float pitchDeg = 0, rollDeg = 0, accelMagnitude = 9.81;
bool mpuReady = false, shockDetected = false;
unsigned long shockUntil = 0, lastShockTime = 0, lastFrame = 0, nextBlink = 0, blinkStart = 0;
bool blinking = false;
int pupilX = 0, pupilY = 0;

const float SHOCK_THRESHOLD = 5.0;
const unsigned long SHOCK_DURATION = 900;
const unsigned long SHOCK_COOLDOWN = 1200;

struct CommandPacket {
    char cmd[256];
    uint32_t gen;      // 받은 순번 (정지 신호보다 먼저 온 주행 명령을 걸러내는 데 사용)
};

QueueHandle_t commandQueue = nullptr;
bool deviceConnected = false;
// [연결 표시] 앱과 블루투스로 연결되면 OLED 에 잠깐 "연결됨" 그림(+ 소리), 연결 중에는 오른쪽 위에 작은 블루투스 표시
volatile unsigned long bleLinkShowUntil = 0;   // 이 시각까지 연결됨/끊김 그림
volatile bool bleLinkShowOn = false;           // true = 연결됨 그림, false = 끊김 그림
volatile bool bleLinkSoundPending = false;     // 연결됨 소리 (loop 에서 냄)

// BLE 오디오 특성 포인터
BLECharacteristic *pAudioCharacteristic = nullptr;

// 스마트폰에서 받은 텍스트 및 녹음 상태 OLED 관리
String overlayText = "";
unsigned long overlayUntil = 0;
const unsigned long OVERLAY_MS = 2500;   // 일반 텍스트 표시 시간
bool visionActive = false;              // 비전(카메라) 모드 켜짐 여부 (아래 비전 블록에서도 사용)
bool isRecordingMode = false;            // 녹음 전용 상태 플래그

// BLE 로 들어오는 AI 모델 수신기 (조각 모음 + 누락 재전송)
gurumi::ModelTransfer modelTransfer;

bool isI2sPdmReady = false;

// =====================================================
// [BLE 음성 수집]
//  16kHz/16bit PCM -> (공용 앞단) DC 제거 + 4배 증폭 + 4bit IMA-ADPCM
//  패킷 = [seq 2바이트 Big-Endian] + [ADPCM 234바이트] = 236바이트 (앱 MTU 247 필요)
//  첫 번째 샘플이 상위 4비트, 두 번째 샘플이 하위 4비트
//  ※ 이 규격을 바꾸면 앱(MainActivity.kt)의 디코더도 함께 바꿔야 한다.
// =====================================================
#define BLE_PCM_SAMPLES_PER_CHUNK 468
#define BLE_ADPCM_PAYLOAD_SIZE    234
#define BLE_PACKET_HEADER_SIZE    2
#define BLE_PACKET_TOTAL_SIZE     (BLE_PACKET_HEADER_SIZE + BLE_ADPCM_PAYLOAD_SIZE)

uint16_t bleGlobalSeqNum = 0;
uint32_t bleTotalSentPackets = 0;
GurumiMicFrontEnd recFrontEnd;          // 녹음 전용 (추론용과 필터 상태를 따로 둔다)

// 녹음 시작 시 BLE 오디오 상태 초기화
void resetBleAudioState() {
    bleGlobalSeqNum = 0;
    bleTotalSentPackets = 0;
    recFrontEnd.reset();
}

// 녹음 모드: 마이크 468샘플 -> ADPCM 234바이트 -> BLE Notify 1패킷
void processBleAudioRecording() {
    int16_t pcmBuffer[BLE_PCM_SAMPLES_PER_CHUNK];
    size_t bytesRead = I2S.readBytes((char *)pcmBuffer, sizeof(pcmBuffer));
    if (bytesRead != sizeof(pcmBuffer)) return;
    if (!deviceConnected || pAudioCharacteristic == nullptr) return;

    uint8_t txBuffer[BLE_PACKET_TOTAL_SIZE];
    txBuffer[0] = (bleGlobalSeqNum >> 8) & 0xFF;   // Big-Endian
    txBuffer[1] = bleGlobalSeqNum & 0xFF;
    for (size_t i = 0; i < BLE_PCM_SAMPLES_PER_CHUNK; i += 2) {
        uint8_t high = recFrontEnd.encode(pcmBuffer[i]);
        uint8_t low  = recFrontEnd.encode(pcmBuffer[i + 1]);
        txBuffer[BLE_PACKET_HEADER_SIZE + i / 2] = (high << 4) | (low & 0x0F);
    }
    bleGlobalSeqNum++;

    pAudioCharacteristic->setValue(txBuffer, BLE_PACKET_TOTAL_SIZE);
    pAudioCharacteristic->notify();
    bleTotalSentPackets++;

    if (bleTotalSentPackets % 34 == 0) {
        Serial.printf("[BLE TX] 송신 패킷 수: %u개 (최신 Seq: %u)\n", bleTotalSentPackets, (unsigned)(bleGlobalSeqNum - 1));
    }
    delay(1);
}

// =====================================================
// [구루미 음성 인식 (KWS)]  앱에서 학습해 보낸 모델을 ESP32 안에서 직접 실행
//  - 마이크 -> (수집 때와 똑같은 앞단 처리) -> 0.25초 조각 -> 1초 창 MFCC -> 신경망
//  - 클래스: gurumi / noise / unknown (모델 파일 안의 0번이 gurumi)
//  - 마이크 읽기(core 1, 높은 우선순위)와 추론(core 0, 낮은 우선순위)을 따로 돌려서
//    BLE/모터/OLED 가 느려도 소리가 끊기지 않고, 추론이 다른 기능을 방해하지 않는다.
// =====================================================
#define MODEL_PATH            "/gurumi_model.bin"
#define KWS_THRESHOLD_OVERRIDE 0.0f   // 0 = 모델 파일에 들어 있는 반응 기준(앱이 학습 때 계산) 사용, 0보다 크면 이 값 사용
#define KWS_HITS_REQUIRED     2       // 연속 몇 번(0.25초 간격) 기준을 넘어야 반응할지 (1 = 더 민감, 3 = 더 엄격)
#define KWS_COOLDOWN_MS       2500    // 한 번 반응한 뒤 다시 반응하기까지 쉬는 시간
#define KWS_DEBUG             1       // 1 = 시리얼에 확률 출력 (반응이 이상할 때 확인)

volatile bool kwsHeard = false;               // 추론 태스크 -> loop() 로 "들었다" 신호
volatile float kwsLastProb = 0.0f;
volatile unsigned long kwsMuteUntil = 0;      // 이 시각까지는 반응하지 않음 (효과음/녹음 직후)
volatile unsigned long kwsAppMuteUntil = 0;   // 앱이 KWM:ms 로 멈춰 달라고 한 시각까지 (폰 음성 명령을 듣는 동안)
volatile bool kwsResetRequested = false;      // 녹음 등으로 소리가 끊겼다 이어질 때 창 초기화
bool spiffsReady = false;

// 큰 버퍼들은 내부 메모리(약 300KB, Wi-Fi/BLE 가 같이 씀) 대신 PSRAM 에 둔다
static gurumi::MfccEngine *kwsMfcc = nullptr;
static gurumi::StreamWindow *kwsWindow = nullptr;   // 최근 1초 소리 (32KB)
static StaticStreamBuffer_t kwsStreamStruct;
static GurumiMicFrontEnd kwsFrontEnd;         // 추론용 앞단 (수집 때와 같은 코드)
static gurumi::Model *kwsModel = nullptr;     // 현재 모델 (없으면 nullptr)
static SemaphoreHandle_t kwsModelMutex = nullptr;
static StreamBufferHandle_t kwsStream = nullptr;
static float kwsFeat[gurumi::KWS_NFEAT];
static int16_t kwsSlice[gurumi::KWS_SLICE];

// 앱으로 상태 문자열("GM:...")을 BLE 알림으로 보낸다 (오디오 알림 특성을 같이 쓴다)
static void notifyStatus(const char *s) {
  Serial.printf("[BLE AI] 응답: %s\n", s);
  if (!deviceConnected || pAudioCharacteristic == nullptr) return;
  pAudioCharacteristic->setValue((uint8_t *)s, strlen(s));
  pAudioCharacteristic->notify();
}

// 새 모델로 교체 (추론 중이면 끝난 뒤에 교체). 이전 모델은 여기서 정리한다.
static void kwsInstallModel(gurumi::Model *m) {
  if (kwsModelMutex == nullptr) kwsModelMutex = xSemaphoreCreateMutex();
  xSemaphoreTake(kwsModelMutex, portMAX_DELAY);
  gurumi::Model *old = kwsModel;
  kwsModel = m;
  kwsResetRequested = true;
  xSemaphoreGive(kwsModelMutex);
  delete old;
}

// 플래시(SPIFFS)에 저장된 모델 읽기
static void loadModelFromSpiffs() {
  if (!spiffsReady || !SPIFFS.exists(MODEL_PATH)) {
    Serial.println("[KWS] 저장된 모델이 없습니다. 앱 [머신러닝] 화면에서 학습 후 배포해 주세요.");
    return;
  }
  File f = SPIFFS.open(MODEL_PATH, "r");
  if (!f) return;
  size_t n = f.size();
  if (n < 64 || n > gurumi::ModelReceiver::MAX_SIZE) { f.close(); return; }
  uint8_t *buf = (uint8_t *)gurumi::gmAlloc(n);
  if (buf == nullptr) { f.close(); Serial.println("[KWS] 모델을 올릴 메모리가 부족합니다."); return; }
  size_t got = f.read(buf, n);
  f.close();
  gurumi::Model *m = new gurumi::Model();
  const char *why = nullptr;
  if (got != n || !m->load(buf, n, &why)) {     // load() 는 실패해도 buf 를 정리해 준다
    if (got != n) free(buf);
    Serial.printf("[KWS] 저장된 모델이 올바르지 않아 사용하지 않습니다 (%s)\n", why ? why : "read");
    delete m;
    return;
  }
  Serial.printf("[KWS] 모델 로드 완료: %u바이트, 반응 기준 %.2f\n", (unsigned)n, m->threshold());
  kwsInstallModel(m);
}

// 앱에서 모델 전송이 끝났을 때: 검사 -> 저장 -> 적용 -> 앱에 결과 알림
static void onModelReceived(uint8_t *buf, size_t sz) {
  const char *why = nullptr;
  gurumi::Model *m = new gurumi::Model();
  if (!m->load(buf, sz, &why)) {
    char r[40];
    snprintf(r, sizeof(r), "GM:ERR:%s", why ? why : "load");
    delete m;
    notifyStatus(r);
    overlayText = "AI Model Error";
    overlayUntil = millis() + 2500;
    sound(SAD);
    return;
  }
  bool saved = false;
  if (spiffsReady) {
    SPIFFS.remove(MODEL_PATH);
    File f = SPIFFS.open(MODEL_PATH, FILE_WRITE);
    if (f) {
      size_t w = f.write(m->data(), m->size());
      f.close();
      saved = (w == m->size());
    }
  }
  if (!saved) {
    delete m;
    notifyStatus("GM:ERR:save");
    overlayText = "AI Save Error";
    overlayUntil = millis() + 2500;
    sound(SAD);
    return;
  }
  Serial.printf("[KWS] 새 모델 적용: %u바이트, 반응 기준 %.2f\n", (unsigned)m->size(), m->threshold());
  kwsInstallModel(m);
  notifyStatus("GM:OK");                         // 효과음(블로킹)보다 먼저 앱에 알린다
  overlayText = "AI Model OK!";
  overlayUntil = millis() + 2500;
  sound(HAPPY);
}

static void kwsTask(void *arg) {
  int hits = 0;
  unsigned long lastHeard = 0, lastPrint = 0;
  for (;;) {
    size_t got = 0;
    uint8_t *dst = (uint8_t *)kwsSlice;
    while (got < sizeof(kwsSlice)) {
      got += xStreamBufferReceive(kwsStream, dst + got, sizeof(kwsSlice) - got, pdMS_TO_TICKS(500));
    }
    if (kwsResetRequested) {            // 녹음 등으로 소리가 끊겼다 이어진 경우, 또는 새 모델이 적용된 경우
      kwsResetRequested = false;
      kwsWindow->reset();
      hits = 0;
    }
    kwsWindow->push(kwsSlice);
    if (!kwsWindow->ready()) continue;

    float probs[gurumi::KWS_MAXOUT];
    float thr = 0.85f;
    bool have = false;
    xSemaphoreTake(kwsModelMutex, portMAX_DELAY);
    if (kwsModel != nullptr && kwsModel->valid()) {
      kwsMfcc->compute(kwsWindow->window(), kwsFeat);
      kwsModel->predict(kwsFeat, probs);
      thr = kwsModel->threshold();
      have = true;
    }
    xSemaphoreGive(kwsModelMutex);
    if (!have) continue;
    if (KWS_THRESHOLD_OVERRIDE > 0.0f) thr = KWS_THRESHOLD_OVERRIDE;

    float p = probs[0];                 // 0번 = gurumi
    kwsLastProb = p;
#if KWS_DEBUG
    if (millis() - lastPrint >= 500 || p >= 0.5f) {
      lastPrint = millis();
      Serial.printf("[KWS] gurumi=%.2f noise=%.2f unknown=%.2f (기준 %.2f)\n", probs[0], probs[1], probs[2], thr);
    }
#endif
    hits = (p >= thr) ? hits + 1 : 0;
    unsigned long now = millis();
    if (hits >= KWS_HITS_REQUIRED && now > kwsMuteUntil && now > kwsAppMuteUntil && now - lastHeard > KWS_COOLDOWN_MS) {
      lastHeard = now;
      hits = 0;
      kwsHeard = true;
    }
  }
}

// 구루미가 "구루미"를 알아들었을 때 실행되는 동작. 수업에서 자유롭게 바꿔 보세요!
void onGurumiHeard() {
  Serial.printf("[KWS] 구루미 인식! (확률 %.2f)\n", (float)kwsLastProb);
  notifyStatus("GM:HEARD");              // 앱에 알림 (비전 화면이 열려 있으면 찾기를 시작)
  if (visionActive) {                    // 비전 모드: 웃는 반응은 "찾았을 때" 한다
    overlayText = "?";
    overlayUntil = millis() + 1500;
    kwsMuteUntil = millis() + 600;
    return;
  }
  overlayText = "GURUMI!";
  overlayUntil = millis() + 3000;
  sound(HAPPY);
  kwsMuteUntil = millis() + 600;        // 효과음이 마이크로 들어가 다시 반응하는 것 방지
}

// 마이크 전용 태스크: 평상시(녹음 중이 아닐 때) 마이크를 쉬지 않고 읽어서 추론 태스크로 보낸다.
// ※ loop() 에서 읽으면 OLED 갱신(약 25ms) 때문에 마이크 버퍼가 넘쳐 소리가 끊기므로 반드시 분리한다.
static void kwsMicTask(void *arg) {
  int16_t raw[240];     // 15ms 분량
  int16_t tmp[240];
  for (;;) {
    if (isRecordingMode || !isI2sPdmReady || !gs.mic || !gs.kws) {   // 녹음 중에는 loop() 의 녹음 코드가 마이크를 읽는다. G-세팅에서 마이크나 "구루미" 판별을 끄면 쉰다
      vTaskDelay(pdMS_TO_TICKS(10));
      continue;
    }
    size_t bytesRead = I2S.readBytes((char *)raw, sizeof(raw));
    int n = bytesRead / sizeof(int16_t);
    if (n <= 0) {
      vTaskDelay(1);
      continue;
    }
    for (int i = 0; i < n; i++) {
      tmp[i] = kwsFrontEnd.process(raw[i]);                              // 수집 때와 똑같은 처리
    }
    xStreamBufferSend(kwsStream, tmp, n * sizeof(int16_t), 0);          // 가득 차면 버린다
  }
}

static void kwsStart() {
  if (kwsModelMutex == nullptr) kwsModelMutex = xSemaphoreCreateMutex();
  void *mm = gurumi::gmAlloc(sizeof(gurumi::MfccEngine));
  void *wm = gurumi::gmAlloc(sizeof(gurumi::StreamWindow));
  const size_t streamBytes = gurumi::KWS_WINDOW * sizeof(int16_t);
  uint8_t *streamStore = (uint8_t *)gurumi::gmAlloc(streamBytes + 1);
  if (mm == nullptr || wm == nullptr || streamStore == nullptr) {
    Serial.println("[KWS] 메모리 부족: 음성 인식을 시작하지 못했습니다.");
    return;
  }
  kwsMfcc = new (mm) gurumi::MfccEngine();
  kwsWindow = new (wm) gurumi::StreamWindow();
  if (!kwsMfcc->init()) {
    Serial.println("[KWS] MFCC 초기화 실패");
    return;
  }
  kwsStream = xStreamBufferCreateStatic(streamBytes, 960, streamStore, &kwsStreamStruct);
  if (kwsStream == nullptr) {
    Serial.println("[KWS] 오디오 버퍼 생성 실패 (메모리 부족)");
    return;
  }
  xTaskCreatePinnedToCore(kwsTask, "kws", 8192, nullptr, 1, nullptr, 0);        // 추론: core 0, 낮은 우선순위
  xTaskCreatePinnedToCore(kwsMicTask, "kwsMic", 4096, nullptr, 4, nullptr, 1);  // 마이크: core 1, 높은 우선순위
  Serial.printf("[KWS] 구루미 음성 인식 시작 (내부 메모리 여유 %u바이트, PSRAM 여유 %u바이트)\n", (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram());
}

#define USER_LED 21

const unsigned long LED_DISCONNECTED_INTERVAL = 500;
const unsigned long LED_CONNECTED_INTERVAL = 300;

unsigned long lastLedToggle = 0;
bool userLedState = false;

// =====================================================
// [구루미 눈 (카메라 비전)]  구루미가 직접 Wi-Fi(AP)를 만듦 -> 폰이 접속 -> 사진을 /jpg 로 제공
//                            -> 앱이 색 표식을 찾아 회전 명령을 보냄
//  (수업용 공기계는 SIM 이 없어 핫스팟을 못 켜므로, 구루미가 Wi-Fi 를 만든다. 눈을 켤 때만 켜짐)
//  BLE 명령:  VISION_ON                            -> GM:VISAP:<Wi-Fi이름>|<비밀번호>|<IP>  또는  GM:VISERR:<이유>
//             VISION_OFF                           -> GM:VIS:OFF
//             SPIN:<L|R>:<ms>                      -> 제자리 회전 후 GM:SPIN_DONE
//             HAPPY / SAD                          -> 웃는 얼굴 + 효과음 / 슬픈 효과음
//  "구루미"를 알아들으면 GM:HEARD 를 앱에 알린다. (비전 모드에서는 앱이 그 신호로 찾기를 시작)
//  ※ 카메라와 Wi-Fi 는 메모리를 많이 쓰므로 Tools > PSRAM 을 "OPI PSRAM" 으로 켜야 한다.
// =====================================================
#define FOUND_SOUND      CUTE     // 주인을 찾았을 때 소리: HAPPY, CUTE, SAD, SURPRISED, UH_OH, CUDDLY, SLEEPY, CONFUSED 중 하나
#define SPIN_INVERT      0        // 좌/우 회전이 반대로 움직이면 1로 바꾸세요
#define SPIN_SPEED       220      // 제자리 회전 세기 (0~255)
#define SPIN_MAX_MS      1500     // 안전: 한 번 회전 최대 시간

WebServer visionServer(80);
int  visionState = 0;            // 0=꺼짐 2=준비 완료 (Wi-Fi 를 열고 사진 제공 중)
volatile unsigned long spinUntil = 0;   // 0 이면 회전 중 아님 (BLE 콜백에서도 읽음)
unsigned long smileUntil = 0;    // 이 시각까지 웃는 얼굴 표시
volatile bool visionStopRequested = false;   // BLE 콜백 등 다른 태스크에서 "비전 끄기"를 요청 (실제 정리는 loop 에서)
bool wifiEventsRegistered = false;
unsigned long lastVisionDiag = 0;

static void registerWifiEvents() {
  if (wifiEventsRegistered) return;
  wifiEventsRegistered = true;
  WiFi.onEvent([](arduino_event_id_t ev, arduino_event_info_t info) {
    if (ev == ARDUINO_EVENT_WIFI_AP_STACONNECTED) {
      Serial.println("[WIFI] 폰이 구루미 Wi-Fi 에 접속함");
    } else if (ev == ARDUINO_EVENT_WIFI_AP_STADISCONNECTED) {
      Serial.println("[WIFI] 폰이 구루미 Wi-Fi 에서 나감");
    }
  });
}

static void visionShutdown() {
  visionServer.stop();
  gurumiCamStop();
  WiFi.softAPdisconnect(true);
  WiFi.mode(WIFI_OFF);
  visionActive = false;
  visionState = 0;
}

static void visionFail(const char *why) {
  char r[48];
  snprintf(r, sizeof(r), "GM:VISERR:%s", why);
  visionShutdown();
  notifyStatus(r);
}

static void visionStop();   // 정의는 아래에 있음

bool spinContinuous = false;      // SPINC(계속 돌기) 중인지
char spinContDir = 0;

// speed: 회전 세기 (0 이면 SPIN_SPEED 사용)
static void startSpin(char dir, unsigned long ms, int speed) {
  cancelDriveTimer();
  if (ms < 30) ms = 30;
  if (ms > SPIN_MAX_MS) ms = SPIN_MAX_MS;
  speed = (speed > 0) ? constrain(speed, 60, 255) : SPIN_SPEED;
  spinContinuous = false;
  bool right = (dir == 'R');
  if (SPIN_INVERT) right = !right;
  if (right) { setMotorA(speed); setMotorB(-speed); }     // 탱크 방식: 한쪽 앞, 한쪽 뒤
  else       { setMotorA(-speed); setMotorB(speed); }
  motorActive = false;           // 일반 주행 안전 로직과 분리 (spinUntil 로만 정지)
  spinUntil = millis() + ms;
}

// [계속 돌기]  SPINC:<L|R>:<세기>:<유지ms>
//  앱이 명찰을 찾는 동안 0.3초마다 다시 보내서 계속 돌게 한다. 명찰이 보이면 앱이 S,0 을 보내 바로 멈춘다.
//  신호가 <유지ms> 동안 안 오면 (앱이 멈췄거나 연결이 끊기면) 스스로 멈춘다.
static void startSpinContinuous(char dir, int speed, unsigned long keepMs) {
  if (keepMs < 200) keepMs = 200;
  if (keepMs > SPIN_MAX_MS) keepMs = SPIN_MAX_MS;
  speed = constrain(speed, 60, 255);
  if (spinContinuous && spinUntil != 0 && spinContDir == dir) {   // 같은 방향으로 이미 도는 중 -> 시간만 연장
    spinUntil = millis() + keepMs;
    return;
  }
  cancelDriveTimer();
  bool right = (dir == 'R');
  if (SPIN_INVERT) right = !right;
  if (right) { setMotorA(speed); setMotorB(-speed); }
  else       { setMotorA(-speed); setMotorB(speed); }
  motorActive = false;
  motorsRunning = true;
  spinContinuous = true;
  spinContDir = dir;
  spinUntil = millis() + keepMs;
}

static void updateSpin() {
  if (spinUntil != 0 && (long)(millis() - spinUntil) >= 0) {
    spinUntil = 0;
    stopMotors();
    if (spinContinuous) {            // 계속 돌기는 신호가 끊겨서 멈춘 것 -> 앱에 따로 알리지 않는다
      spinContinuous = false;
      Serial.println("[SPIN] 계속 돌기 신호가 끊겨서 멈춤");
    } else {
      notifyStatus("GM:SPIN_DONE");
    }
  }
}

// 웃는 얼굴 (^ ^ 눈 + 큰 미소)
static void drawSmileFace() {
  display.clearDisplay();
  for (int e = 0; e < 2; e++) {
    int ox = 15 + e * 62;
    for (int t = 0; t < 3; t++) {
      display.drawLine(ox, 26 + t, ox + 14, 10 + t, SSD1306_WHITE);
      display.drawLine(ox + 14, 10 + t, ox + 28, 26 + t, SSD1306_WHITE);
    }
  }
  for (int x = 36; x <= 92; x++) {
    int dx = x - 64;
    int y = 45 + (dx * dx) / 55;
    display.drawPixel(x, y, SSD1306_WHITE);
    display.drawPixel(x, y + 1, SSD1306_WHITE);
    display.drawPixel(x, y + 2, SSD1306_WHITE);
  }
  display.display();
}

static void updateVision() {
  updateSpin();
  if (visionStopRequested) {
    visionStopRequested = false;
    if (visionActive) { Serial.println("[VISION] 블루투스 끊김 -> 비전 모드 정리"); visionStop(); }
  }
  if (!visionActive) return;
  if (millis() - lastVisionDiag >= 3000) {
    lastVisionDiag = millis();
    Serial.printf("[VISION] 상태=%d heap=%u psram=%u 접속한폰=%d ble=%d\n", visionState,
                  (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(),
                  (int)WiFi.softAPgetStationNum(), deviceConnected ? 1 : 0);
  }
  if (visionState == 2) {
    visionServer.handleClient();
  }
}

// VISION_ON  (예전 앱이 보내던 VISION_ON:이름|비밀번호 도 받아 주지만 뒤의 값은 쓰지 않는다)
static void visionStart() {
  if (visionActive && gurumiCamReady()) {      // 이미 켜져 있으면 껐다 켜지 않는다 (폰이 Wi-Fi 에서 떨어지지 않게)
    char r[96];
    snprintf(r, sizeof(r), "GM:VISAP:%s|%s|%s", GURUMI_EYE_SSID, GURUMI_EYE_PASS, WiFi.softAPIP().toString().c_str());
    notifyStatus(r);
    return;
  }
  if (visionActive) visionStop();
  // 어디서 멈추는지 시리얼로 알 수 있게 단계마다 찍는다 (앱에 "대답하지 않아요" 가 뜨면 시리얼을 보세요)
  //  마지막으로 찍힌 줄 다음 단계에서 멈췄거나 재부팅된 것. 재부팅되면 [BOOT] 재시작 원인 코드가 다시 찍힌다 (15 = 전압 부족)
  Serial.printf("[VISION] 1/4 눈 켜기 시작 (내부메모리 %u, PSRAM %u, 배터리 %dmV)\n",
                (unsigned)ESP.getFreeHeap(), (unsigned)ESP.getFreePsram(), battRawMv);
  if (!psramFound()) { Serial.println("[VISION] PSRAM 없음 -> Tools > PSRAM 을 OPI PSRAM 으로"); notifyStatus("GM:VISERR:psram"); return; }
  stopMotors();                                // 카메라·Wi-Fi 를 켜는 순간 전류가 많이 들어서, 바퀴는 세워 둔다
  if (!gurumiCamInit()) { Serial.println("[VISION] 카메라 시작 실패 (카메라 선, 확장 보드 확인)"); notifyStatus("GM:VISERR:cam"); return; }
  Serial.printf("[VISION] 2/4 카메라 켜짐 (내부메모리 %u)\n", (unsigned)ESP.getFreeHeap());
  delay(150);                                  // 카메라가 켜지며 출렁인 전압이 가라앉을 시간
  registerWifiEvents();
  WiFi.persistent(false);                      // Wi-Fi 설정을 플래시에 쓰지 않는다
  WiFi.mode(WIFI_OFF);
  delay(100);
  WiFi.mode(WIFI_AP);
  WiFi.setTxPower(WIFI_POWER_15dBm);           // Wi-Fi 를 열기 "전에" 출력을 낮춰 둔다 (켜는 순간 전류가 확 느는 것을 줄임)
  Serial.println("[VISION] 3/4 Wi-Fi 여는 중");
  // 채널 6, 숨김 아님, 동시 접속 1대(내 폰만)
  if (!WiFi.softAP(GURUMI_EYE_SSID, GURUMI_EYE_PASS, 6, 0, 1)) {
    Serial.println("[VISION] Wi-Fi(AP) 만들기 실패");
    visionFail("ap");
    return;
  }
  WiFi.setTxPower(WIFI_POWER_15dBm);           // 전류 급증(전원 전압 강하)과 BLE 간섭을 줄이기 위해 출력을 낮춤
  static bool jpgRouteAdded = false;           // 경로는 한 번만 등록
  if (!jpgRouteAdded) {
    visionServer.on("/jpg", HTTP_GET, []() { gurumiCamHandleJpg(visionServer); });
    jpgRouteAdded = true;
  }
  visionServer.begin();
  visionActive = true;
  visionState = 2;
  overlayText = "Vision...";
  overlayUntil = millis() + 4000;
  char r[96];
  snprintf(r, sizeof(r), "GM:VISAP:%s|%s|%s", GURUMI_EYE_SSID, GURUMI_EYE_PASS, WiFi.softAPIP().toString().c_str());
  Serial.printf("[VISION] 4/4 구루미 Wi-Fi 열림: %s (IP %s, 내부메모리 %u)\n", GURUMI_EYE_SSID, WiFi.softAPIP().toString().c_str(), (unsigned)ESP.getFreeHeap());
  notifyStatus(r);
}

static void visionStop() {
  visionShutdown();
  spinUntil = 0;
  spinContinuous = false;
}

// Seeed Studio 공식 ESP_I2S 라이브러리로 PDM 마이크(IO42 CLK, IO41 DATA) 가동
void initI2sPdmMicrophone() {
  I2S.setPinsPdmRx(42, 41);
  if (I2S.begin(I2S_MODE_PDM_RX, 16000, I2S_DATA_BIT_WIDTH_16BIT, I2S_SLOT_MODE_MONO)) {
    isI2sPdmReady = true;
    Serial.println("[MIC] Seeed 공식 ESP_I2S PDM 디지털 마이크(IO42/41) 가동 완료!");
  } else {
    Serial.println("[MIC] ESP_I2S PDM 디지털 마이크 가동 실패!");
    isI2sPdmReady = false;
  }
}

// 평상시 마이크 읽기는 kwsMicTask 가 전담한다. loop() 에서는 녹음 모드일 때만 마이크를 읽는다.
void processMicSamplingAndAudioStream() {
  if (!isI2sPdmReady) return;
  if (isRecordingMode) {
    processBleAudioRecording();   // BLE ADPCM 스트리밍 (testapp에서 검증된 방식)
  }
}

// ---------- G-세팅 저장/불러오기/응답 ----------
static void gsClamp() {
  gs.face  = constrain(gs.face, 0, 3);
  gs.eye   = constrain(gs.eye, 24, 44);
  gs.pupil = constrain(gs.pupil, 3, 10);
  gs.gap   = constrain(gs.gap, 46, 76);
  gs.blink = gs.blink ? 1 : 0;
  gs.mouth = constrain(gs.mouth, 0, 2);
  gs.brow  = constrain(gs.brow, 0, 2);
  gs.light = constrain(gs.light, 1, 100);
}

static void gsLoad() {
  gsPrefs.begin("gset", true);
  gs.gyro   = gsPrefs.getBool("gy", true);
  gs.buzzer = gsPrefs.getBool("bz", true);
  gs.mic    = gsPrefs.getBool("mc", true);
  gs.kws    = gsPrefs.getBool("kw", true);
  gs.face   = gsPrefs.getInt("fs", 0);
  gs.eye    = gsPrefs.getInt("es", 38);
  gs.pupil  = gsPrefs.getInt("pp", 7);
  gs.gap    = gsPrefs.getInt("eg", 60);
  gs.blink  = gsPrefs.getInt("bl", 1);
  gs.mouth  = gsPrefs.getInt("mo", 0);
  gs.brow   = gsPrefs.getInt("bw", 0);
  gs.light  = gsPrefs.getInt("lb", 60);
  gsPrefs.end();
  myFacesValid = false;
  if (gsPrefs.begin("gface", true)) {
    myFacesValid = gsPrefs.getBytes("faces", myFaces, sizeof(myFaces)) == sizeof(myFaces);
    gsPrefs.end();
    if (myFacesValid) makeBlinkFace();
  }
  gsClamp();
  Serial.printf("[GSET] 불러옴: 자이로=%d 부저=%d 마이크=%d 구루미판별=%d 얼굴=%d\n", gs.gyro, gs.buzzer, gs.mic, gs.kws, gs.face);
}

static void gsSave() {
  gsPrefs.begin("gset", false);
  gsPrefs.putBool("gy", gs.gyro);
  gsPrefs.putBool("bz", gs.buzzer);
  gsPrefs.putBool("mc", gs.mic);
  gsPrefs.putBool("kw", gs.kws);
  gsPrefs.putInt("fs", gs.face);
  gsPrefs.putInt("es", gs.eye);
  gsPrefs.putInt("pp", gs.pupil);
  gsPrefs.putInt("eg", gs.gap);
  gsPrefs.putInt("bl", gs.blink);
  gsPrefs.putInt("mo", gs.mouth);
  gsPrefs.putInt("bw", gs.brow);
  gsPrefs.putInt("lb", gs.light);
  gsPrefs.end();
  if (myFacesDirty) {
    myFacesDirty = false;
    gsPrefs.begin("gface", false);
    gsPrefs.putBytes("faces", myFaces, sizeof(myFaces));
    gsPrefs.end();
    Serial.println("[FACE] 내가 그린 얼굴 플래시에 저장함");
  }
  Serial.println("[GSET] 플래시에 저장함");
}

// 응답: GM:GS:gy=1,bz=1,...  (BLE 알림 한 번에 들어가도록 짧게. 음성 패킷 크기(236바이트)와 겹치지 않음)
static void gsReply() {
  char r[200];
  snprintf(r, sizeof(r),
           "GM:GS:gy=%d,bz=%d,mc=%d,kw=%d,fs=%d,es=%d,pp=%d,eg=%d,bl=%d,mo=%d,bw=%d,lb=%d,lo=%d,mf=%d,hg=%d,hm=%d,md=%d,p=%d,r=%d,k=%d,bv=%d,bp=%d,ba=%d,bc=%d",
           gs.gyro, gs.buzzer, gs.mic, gs.kws, gs.face, gs.eye, gs.pupil, gs.gap, gs.blink, gs.mouth, gs.brow,
           gs.light, lightOn ? 1 : 0, myFacesValid ? 1 : 0,
           mpuReady ? 1 : 0, isI2sPdmReady ? 1 : 0, kwsModel != nullptr ? 1 : 0,
           (int)lroundf(pitchDeg), (int)lroundf(rollDeg), (int)lroundf(kwsLastProb * 100.0f),
           (int)lroundf(battMv), battPct, battRawMv, battBolt ? 1 : 0);
  if (!deviceConnected || pAudioCharacteristic == nullptr) return;
  pAudioCharacteristic->setValue((uint8_t *)r, strlen(r));
  pAudioCharacteristic->notify();
}

// "gy=0,fs=2" 처럼 키=값 묶음을 적용
static void gsApply(const char *body) {
  char buf[200];
  strncpy(buf, body, sizeof(buf) - 1);
  buf[sizeof(buf) - 1] = 0;
  bool listenWas = gs.mic && gs.kws;
  for (char *tok = strtok(buf, ","); tok != nullptr; tok = strtok(nullptr, ",")) {
    char *eq = strchr(tok, '=');
    if (eq == nullptr) continue;
    *eq = 0;
    int v = atoi(eq + 1);
    if      (!strcmp(tok, "gy")) gs.gyro = v != 0;
    else if (!strcmp(tok, "bz")) gs.buzzer = v != 0;
    else if (!strcmp(tok, "mc")) gs.mic = v != 0;
    else if (!strcmp(tok, "kw")) gs.kws = v != 0;
    else if (!strcmp(tok, "fs")) gs.face = v;
    else if (!strcmp(tok, "es")) gs.eye = v;
    else if (!strcmp(tok, "pp")) gs.pupil = v;
    else if (!strcmp(tok, "eg")) gs.gap = v;
    else if (!strcmp(tok, "bl")) gs.blink = v;
    else if (!strcmp(tok, "mo")) gs.mouth = v;
    else if (!strcmp(tok, "bw")) gs.brow = v;
    else if (!strcmp(tok, "lb")) gs.light = v;
  }
  gsClamp();
  if (lightOn) { lightLevel = gs.light; if (!lightPreview) lightRestore(); }   // 켜져 있으면 새 밝기로
  if (!gs.gyro) {                 // 자이로를 끄면 기울기·충격 표정을 바로 원래대로
    pitchDeg = 0; rollDeg = 0; accelMagnitude = 9.81;
    shockDetected = false;
  }
  bool listenNow = gs.mic && gs.kws;
  if (listenNow && !listenWas) {        // 마이크를 다시 켜면 끊겼던 소리 창을 비우고, 잠깐 뒤부터 반응
    kwsResetRequested = true;
    kwsMuteUntil = millis() + 1000;
  }
  if (!listenNow) kwsHeard = false;
  overlayText = "";               // 바뀐 얼굴이 바로 보이도록 글자 표시를 지운다
  overlayUntil = 0;
  smileUntil = 0;
  gsDirty = true;
  gsDirtyAt = millis();
}

// ---------- 칸 가기 / 돌기 실행 ----------
static void stepDrive(int lp, int rp) {
  motorLock();
  cancelDriveTimer();
  setMotorA(percentToPwm(lp));
  setMotorB(percentToPwm(rp));
  motorActive = false;
  motorsRunning = true;
  armDriveTimer(STEP_WATCHDOG_MS);             // loop 가 멈추면 타이머가 세운다
  motorUnlock();
}

static void enqueueStep(uint8_t kind, int id, int a, int b, int c) {
  if (stepQCount >= STEP_QUEUE) { Serial.println("[STEP] 줄이 꽉 차서 버림"); return; }
  GStep &s = stepQ[(stepQHead + stepQCount) % STEP_QUEUE];
  s.kind = kind; s.id = id; s.a = a; s.b = b; s.c = c; s.gen = currentCmdGen;
  stepQCount++;
}

static void stepFinish() {
  stopMotors();
  stepActive = false;
  char r[24];
  snprintf(r, sizeof(r), "GM:DONE:%d", stepCur.id);
  notifyStatus(r);
}

static void stepBegin() {
  unsigned long now = millis();
  stepStartAt = stepPhaseAt = now;
  stepPhase = 0;
  stepFixes = 0;
  stepGyro = mpuReady;
  float base = planValid ? planYaw : yawDeg;   // 앞에서 칸 가기·돌기를 했으면 그 계획 방향에 이어서
  if (stepCur.kind == 1) {
    stepTarget = base;
  } else {
    stepStartYaw = yawDeg;
    stepTarget = base + stepCur.a;
  }
  planYaw = stepTarget;
  planValid = stepGyro;
  stepActive = true;
  Serial.printf("[STEP] #%d %s %d,%d,%d (자이로 %s)\n", stepCur.id, stepCur.kind == 1 ? "가기" : "돌기",
                stepCur.a, stepCur.b, stepCur.c, stepGyro ? "사용" : "없음");
}

static void updateStep() {
  if (stepActive && stepCur.gen < stepCancelGen) stepActive = false;   // 멈춤 신호 -> 버림 (모터는 이미 섬)
  while (stepQCount > 0 && stepQ[stepQHead].gen < stepCancelGen) { stepQHead = (stepQHead + 1) % STEP_QUEUE; stepQCount--; }
  if (!stepActive) {
    if (stepQCount == 0) return;
    stepCur = stepQ[stepQHead];
    stepQHead = (stepQHead + 1) % STEP_QUEUE;
    stepQCount--;
    stepBegin();
  }
  unsigned long now = millis();
  unsigned long el = now - stepStartAt;

  if (stepCur.kind == 1) {                     // ----- 곧게 가기 -----
    if (stepPhase == 0) {
      unsigned long ms = (unsigned long)constrain(stepCur.b, 0, STEP_MOVE_MAX_MS);
      if (el >= ms) { stopMotors(); stepPhase = 1; stepPhaseAt = now; return; }
      int sgn = stepCur.a < 0 ? -1 : 1;
      int pct = constrain(stepCur.c, 5, 100);
      int corr = 0;
      if (stepGyro && fabsf(stepTarget - yawDeg) > 25.0f && el > 300) {   // 바로잡을수록 더 틀어짐 = 자이로 방향이 반대
        yawSign = -yawSign;
        yawDeg = stepTarget - (yawDeg - stepTarget);
        yawRateDps = -yawRateDps;
        Serial.println("[STEP] 자이로 방향이 반대라서 바꿨어요 (YAW_INVERT 를 바꾸면 처음부터 맞음)");
      }
      if (stepGyro) corr =(int)constrain((stepTarget - yawDeg) * STEP_HEADING_KP, -STEP_HEADING_MAX, STEP_HEADING_MAX);
      stepDrive(sgn * pct - corr, sgn * pct + corr);   // + 이면 왼쪽으로 틀어 줌
    } else if (now - stepPhaseAt >= STEP_SETTLE_MS) {
      stepFinish();
    }
    return;
  }

  // ----- 제자리 돌기 -----
  int s = stepCur.a >= 0 ? 1 : -1;               // + 왼쪽(반시계)
  int pct = constrain(stepCur.b, STEP_TURN_MIN_PCT, 100);
  if (!stepGyro) {                               // 자이로가 없으면 시간으로
    if (stepPhase == 0) {
      if (el >= (unsigned long)constrain(stepCur.c, 0, STEP_TURN_MAX_MS)) { stopMotors(); stepPhase = 1; stepPhaseAt = now; return; }
      stepDrive(-s * pct, s * pct);
    } else if (now - stepPhaseAt >= STEP_SETTLE_MS) {
      stepFinish();
    }
    return;
  }
  if (stepPhase == 0) {
    float moved = (yawDeg - stepStartYaw) * s;
    if (moved < -20.0f && el > 150) {            // 반대로 재고 있음 -> 자이로 방향을 뒤집는다 (이번 전원 동안)
      yawSign = -yawSign;
      yawDeg = stepStartYaw - (yawDeg - stepStartYaw);
      yawRateDps = -yawRateDps;
      Serial.println("[STEP] 자이로 방향이 반대라서 바꿨어요 (YAW_INVERT 를 바꾸면 처음부터 맞음)");
    }
    float rem = (stepTarget - yawDeg) * s;
    float coast = fabsf(yawRateDps) * 0.06f + 1.0f;   // 멈추는 동안 더 돌아갈 만큼 미리 멈춤
    if (rem <= coast || el > STEP_TURN_MAX_MS) { stopMotors(); stepPhase = 1; stepPhaseAt = now; return; }
    int spd = rem > STEP_TURN_SLOW_DEG ? pct : max(STEP_TURN_MIN_PCT, (int)(pct * rem / STEP_TURN_SLOW_DEG));
    stepDrive(-s * spd, s * spd);                // 왼쪽으로: 왼쪽 바퀴 뒤로, 오른쪽 바퀴 앞으로
  } else if (stepPhase == 1) {
    if (now - stepPhaseAt < STEP_SETTLE_MS) return;
    float err = stepTarget - yawDeg;
    if (fabsf(err) > STEP_TURN_TOL_DEG && stepFixes < 2) {   // 더 돌았거나 덜 돌았으면 천천히 바로잡기
      stepFixes++;
      stepFixDir = err > 0 ? 1 : -1;
      stepPhase = 2;
      stepPhaseAt = now;
    } else {
      stepFinish();
    }
  } else {
    float e = (stepTarget - yawDeg) * stepFixDir;
    if (e <= STEP_TURN_TOL_DEG * 0.5f || now - stepPhaseAt > 800) { stopMotors(); stepPhase = 1; stepPhaseAt = now; return; }
    stepDrive(-stepFixDir * STEP_TURN_MIN_PCT, stepFixDir * STEP_TURN_MIN_PCT);
  }
}

// 자이로 Z(도는 빠르기)를 더해서 방향을 잰다. 멈춰 있을 때는 영점(치우침)을 조금씩 맞춘다
static void updateYaw(float gzRad) {
  unsigned long nowUs = micros();
  float raw = gzRad * 57.29578f;
  float dt = lastYawUs ? (float)(nowUs - lastYawUs) * 1e-6f : 0.0f;
  lastYawUs = nowUs;
  if (dt > 0.2f) dt = 0.2f;
  bool still = !motorsRunning && !stepActive && (long)(millis() - motorQuietUntil) >= 0;
  if (still && fabsf(raw - gyroBiasZ) < 2.0f) gyroBiasZ += 0.01f * (raw - gyroBiasZ);
  // (12/15) 켤 때 움직여서 영점이 크게 틀어졌으면(예: 50도/초) 위 줄로는 영영 못 고침 (2도/초 안쪽만 맞춤)
  //  -> 멈춰 있는 1.5초 동안 값이 고르게(흔들림 2도/초 안) 나오면, 그 평균을 새 영점으로 (기록 1215_2011: 곧게 가는데 2초에 120도 돈 것으로 나옴)
  {
    static float sSum = 0, sSq = 0; static int sN = 0; static unsigned long sSince = 0;
    if (still) {
      if (!sN) sSince = millis();
      sSum += raw; sSq += raw * raw; sN++;
      if (millis() - sSince >= 1500 && sN >= 30) {
        float m = sSum / sN, var = sSq / sN - m * m;
        if (var < 4.0f && fabsf(m - gyroBiasZ) >= 2.0f) { Serial.printf("[GYRO] 영점 다시 잡음 %.2f -> %.2f 도/초\n", gyroBiasZ, m); gyroBiasZ = m; }
        sSum = sSq = 0; sN = 0;
      }
    } else { sSum = sSq = 0; sN = 0; }
  }
  float rate = (raw - gyroBiasZ) * yawSign;
  yawDeg += 0.5f * (rate + yawRateDps) * dt;
  yawRateDps = rate;
}

// "IMG:..." 처리. 처리했으면 true
static bool handleImgCmd(const char *c) {
  if (strncmp(c, "IMG:", 4) != 0) return false;
  const char *a = c + 4;
  if (!strcmp(a, "ON")) { memcpy(oledImg, oledImgBuf, sizeof(oledImg)); oledImgOn = true; }
  else if (!strcmp(a, "OFF")) { oledImgOn = false; }
  else {
    int n = atoi(a);
    const char *h = strchr(a, ':');
    if (h && n >= 0 && n < 16 && strlen(h + 1) == 128) gurumi::hexDecode(h + 1, 128, oledImgBuf + n * 64);
  }
  return true;
}

// "FACE:..." 처리 (내가 그린 얼굴 받기). 처리했으면 true
static bool handleFaceCmd(const char *c) {
  if (strncmp(c, "FACE:", 5) != 0) return false;
  const char *a = c + 5;
  if (!strcmp(a, "BEGIN")) { myFacesGot = 0; return true; }
  if (!strcmp(a, "SAVE")) {
    int missing = 0;
    for (int i = 0; i < 48; i++) if (!(myFacesGot & (1ULL << i))) missing++;
    char r[32];
    if (missing) {
      snprintf(r, sizeof(r), "GM:FACE:ERR:%d", missing);
    } else {
      memcpy(myFaces, myFacesBuf, sizeof(myFaces));
      makeBlinkFace();
      myFacesValid = true;
      myFacesDirty = true;
      gs.face = 3;
      smileUntil = 0;
      lastActivityAt = millis();
      gsDirty = true;                 // loop() 가 잠시 뒤 플래시에 저장
      gsDirtyAt = millis();
      snprintf(r, sizeof(r), "GM:FACE:OK");
    }
    notifyStatus(r);
    if (!missing) gsReply();
    return true;
  }
  int k = atoi(a);
  const char *p = strchr(a, ':');
  if (!p) return true;
  int n = atoi(p + 1);
  const char *h = strchr(p + 1, ':');
  if (h && k >= 0 && k < 3 && n >= 0 && n < 16 && strlen(h + 1) == 128) {
    gurumi::hexDecode(h + 1, 128, myFacesBuf[k] + n * 64);
    myFacesGot |= 1ULL << (k * 16 + n);
  }
  return true;
}

// ---------- 블록코딩에서 배운 값 저장 (LRN) ----------
static void learnCommand(const String& cmd) {
  char data[184] = {0};
  if (cmd.startsWith("LRN:")) {
    size_t n = 0;
    for (size_t i = 4; i < cmd.length() && n < 180; i++) {
      char c = cmd[i];
      if (isalnum((unsigned char)c) || c == '=' || c == ',' || c == '.' || c == '-') data[n++] = c;
    }
    data[n] = 0;
    gsPrefs.begin("glrn", false);
    gsPrefs.putString("d", data);
    gsPrefs.end();
    Serial.printf("[LRN] 배운 값 저장: %s\n", data);
  } else {
    gsPrefs.begin("glrn", true);
    String v = gsPrefs.getString("d", "");
    gsPrefs.end();
    strncpy(data, v.c_str(), 180);
  }
  uint64_t mac = ESP.getEfuseMac();
  char r[220];
  snprintf(r, sizeof(r), "GM:LRN:%06X|%s", (unsigned)((mac >> 24) & 0xFFFFFF), data);
  notifyStatus(r);
}

void handleCommand(const String& cmd) {
  if (cmd.length() == 0) return;

  // 블록 코딩: 칸 가기 / 돌기 (줄에 세움)
  if (cmd.startsWith("MV:") || cmd.startsWith("TN:")) {
    if (currentCmdGen < stopCmdGen) return;     // 멈춤보다 먼저 와서 밀려 있던 것 -> 버림
    int id = 0, a = 0, b = 0, c = 0;
    if (cmd.startsWith("MV:")) {
      if (sscanf(cmd.c_str() + 3, "%d,%d,%d,%d", &id, &a, &b, &c) == 4) enqueueStep(1, id, a, b, c);
    } else {
      if (sscanf(cmd.c_str() + 3, "%d,%d,%d,%d", &id, &a, &b, &c) == 4) enqueueStep(2, id, a, b, c);
    }
    return;
  }

  // 방향 알림 켜기/끄기 (장애물 피해 가기 중에 앱이 1초마다 YAW:ON 을 다시 보냄)
  if (cmd == "YAW:ON") { yawStreamUntil = millis() + YAW_STREAM_HOLD_MS; lastYawSent = 0; return; }
  if (cmd == "YAW:OFF") { yawStreamUntil = 0; return; }

  // G-세팅 (앱의 G-세팅 화면)
  if (cmd == "GSET?") { gsReply(); return; }
  if (cmd.startsWith("GSET:")) { gsApply(cmd.c_str() + 5); gsReply(); return; }
  // (12/16) 블록코딩 칸 가기·돌기에서 배운 값: 폰이 아니라 구루미에 저장 (폰·구루미가 서로 바뀌어 쓰여도 그 구루미 값을 씀)
  //   LRN?        -> GM:LRN:<구루미 번호>|<저장된 값>   (값이 없으면 | 뒤가 비어 있음)
  //   LRN:<값>    -> 플래시에 저장하고 같은 모양으로 대답.  값은 "tL=8.5,tR=7.8,..." (180자까지, 숫자·영문·=,.- 만)
  if (cmd == "LRN?" || cmd.startsWith("LRN:")) { learnCommand(cmd); return; }
  // 폰 음성 명령: 듣는 동안 "구루미" 판별 멈춤 (KWM:15000 = 15초, KWM:0 = 바로 다시)
  if (cmd.startsWith("KWM:")) {
    long ms = atol(cmd.c_str() + 4);
    if (ms < 0) ms = 0;
    if (ms > 60000) ms = 60000;
    kwsAppMuteUntil = ms ? millis() + (unsigned long)ms : 0;
    return;
  }
  // 폰 음성 명령: 듣기 시작 알림 "삐빅" (G-세팅에서 부저를 끄면 소리 없음)
  if (cmd == "BEEP:LISTEN") {
    if (gs.buzzer && !stepActive) {
      tone(SPKR, NOTE_C7, 60);
      delay(80);
      tone(SPKR, NOTE_E7, 90);
      delay(100);
      noTone(SPKR);
    }
    kwsMuteUntil = millis() + 600;               // 이 소리에 스스로 반응하지 않게
    return;
  }
  if (cmd == "GTEST:BZ") {
    if (gs.buzzer) sound(CUTE);
    else notifyStatus("GM:GSERR:bz_off");
    return;
  }

  // 0. 카메라 비전 명령
  if (cmd == "VISION_ON" || cmd.startsWith("VISION_ON:")) {
    visionStart();
    return;
  }
  if (cmd == "VISION_OFF") {
    if (visionActive) visionStop();
    stopMotors();
    notifyStatus("GM:VIS:OFF");
    return;
  }
  if (cmd.startsWith("SPINC:")) {                // SPINC:R:120:900  (계속 돌기)
    if (currentCmdGen < stopCmdGen) return;     // 정지(S,0)보다 먼저 와서 밀려 있던 신호 -> 버림 (멈춘 뒤 다시 돌지 않게)
    char dir = cmd.length() > 6 ? cmd.charAt(6) : 'R';
    int c2 = cmd.indexOf(':', 6);
    int c3 = (c2 > 0) ? cmd.indexOf(':', c2 + 1) : -1;
    int speed = (c2 > 0) ? cmd.substring(c2 + 1, c3 > 0 ? c3 : cmd.length()).toInt() : 120;
    unsigned long keep = (c3 > 0) ? (unsigned long)cmd.substring(c3 + 1).toInt() : 900;
    startSpinContinuous(dir, speed, keep);
    return;
  }
  if (cmd.startsWith("SPIN:")) {                 // SPIN:L:200  또는  SPIN:L:200:120 (마지막 = 세기)
    char dir = cmd.length() > 5 ? cmd.charAt(5) : 'R';
    int c2 = cmd.indexOf(':', 5);
    int c3 = (c2 > 0) ? cmd.indexOf(':', c2 + 1) : -1;
    unsigned long ms = (c2 > 0) ? (unsigned long)cmd.substring(c2 + 1, c3 > 0 ? c3 : cmd.length()).toInt() : 200;
    int speed = (c3 > 0) ? cmd.substring(c3 + 1).toInt() : 0;
    startSpin(dir, ms, speed);
    return;
  }
  if (cmd == "HAPPY") {                        // 비전: 주인을 찾았을 때 (앱이 보냄)
    overlayText = "";                          // 얼굴은 평소 얼굴 그대로 (예전의 ^ ^ 웃는 얼굴은 뺐음)
    sound(FOUND_SOUND);                        // 찾았을 때 소리 -> 위쪽 FOUND_SOUND 에서 바꾸세요
    return;
  }
  if (cmd == "SAD") {
    overlayText = "not found";
    overlayUntil = millis() + 2500;
    sound(SAD);
    return;
  }

  // 1. 앱에서 학습한 AI 모델을 BLE 로 받기 (MODEL_START / MODEL_DATA / MODEL_END)
  //    빠진 조각은 응답(GM:MISS:...)으로 알려 앱이 다시 보낸다. 마지막에 검사·저장 후 GM:OK 로 알린다.
  if (cmd.startsWith("MODEL_")) {
    char reply[256];
    uint8_t *mbuf = nullptr;
    size_t msz = 0;
    if (cmd.startsWith("MODEL_START:")) {
      kwsInstallModel(nullptr);   // 메모리 확보를 위해 현재 모델을 먼저 내린다 (새 모델이 올 때까지 인식 중지)
    }
    gurumi::ModelTransfer::Action act = modelTransfer.handle(cmd.c_str(), reply, sizeof(reply), &mbuf, &msz);
    if (cmd.startsWith("MODEL_START:") && act == gurumi::ModelTransfer::REPLY && strcmp(reply, "GM:READY") == 0) {
      overlayText = "AI Load...";
      overlayUntil = millis() + 120000;
      Serial.printf("[BLE AI] 모델 수신 시작: %s\n", cmd.c_str() + 12);
    }
    if (act == gurumi::ModelTransfer::REPLY) {
      notifyStatus(reply);
    } else if (act == gurumi::ModelTransfer::COMPLETE) {
      onModelReceived(mbuf, msz);
    }
    return;
  }

  // 4. 구루미 온보드 마이크 무손실 음성 수집 시작 커맨드 (REC_START)
  if (cmd == "REC_START" || cmd.startsWith("REC:")) {
    if (!gs.mic) {                            // G-세팅에서 마이크를 끄면 녹음도 하지 않는다
      notifyStatus("GM:GSERR:mic_off");
      return;
    }
    resetBleAudioState();
    overlayText = "recording...";
    sound(CUTE);              // 효과음(블로킹)이 끝난 뒤에 녹음 시작해야 효과음이 녹음에 안 섞임
    isRecordingMode = true;
    delay(30);                // 마이크 태스크가 하던 읽기를 끝내고 물러날 시간
    Serial.println("[REC] 구루미 마이크 BLE ADPCM 오디오 스트리밍 시작");
    return;
  }

  // 5. 구루미 온보드 마이크 무손실 음성 수집 완료 커맨드 (REC_STOP)
  if (cmd == "REC_STOP" || cmd == "T:CLEAR") {
    isRecordingMode = false;
    overlayText = "";
    overlayUntil = 0;
    Serial.printf("[REC] 녹음 중지 (총 송신 패킷 수: %u개)\n", bleTotalSentPackets);
    kwsResetRequested = true;                 // 녹음 동안 소리가 끊겼으므로 음성 인식 상태 초기화
    kwsMuteUntil = millis() + 1500;
    sound(HAPPY);
    Serial.println("[REC] 구루미 마이크 음성 수집 완료");
    return;
  }

  // 6. "T:문자열" 일반 텍스트 OLED 표시
  if (cmd.startsWith("T:")) {
    String txt = cmd.substring(2);
    txt.trim();
    if (txt == "CLEAR" || txt == "") {
      isRecordingMode = false;
      overlayText = "";
      overlayUntil = 0;
    } else if (txt == "recording...") {
      isRecordingMode = gs.mic;                 // G-세팅에서 마이크를 끄면 녹음하지 않음
      overlayText = "recording...";
    } else {
      isRecordingMode = false;
      overlayText = txt;
      overlayUntil = millis() + OVERLAY_MS;
    }
    Serial.print("[TXT] ");
    Serial.println(overlayText);
    return;
  }

  // 7. "터치" 짧은 주행  P:F,각도,ms  /  P:B,각도,ms
  if (cmd.startsWith("P:")) {
    if (spinUntil != 0) return;                  // 회전 중에는 무시
    String body = cmd.substring(2);              // F,각도,ms
    int c1 = body.indexOf(',');
    int c2 = (c1 >= 0) ? body.indexOf(',', c1 + 1) : -1;
    if (c1 < 0 || c2 < 0) return;
    char pd = body.charAt(0);
    if (pd != 'F' && pd != 'B') return;
    long ms = body.substring(c2 + 1).toInt();
    if (ms < PULSE_MIN_MS) ms = PULSE_MIN_MS;
    if (ms > PULSE_MAX_MS) ms = PULSE_MAX_MS;
    motorLock();
    if (currentCmdGen < stopCmdGen) { motorUnlock(); return; }   // 정지 신호보다 먼저 온 명령 -> 버림
    Serial.printf("[PULSE] 터치 주행 받음: %s -> %ldms\n", cmd.c_str(), ms);
    motorActive = false;
    controlMotors(body.substring(0, c2));        // "F,각도" 로 모터 시작
    motorsRunning = true;
    armDriveTimer(ms);                           // ms 뒤 타이머가 정확히 멈춘다
    motorUnlock();
    return;
  }

  char drive = cmd.charAt(0);

  if (drive == 'S') {                          // 모터는 BLE 수신 순간 이미 껐다. 여기서는 회전 상태만 정리
    if (spinUntil != 0) spinUntil = 0;
    spinContinuous = false;
    stopMotors();
    return;
  }
  if (drive != 'F' && drive != 'B') { Serial.printf("[CMD] 모르는 명령 무시: %s\n", cmd.c_str()); return; }
  if (spinUntil != 0) return;                  // 회전 중에는 일반 주행 명령 무시

  motorLock();
  if (currentCmdGen < stopCmdGen) { motorUnlock(); return; }     // 손을 뗀 뒤에 처리되는 밀린 명령 -> 버림
  motorActive = true;
  controlMotors(cmd);
  motorsRunning = true;
  armDriveTimer(DEADMAN_MS);                   // F 가 계속 오면 계속 연장, 끊기면 타이머가 정지
  motorUnlock();
}

void updateUserLed() {
  if (deviceConnected) {
    digitalWrite(USER_LED, LOW);
    userLedState = true;
    return;
  }

  unsigned long now = millis();
  if (now - lastLedToggle >= 500) {
    lastLedToggle = now;
    userLedState = !userLedState;
    digitalWrite(USER_LED, userLedState ? LOW : HIGH);
  }
}

class MyServerCallbacks: public BLEServerCallbacks {
    void onConnect(BLEServer* pServer) {
      deviceConnected = true;
      bleLinkShowOn = true;                    // OLED 에 "연결됨" 그림 1.8초 + 소리
      bleLinkShowUntil = millis() + 1800;
      bleLinkSoundPending = true;
      Serial.println("\n=================================");
      Serial.println("[BLE] 스마트폰 물리 연결 성공! (Connected)");
      Serial.println("=================================");
    };

    void onDisconnect(BLEServer* pServer) {
      deviceConnected = false;
      bleLinkShowOn = false;                   // OLED 에 "끊김" 그림 1.5초
      bleLinkShowUntil = millis() + 1500;
      bleLinkSoundPending = false;
      isRecordingMode = false;
      modelTransfer.abort();
      if (visionActive) visionStopRequested = true;   // 정리는 loop() 에서 (다른 태스크에서 Wi-Fi/카메라를 끄면 충돌 위험)
      spinUntil = 0;
      spinContinuous = false;
      stepCancelGen = rxCmdGen + 1;            // 칸 가기·돌기 모두 취소
      planValid = false;
      oledImgOn = false;
      stopMotors();
      if (lightPreview) { lightPreview = false; lightRestore(); }   // 슬라이더를 누른 채 끊기면 원래대로
      overlayText = "";
      Serial.println("\n[BLE] 스마트폰 연결 끊어짐! (Disconnected)");
      Serial.println("[BLE] 재접속을 위해 BLE Advertising 재개합니다...\n");
      delay(300);
      pServer->startAdvertising();
    }
};

// 주행 상태(F,각도 / B,각도)를 BLE 로 받은 순간 바로 바퀴에 적용한다. (햄스터봇 방식)
//  loop() 의 명령 줄(큐)을 거치지 않으므로, 효과음·화면 갱신으로 loop 가 잠깐 멈춰도 움직임이 늦어지지 않는다.
//  앱이 누르고 있는 동안 40ms 마다 계속 보내고, 올 때마다 DEADMAN 타이머를 다시 맞춘다.
static void applyDriveNow(const char *cmd) {
  if (spinUntil != 0) return;                  // 비전 회전 중에는 일반 주행 무시
  motorLock();
  motorActive = true;
  controlMotors(String(cmd));
  motorsRunning = true;
  armDriveTimer(DEADMAN_MS);                   // 신호가 끊기면 타이머가 정지시킨다
  motorUnlock();
}

// 블록 코딩용 바퀴 상태  W,왼쪽,오른쪽   (각각 -100 ~ 100, 햄스터봇과 같은 단위)
//  앱의 블록 실행기가 바퀴가 돌고 있는 동안 40ms 마다 보낸다. 끊기면 DEADMAN 타이머가 정지시킨다.
static void applyWheelsNow(const char *cmd) {
  int l = 0, r = 0;
  if (sscanf(cmd + 2, "%d,%d", &l, &r) != 2) return;
  if (spinUntil != 0) return;                  // 비전 회전 중에는 무시
  if (stepActive || stepQCount > 0) return;    // 칸 가기·돌기 중에는 무시 (끝나면 다음 W 부터 따름)
  planValid = false;                           // 자유롭게 움직이면 칸 계획 방향을 버림
  motorLock();
  if (l == 0 && r == 0) {
    motorsOffUnlocked();
  } else {
    setMotorA(percentToPwm(l));                // A = 왼쪽 바퀴
    setMotorB(percentToPwm(r));                // B = 오른쪽 바퀴
    motorActive = true;
    motorsRunning = true;
    armDriveTimer(DEADMAN_MS);
  }
  motorUnlock();
}

class MyCallbacks : public BLECharacteristicCallbacks {
    void onWrite(BLECharacteristic *pCharacteristic) override {
      String value = pCharacteristic->getValue();
      if (value.length() == 0) return;
      value.trim();

      CommandPacket packet = {};
      value.toCharArray(packet.cmd, sizeof(packet.cmd));
      packet.gen = ++rxCmdGen;

      // 주행 상태는 줄 서지 않고 바로 적용 (큐에 넣지 않으므로 다른 명령이 밀려나지도 않는다)
      if ((packet.cmd[0] == 'F' || packet.cmd[0] == 'B') && packet.cmd[1] == ',') {
        planValid = false;
        applyDriveNow(packet.cmd);
        return;
      }
      if (handleLightCmd(packet.cmd)) return;               // 라이트는 바로 적용 (슬라이더가 끊김 없이 따라오게)
      if (handleImgCmd(packet.cmd)) return;                 // OLED 그림 조각도 바로 받음 (줄이 넘치지 않게)
      if (handleFaceCmd(packet.cmd)) return;                // 내가 그린 얼굴 조각도 바로 받음
      lastActivityAt = millis();                            // (졸림 얼굴) 명령을 받으면 깨어 있음
      if (packet.cmd[0] == 'W' && packet.cmd[1] == ',') {   // 블록 코딩 바퀴 상태도 바로 적용
        applyWheelsNow(packet.cmd);
        return;
      }

      // 정지 신호는 줄 서지 않고 바로 실행: 모터를 즉시 끄고, 앞서 밀려 있던 주행 명령은 무효로 만든다
      if (packet.cmd[0] == 'S' && (packet.cmd[1] == ',' || packet.cmd[1] == 0)) {
        motorLock();
        stopCmdGen = packet.gen;
        stepCancelGen = packet.gen;              // 칸 가기·돌기도 모두 취소
        planValid = false;
        motorsOffUnlocked();
        motorUnlock();
      }

      if (commandQueue != nullptr) {
        if (uxQueueSpacesAvailable(commandQueue) == 0) {
          CommandPacket dummy;
          xQueueReceive(commandQueue, &dummy, 0);
        }
        xQueueSend(commandQueue, &packet, 0);
      }
    }
};

// 모터 하나 구동. speed: -255~255 (0 = 풀어놓기)
//  pinFwd = 앞으로 돌 때 PWM 을 주는 핀, pinRev = 뒤로 돌 때 PWM 을 주는 핀
//  DRV8833 진리표:  fast decay = (PWM, 0)   /   slow decay = (1, 1-PWM)  -> 같은 방향, 같은 세기
static void driveMotor(int pinFwd, int pinRev, int speed) {
  if (speed > 255) speed = 255;
  if (speed < -255) speed = -255;
  if (speed == 0) {
    analogWrite(pinFwd, 0);
    analogWrite(pinRev, 0);
    return;
  }
  int drivePin = (speed > 0) ? pinFwd : pinRev;
  int otherPin = (speed > 0) ? pinRev : pinFwd;
  int mag = abs(speed);
#if MOTOR_SLOW_DECAY
  analogWrite(drivePin, 255);
  analogWrite(otherPin, 255 - mag);
#else
  analogWrite(drivePin, mag);
  analogWrite(otherPin, 0);
#endif
}

// (12/15) 새 PCB 에서 모터 드라이버 A 출력이 오른쪽 바퀴, B 출력이 왼쪽 바퀴에 연결돼 있어서
//  [오른쪽으로 돌기]가 왼쪽으로 돌았음 (커넥터만 바꿔 끼우면 두 바퀴 다 거꾸로 돌아 같은 결과).
//  -> 프로그램의 A(왼쪽)·B(오른쪽)를 드라이버 출력에 맞게 서로 바꿔 연결. 예전 보드라면 아래 MOTOR_LR_SWAP 를 0 으로
#define MOTOR_LR_SWAP 1
#if MOTOR_LR_SWAP
void setMotorA(int speed) { driveMotor(MOTOR_B1, MOTOR_B2, speed); }   // A = 왼쪽 바퀴 (드라이버 B 출력)
void setMotorB(int speed) { driveMotor(MOTOR_A2, MOTOR_A1, speed); }   // B = 오른쪽 바퀴 (드라이버 A 출력)
#else
void setMotorA(int speed) { driveMotor(MOTOR_A2, MOTOR_A1, speed); }   // A = 왼쪽 바퀴
void setMotorB(int speed) { driveMotor(MOTOR_B1, MOTOR_B2, speed); }   // B = 오른쪽 바퀴
#endif

// [기울기 조향]  F,각도 / B,각도   (각도 -90~90, 왼쪽이 -)
//  - STEER_DEADZONE_DEG 이하: 직진 (손 떨림 무시)
//  - 그 위 ~ STEER_PIVOT_DEG: 안쪽 바퀴 빠르기가 100% -> 0% 로 기울기에 비례해서 줄어든다 (미세 조향)
//  - STEER_PIVOT_DEG ~ 90: 안쪽 바퀴가 거꾸로 돌기 시작해 90도에서 제자리 회전
#define STEER_DEADZONE_DEG 3
#define STEER_PIVOT_DEG    45

void controlMotors(String cmd) {
  cmd.trim();
  int commaIdx = cmd.indexOf(',');
  if (commaIdx == -1) return;

  char drive = cmd.charAt(0);
  int steer = cmd.substring(commaIdx + 1).toInt();

  if (drive == 'S') {
    setMotorA(0);
    setMotorB(0);
    return;
  }

  int absSteer = abs(steer);
  if (absSteer > 90) absSteer = 90;

  int innerPct;                                   // 안쪽 바퀴 빠르기 % (바깥 바퀴는 100%)
  if (absSteer <= STEER_DEADZONE_DEG) {
    innerPct = 100;
  } else if (absSteer <= STEER_PIVOT_DEG) {
    innerPct = 100 - 100 * (absSteer - STEER_DEADZONE_DEG) / (STEER_PIVOT_DEG - STEER_DEADZONE_DEG);
  } else {
    innerPct = -100 * (absSteer - STEER_PIVOT_DEG) / (90 - STEER_PIVOT_DEG);
  }

  int pctA = 100, pctB = 100;
  if (absSteer > STEER_DEADZONE_DEG) {
    if (steer < 0) pctA = innerPct;               // 왼쪽으로 기울이면 왼쪽(A) 바퀴가 느려짐
    else           pctB = innerPct;
  }

  if (drive == 'B') {
    pctA = -pctA;
    pctB = -pctB;
  }

  setMotorA(percentToPwm(pctA));
  setMotorB(percentToPwm(pctB));
}

void sound(SoundType song) {
  if (!gs.buzzer) return;          // G-세팅에서 부저를 끄면 반응 소리를 내지 않는다
  if (stepActive) return;          // 칸 가기·돌기 중에는 효과음(loop 를 멈추게 함)을 내지 않는다
  switch (song) {
    case HAPPY:
      bendNotes(NOTE_F6, NOTE_D7, 1.05, 40, 15);
          bendNotes(NOTE_D7, NOTE_F6, 1.05, 50, 15);
          break;

    case CUTE:
      bendNotes(NOTE_F6, NOTE_C7, 1.05, 30, 15);
          delay(100);
          bendNotes(NOTE_B6, NOTE_E7, 1.05, 20, 15);
          break;

    case SAD:
      bendNotes(NOTE_A5, NOTE_E5, 1.02, 20, 200);
          break;

    case SURPRISED:
      bendNotes(NOTE_G5, NOTE_C7, 1.02, 40, 4);
          bendNotes(NOTE_C7, NOTE_G5, 1.03, 30, 4);
          break;

    case UH_OH:
      bendNotes(NOTE_A5, NOTE_C7, 1.04, 10, 4);
          delay(200);
          for (int i = 0; i < 10; i++) {
            tone(SPKR, NOTE_B5, 5);
            delay(15);
          }
          break;

    case CUDDLY:
      bendNotes(NOTE_F5, NOTE_A5, 1.03, 32, 10);
          bendNotes(NOTE_A5, NOTE_E5, 1.01, 40, 20);
          break;

    case SLEEPY:
      bendNotes(NOTE_G2, NOTE_B4, 1.04, 20, 20);
          delay(500);
          bendNotes(NOTE_G4, NOTE_G2, 1.04, 20, 2);
          break;

    case CONFUSED:
      bendNotes(NOTE_C6, NOTE_A6, 1.03, 16, 5);
          bendNotes(NOTE_A6, NOTE_B4, 1.04, 16, 10);
          bendNotes(NOTE_C6, NOTE_A6, 1.05, 18, 20);
          break;
  }
}

void bendNotes(int startFreq, int endFreq, float proportion, int noteDuration, int silenceDuration) {
  if (startFreq <= endFreq) {
    for (float frequency = startFreq; frequency < endFreq; frequency *= proportion) {
      tone(SPKR, frequency, noteDuration);
      delay(silenceDuration);
    }
  }
  else {
    for (float frequency = startFreq; frequency > endFreq; frequency /= proportion) {
      tone(SPKR, frequency, noteDuration);
      delay(silenceDuration);
    }
  }
}

// 눈 하나 그리기. pupilR = 0 이면 눈알 없음 ("눈만" 얼굴)
void drawEye(int cx, int cy, int eyeW, int eyeH, int px, int py, bool closed, int pupilR) {
  if (closed) {
    display.drawLine(cx - eyeW / 2, cy, cx + eyeW / 2, cy, SSD1306_WHITE);
    display.drawLine(cx - eyeW / 2 + 3, cy + 2, cx + eyeW / 2 - 3, cy + 2, SSD1306_WHITE);
    return;
  }
  int rad = min(8, min(eyeW, eyeH) / 2 - 1);
  if (rad < 1) rad = 1;
  display.fillRoundRect(cx - eyeW / 2, cy - eyeH / 2, eyeW, eyeH, rad, SSD1306_WHITE);
  if (pupilR > 0) {
    display.fillCircle(cx + px, cy + py, pupilR, SSD1306_BLACK);
    if (pupilR >= 5) display.fillCircle(cx + px - 2, cy + py - 2, 2, SSD1306_WHITE);
  }
}

// 입:  0 = 웃음(v)  1 = 일자  2 = 동그라미  3 = 갸우뚱(^, 기울였을 때)  4 = 놀람(큰 o)
void drawMouth(int kind, int y) {
  switch (kind) {
    case 0: display.drawLine(57, y, 64, y + 4, SSD1306_WHITE); display.drawLine(64, y + 4, 71, y, SSD1306_WHITE); break;
    case 1: display.drawLine(57, y + 2, 71, y + 2, SSD1306_WHITE); display.drawLine(58, y + 3, 70, y + 3, SSD1306_WHITE); break;
    case 2: display.drawCircle(64, y + 2, 3, SSD1306_WHITE); break;
    case 3: display.drawLine(57, y + 3, 64, y - 1, SSD1306_WHITE); display.drawLine(64, y - 1, 71, y + 3, SSD1306_WHITE); break;
    case 4: display.drawCircle(64, y + 1, 5, SSD1306_WHITE); break;
  }
}

// 눈썹 하나 (두께 2줄).  kind: 0 = 기본(살짝 둥근)  1 = 화남(안쪽이 내려감)  2 = 걱정(안쪽이 올라감)
//  inner = 얼굴 가운데 쪽 끝의 x 방향 (+1: 오른쪽이 안쪽 = 왼쪽 눈, -1: 왼쪽이 안쪽 = 오른쪽 눈)
void drawBrow(int cx, int by, int halfW, int kind, int inner) {
  int innerX = cx + inner * halfW, outerX = cx - inner * halfW;
  int innerY = by, outerY = by;
  if (kind == 1) innerY = by + 4;
  else if (kind == 2) innerY = by - 4;
  if (innerY < 0) innerY = 0;
  if (kind == 0) {
    for (int t = 0; t < 2; t++) {
      display.drawLine(outerX, by + 2 + t, cx, by + t, SSD1306_WHITE);
      display.drawLine(cx, by + t, innerX, by + 2 + t, SSD1306_WHITE);
    }
  } else {
    for (int t = 0; t < 2; t++) display.drawLine(outerX, outerY + t, innerX, innerY + t, SSD1306_WHITE);
  }
}

void readMPU6050() {
  if (!mpuReady) return;
  sensors_event_t accel, gyro, temp;
  mpu.getEvent(&accel, &gyro, &temp);
  updateYaw(gyro.gyro.z);         // 방향 재기는 G-세팅 자이로와 상관없이 (블록 코딩 돌기에 씀)
  if (!gs.gyro) {                 // G-세팅에서 자이로를 끄면 기울기·충격에 반응하지 않는다
    pitchDeg = 0; rollDeg = 0; accelMagnitude = 9.81;
    shockDetected = false;
    return;
  }

  // 센서를 뒤집어 설치함 -> 앞뒤(X)축 기준 180도 회전 보정 (Y, Z 부호 반전)
  float ax = -accel.acceleration.x;
  float ay = -accel.acceleration.y;
  float az = accel.acceleration.z;

  rollDeg = atan2(ay, az) * 180.0 / M_PI;
  pitchDeg = atan2(-ax, sqrt(ay * ay + az * az)) * 180.0 / M_PI;
  accelMagnitude = sqrt(ax * ax + ay * ay + az * az);

  unsigned long now = millis();
  // 모터가 출발/정지할 때의 덜컹임은 충격으로 보지 않는다 (효과음이 loop 를 0.4초 넘게 멈추게 하므로)
  bool driving = motorsRunning || spinUntil != 0 || (long)(now - motorQuietUntil) < 0;
  if (!driving && fabs(accelMagnitude - 9.81) > SHOCK_THRESHOLD && now - lastShockTime > SHOCK_COOLDOWN) {
    shockDetected = true;
    shockUntil = now + SHOCK_DURATION;
    lastShockTime = now;
  }
  if (shockDetected && now >= shockUntil) {
    shockDetected = false;
  }
}

// 얼굴 그리기 (G-세팅의 얼굴 종류·디테일 반영)
//  fs 0 = 기본: 눈 + 눈알 + 입
//  fs 1 = 눈만: 눈알·입 없이 눈만 (기울이면 눈이 통째로 움직이고 가늘어짐)
//  fs 2 = 눈썹: 눈썹 + 눈 + 눈알 + 입
//  fs 3 = 내가 그린 얼굴 (기쁨/놀람/졸림 그림. 아직 받은 그림이 없으면 기본 얼굴)
// ※ 앱의 GurumiFaceView.kt 가 같은 모양을 미리보기로 그린다. 여기를 바꾸면 그쪽도 함께 바꾸세요.
// =====================================================
// [배터리]  D10(GPIO9, ADC1) 에 배터리 전압의 절반이 들어온다.
//   배터리 + --220k--+--220k-- 배터리 -      (가운데 점 -> D10)
//   => 핀 전압 x 2 = 배터리 전압.  ADC1 이라 Wi-Fi(눈)를 켜도 읽을 수 있다.
//  - 1초에 한 번, 16번 읽어 평균. 값이 출렁이지 않게 천천히 따라간다.
//  - 모터가 도는 동안은 전압이 잠깐 내려가므로 아주 조금만 반영한다.
//  - USB 를 꽂아 충전 중이면 충전 전류 때문에 실제보다 높게 보인다 (빼면 몇 초 뒤 제자리).
//    충전 중인지는 보드의 빨간 불로 본다 (깜빡임=충전 중, 꺼짐=다 참, 계속 켜짐=배터리 없음).
//    전압만으로 충전을 알아채려고 해 봤으나 꽂을 때 전압이 천천히 올라서 믿을 수 없었음.
// =====================================================
#define BATT_PIN        D10
#define BATT_DIV        2.0f       // 220k : 220k
#define BATT_CAL        1.000f     // 멀티미터로 잰 배터리 전압 / 화면 전압 (보정할 때만 바꾸세요)
// (battMv, battPct 는 파일 위쪽 모터 변수 옆에 있음)

static int battPercentFromMv(float mv) {
  // 리튬폴리머 1셀 (쉴 때 전압 -> 남은 양 %)
  // 12-11 실제 방전 기록으로 만든 표 (쉬는 상태, USB 뺀 뒤 4.09V -> 3.64V 까지 112분 실측, 그 아래는 같은 기울기로 예측)
  // 이 보드의 측정값 기준: 충전기에 꽂혀 꽉 차면 약 4.14V, 빼자마자 약 4.09V. 0% = 3.42V (꺼지기 전에 0% 가 먼저 보이게 여유)
  static const int16_t T[][2] = {{4090, 100}, {4050, 97}, {4000, 91}, {3950, 84}, {3900, 77}, {3850, 70}, {3800, 62},
                                  {3750, 55}, {3700, 47}, {3650, 38}, {3600, 30}, {3550, 22}, {3500, 13}, {3450, 5},
                                  {3420, 0}};
  const int N = sizeof(T) / sizeof(T[0]);
  if (mv >= T[0][0]) return 100;
  if (mv <= T[N - 1][0]) return 0;
  for (int i = 1; i < N; i++) {
    if (mv >= T[i][0]) {
      float f = (mv - T[i][0]) / (float)(T[i - 1][0] - T[i][0]);
      return (int)lroundf(T[i][1] + f * (T[i - 1][1] - T[i][1]));
    }
  }
  return 0;
}

// [충전 알아채기 (번개)]  XIAO 에는 USB·충전을 알려 주는 핀이 없어서 전압이 "오르는지"로 본다
//  - 1초마다 읽은 값 3개 중 최대값 = 3초 최대값 (흔들림·모터가 돌 때 순간 꺼짐을 걸러 냄)
//  - 켜기: 쉬는 중(모터·눈·녹음을 1분 넘게 안 씀)에 3초 최대값이 30초 전보다 BOLT_RISE_MV 넘게 오름
//          (USB 를 꽂으면 충전 전류 때문에 20~30초에 걸쳐 0.04~0.1V 올라섬. 모터를 멈춘 직후의 회복도 비슷해서 1분은 안 봄)
//  - 유지: 더 오르지 않아도 그대로 (4.1V 이상이면 USB 를 빼도 "배터리 충분" 뜻으로 번개를 둠)
//  - 끄기: 30초 동안 BOLT_FALL_MV 넘게 떨어짐, 또는 4.1V 아래인데 5분 동안 오르지 않음 (USB 를 빼고 쓰는 중)
//  시리얼에 30초마다 [BATT] 줄로 변화량을 찍는다 (기준값 맞추기용)
#define BOLT_RISE_MV   30
#define BOLT_FALL_MV   30
#define BOLT_FULL_MV   4100
#define BOLT_IDLE_MS   60000UL
#define BOLT_SLOW_RISE_MV 12              // 5분 동안 이만큼 넘게 오르면 천천히 충전 중
#define BOLT_ON_USB_MV 4120                // 이보다 높으면 충전기에 꽂힌 것 (쉬는 배터리는 약 4.10V 까지)
#define BATT_RING      100              // 3초 최대값 100개 = 5분
static int battRing[BATT_RING];
static int battRingN = 0, battRingHead = 0;
static int battRingAgo(int k) {         // k 칸(3초 x k) 전 값, 없으면 -1
  if (k >= battRingN) return -1;
  return battRing[(battRingHead - 1 - k + BATT_RING * 2) % BATT_RING];
}

void battLogTick(unsigned long now, int pk);    // 방전 기록 (아래)
static bool battLogOn = false;
static unsigned long battLogStart = 0, battLogLast = 0;

void updateBattery() {
  static unsigned long last = 0, lastBusyAt = 0, lastLog = 0;
  static int peak3 = 0, cnt3 = 0;
  unsigned long now = millis();
  if (motorsRunning || (long)(motorQuietUntil - now) > 0 || visionActive || isRecordingMode || stepActive) lastBusyAt = now;
  if (last != 0 && now - last < 1000) return;   // 1초에 한 번 (배터리가 없어도)
  last = now;
  // 카메라(Sense) 보드를 끼우면 D10 이 SD카드용 풀업 저항(R5, R6 4.7k)을 거쳐 USER_LED(GPIO21)와 이어진다.
  // (J3 를 잘라도 R5-R6 은 서로 붙어 있음) USER_LED 가 켜고 꺼질 때마다 D10 이 0V/3.3V 로 끌려가므로
  // 읽는 동안만(약 1ms) USER_LED 핀을 놓아 준다(입력). 눈에 보이지 않을 만큼 짧다. (R4~R6 을 떼면 필요 없음)
  int ledLevel = digitalRead(USER_LED);
  pinMode(USER_LED, INPUT);
  delayMicroseconds(300);
  uint32_t sum = 0;
  for (int i = 0; i < 16; i++) sum += analogReadMilliVolts(BATT_PIN);
  pinMode(USER_LED, OUTPUT);
  digitalWrite(USER_LED, ledLevel);
  float mv = sum / 16.0f * BATT_DIV * BATT_CAL;
  battRawMv = (int)lroundf(mv);
  if (mv < 2500 || mv > 4500) {          // 배터리가 없거나 선이 빠짐
    battMv = 0; battPct = -1; battBolt = false; battRingN = 0; cnt3 = 0;
    return;
  }
  bool busy = now - lastBusyAt < 2000;
  float a = battMv <= 0 ? 1.0f : (busy ? 0.02f : 0.15f);
  battMv += a * (mv - battMv);
  // 표시 % 는 2% 이상 바뀔 때만 바꾼다 (숫자가 왔다 갔다 하지 않게)
  int p = battPercentFromMv(battMv);
  if (battPct < 0 || abs(p - battPct) >= 2 || p == 0 || p == 100) battPct = p;

  // ---- 3초 최대값 -> 충전(번개) 판단 ----
  peak3 = (cnt3 == 0) ? battRawMv : max(peak3, battRawMv);
  if (++cnt3 < 3) return;
  cnt3 = 0;
  battRing[battRingHead] = peak3;
  battRingHead = (battRingHead + 1) % BATT_RING;
  if (battRingN < BATT_RING) battRingN++;
  int nowPk = peak3, ago30 = battRingAgo(10), ago5m = battRingAgo(BATT_RING - 1);
  int d30 = ago30 < 0 ? 0 : nowPk - ago30, d5m = ago5m < 0 ? 0 : nowPk - ago5m;
  bool idle = now - lastBusyAt > BOLT_IDLE_MS;
  if (!battBolt) {
    if (idle && ago30 >= 0 && d30 > BOLT_RISE_MV) { battBolt = true; Serial.printf("[BATT] 번개 켬 (30초 동안 +%dmV, 충전 시작으로 봄)\n", d30); }
    // 12-11 기록: 꽤 찬 배터리에 USB 를 꽂으면 1분에 3~4mV 씩만 올라서 30초 기준으로는 못 알아챔 -> 5분 동안 꾸준히 오르면 충전
    //  (모터를 멈춘 뒤 전압이 회복되는 것과 헷갈리지 않게 5분 넘게 쉰 때만)
    else if (now - lastBusyAt > 330000UL && ago5m >= 0 && d5m >= BOLT_SLOW_RISE_MV) { battBolt = true; Serial.printf("[BATT] 번개 켬 (5분 동안 +%dmV, 천천히 충전 중)\n", d5m); }
    // 쉬는 배터리는 꽉 차도 약 4.10V 까지. 4.12V 넘게 보이면 충전기(USB)가 꽂혀 있는 것
    else if (nowPk >= BOLT_ON_USB_MV) { battBolt = true; Serial.printf("[BATT] 번개 켬 (%dmV, USB 에 꽂혀 있음)\n", nowPk); }
  } else {
    if (ago30 >= 0 && d30 < -BOLT_FALL_MV) { battBolt = false; Serial.printf("[BATT] 번개 끔 (30초 동안 %dmV 떨어짐)\n", d30); }
    else if (nowPk < BOLT_FULL_MV && ago5m >= 0 && d5m <= 0) { battBolt = false; Serial.printf("[BATT] 번개 끔 (4.1V 아래, 5분 동안 안 오름 %+dmV)\n", d5m); }
  }
  battLogTick(now, nowPk);
  if (now - lastLog >= 30000) {          // 30초마다 시리얼 (기준값 맞추기용)
    lastLog = now;
    Serial.printf("[BATT] 3초최대 %d mV | 30초 %+d | 5분 %+d | 번개 %d | 쉬는중 %lu초 | 표시 %d%% | 기록 %s%lu분\n",
                  nowPk, d30, d5m, battBolt ? 1 : 0, idle ? (now - lastBusyAt) / 1000 : 0, battPct,
                  battLogOn ? "" : "안함 ", battLogOn ? (now - battLogStart) / 60000 : 0);
  }
}

// ---------- [방전 기록]  배터리 % 곡선을 이 배터리에 맞게 다시 만들기 위한 측정 ----------
//  켜져 있는 동안 늘 1분마다 "기록 시작 뒤 분, 걸러진 전압, 3초 최대값, 번개" 를 플래시(/batt_log.csv)에 적는다.
//  (충전 중에도 적는다 -> 충전 곡선도 같이 남음. 번개 칸 1 = 충전 중으로 본 줄)
//  지난 기록을 지우는 때는 딱 두 번:  ① 꽉 찬 배터리(3초 최대 4.1V 이상)로 켜졌을 때
//                                    ② 충전(번개)이 끝났는데 꽉 차 있을 때 = 다 충전하고 USB 를 뺐을 때
//  그 밖에(덜 찬 배터리로 켜짐 등)는 지우지 않고 "# 새 기록" 줄을 넣고 이어서 적는다.
//  -> 다 쓴 뒤 USB 를 꽂고 시리얼 모니터에 BLOG 를 보내면 출력. (다 충전하고 USB 를 빼기 전에 받기)
//  시리얼 명령: BLOG = 기록 보기,  BLOG CLEAR = 지우기
//  (처음 버전은 켤 때 한 번 읽은 값이 4.15V 를 넘어야만 시작해서, 켜는 순간 전압이 살짝 처지면 아예 안 적었음)
#define BATT_LOG_PATH "/batt_log.csv"
#define BATT_LOG_FULL_MV 4100
#define BATT_LOG_MAX_BYTES 150000          // 이보다 커지면 (USB 에 며칠 꽂아 둠 등) 지우고 새로
static void battLogBegin(unsigned long now, int pk, const char *why) {
  bool fresh = pk >= BATT_LOG_FULL_MV;
  bool tooBig = false;
  if (SPIFFS.exists(BATT_LOG_PATH)) {
    File t = SPIFFS.open(BATT_LOG_PATH, "r");
    if (t) { tooBig = t.size() > BATT_LOG_MAX_BYTES; t.close(); }
  }
  if (fresh || tooBig) SPIFFS.remove(BATT_LOG_PATH);
  bool isNew = !SPIFFS.exists(BATT_LOG_PATH);
  File f = SPIFFS.open(BATT_LOG_PATH, FILE_APPEND);
  if (!f) { battLogOn = false; Serial.println("[BLOG] 플래시에 쓸 수 없어요 -> 방전 기록 못 함"); return; }
  if (isNew) f.println("min,mv,peak_mv,bolt");
  f.printf("# 새 기록 (%s, 3초최대 %dmV)\n", why, pk);
  f.close();
  battLogOn = true; battLogStart = now; battLogLast = now - 60000;
  Serial.printf("[BLOG] 방전 기록 시작 (%s, %dmV) - %s\n", why, pk,
                fresh ? "꽉 찬 배터리라 지난 기록은 지움" : "지난 기록 뒤에 이어서 적음");
}
void battLogTick(unsigned long now, int pk) {   // 3초마다 (3초 최대값이 나올 때) 불림
  static bool booted = false, wasBolt = false;
  if (!spiffsReady) return;
  if (!booted) { booted = true; wasBolt = battBolt; battLogBegin(now, pk, "켜짐"); }
  else if (wasBolt && !battBolt) { wasBolt = false; if (pk >= BATT_LOG_FULL_MV) battLogBegin(now, pk, "충전 끝"); }
  wasBolt = wasBolt || battBolt;
  if (!battLogOn || now - battLogLast < 60000) return;
  battLogLast = now;
  File f = SPIFFS.open(BATT_LOG_PATH, FILE_APPEND);
  if (!f) return;
  f.printf("%lu,%d,%d,%d\n", (now - battLogStart) / 60000, (int)lroundf(battMv), pk, battBolt ? 1 : 0);
  f.close();
}

static void battLogSerialCommand() {
  static String line;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') { if (line.length() < 40) line += c; continue; }
    line.trim();
    if (line == "BLOG") {
      // SPIFFS 는 없는 파일을 "r" 로 열어도 빈 폴더처럼 열려 버리므로 있는지 먼저 확인
      File f = SPIFFS.exists(BATT_LOG_PATH) ? SPIFFS.open(BATT_LOG_PATH, "r") : File();
      if (!f) Serial.println("[BLOG] 기록이 없어요");
      else {
        Serial.println("[BLOG] ---- 시작 (이 줄부터 끝 줄까지 복사) ----");
        while (f.available()) Serial.write(f.read());
        f.close();
        Serial.println("[BLOG] ---- 끝 ----");
      }
    } else if (line == "BLOG CLEAR") {
      SPIFFS.remove(BATT_LOG_PATH);
      battLogOn = false;
      Serial.println("[BLOG] 기록을 지웠어요");
    }
    line = "";
  }
}

// OLED 맨 왼쪽 위: [배터리 그림] 85%   (가로 약 34점, 세로 7점 -> 눈·눈썹과 겹치지 않음)
void drawBatteryIcon() {
  if (battPct < 0) return;
  if (battBolt) {                                    // 충전 중이거나 충분함: 칸이 차오르는 그림 + 번개 (숫자 없음)
    display.fillRect(0, 0, 24, 8, SSD1306_BLACK);
    display.drawRect(0, 0, 12, 7, SSD1306_WHITE);
    display.fillRect(12, 2, 2, 3, SSD1306_WHITE);
    int w = (millis() / 400) % 11;
    if (w > 0) display.fillRect(1, 1, w, 5, SSD1306_WHITE);
    display.drawLine(20, 0, 17, 3, SSD1306_WHITE);   // 번개
    display.drawLine(17, 3, 20, 3, SSD1306_WHITE);
    display.drawLine(20, 3, 17, 6, SSD1306_WHITE);
    return;
  }
  bool low = battPct <= 15;
  if (low && (millis() / 500) % 2) return;          // 15% 이하이면 깜빡임
  display.fillRect(0, 0, 36, 8, SSD1306_BLACK);      // 아래 그림(내가 그린 얼굴 등)을 지우고 그 위에
  display.drawRect(0, 0, 12, 7, SSD1306_WHITE);      // 몸통
  display.fillRect(12, 2, 2, 3, SSD1306_WHITE);      // 꼭지
  int w = (battPct * 10 + 50) / 100;                 // 안쪽 칸 0~10
  if (w > 0) display.fillRect(1, 1, w, 5, SSD1306_WHITE);
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  display.setCursor(16, 0);
  display.print(battPct);
  display.print('%');
}

// =====================================================
// [OLED 지키기]  모터가 돌 때 전압이 출렁이거나 잡음이 I2C 선(SDA/SCL)에 섞이면
//  OLED 가 명령을 잘못 받아 꺼지거나(깜빡이다 까맣게) 대답을 안 할 수 있다.
//  - 2초마다 OLED 가 대답하는지 확인하고, 대답이 없으면 다시 켠다(초기화)
//  - 대답을 해도 화면이 꺼진 상태일 수 있어서 5초마다 "화면 켜기" 명령을 다시 보낸다
//  시리얼에 [OLED] 줄이 자주 찍히면 배선·전원 잡음을 의심하세요
// =====================================================
void oledWatchdog() {
  static unsigned long lastCheck = 0, lastWake = 0;
  static int fails = 0;
  unsigned long now = millis();
  if (now - lastCheck < 2000) return;
  lastCheck = now;
  Wire.beginTransmission(OLED_ADDRESS);
  uint8_t err = Wire.endTransmission();
  if (err != 0 || !oledOk) {
    fails++;
    Serial.printf("[OLED] 대답 없음(오류 %d, %d번째) -> 다시 켭니다\n", err, fails);
    oledOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS, true, false);   // Wire 는 다시 시작하지 않음
    if (oledOk) { oledFastRefresh(); Serial.println("[OLED] 다시 켜짐"); }
    return;
  }
  if (now - lastWake >= 5000) {
    lastWake = now;
    display.ssd1306_command(0x8D); display.ssd1306_command(0x14);   // 화면 전압 만드는 회로 켜기
    display.ssd1306_command(0xAF);                                  // 화면 켜기
  }
}

// (12/16) 폰 카메라로 찍을 때 화면이 울렁거리는(줄이 흐르는) 것 줄이기:
//  OLED 는 한 줄씩 빠르게 다시 그리는데(기본 약 100번/초), 폰 카메라도 위에서부터 한 줄씩 찍어서 둘이 엇갈리면 줄무늬가 흐름.
//  화면 다시 그리는 속도를 가장 빠르게(0xF0) 해서 줄무늬를 가늘고 덜 보이게 함. 프리차지를 길게 해서 밝기 떨어짐도 줄임
void oledFastRefresh() {
  display.ssd1306_command(0xD5); display.ssd1306_command(0xF0);   // 화면 그리는 시계: 가장 빠르게 (기본 0x80)
  display.ssd1306_command(0xD9); display.ssd1306_command(0xF1);   // 프리차지 (기본값과 같게 유지)
}

void drawGurumiFace(bool shock, bool tilted, bool closed, int px, int py) {
  if (gs.face == 3 && myFacesValid) {                   // 내가 그린 얼굴: 기쁨 / 놀람 / 졸림
    unsigned long now = millis();
    if (motorsRunning || tilted) lastActivityAt = now;
    int k = shock ? 1 : ((long)(now - lastActivityAt) > (long)MY_FACE_SLEEPY_MS ? 2 : 0);
    int ox = (shock || k == 2) ? 0 : px, oy = (shock || k == 2) ? 0 : py;
    display.drawBitmap(ox, oy, (k == 0 && closed) ? myBlink : myFaces[k], 128, 64, SSD1306_WHITE);   // 기쁨 얼굴은 깜빡임 (G-세팅 깜빡임 켜짐일 때)
    return;
  }
  int lx = 64 - gs.gap / 2, rx = 64 + gs.gap / 2;
  int es = gs.eye;
  if (gs.face == 1) {                                   // 눈만
    int w = es, h = es, cy = 32;
    if (shock) { w = 44; h = 44; }
    else if (tilted) { h = es * 6 / 10; }
    int ox = shock ? 0 : px, oy = shock ? 0 : py;
    drawEye(lx + ox, cy + oy, w, h, 0, 0, closed && !shock, 0);
    drawEye(rx + ox, cy + oy, w, h, 0, 0, closed && !shock, 0);
  } else if (gs.face == 2) {                            // 눈썹
    int w = es, h = min(es, 30), cy = 33;
    if (shock) { w = 42; h = 30; cy = 34; }
    else if (tilted) { w = es - 4; h = min(es, 30) - 5; }
    int pr = shock ? min(gs.pupil, 6) : gs.pupil;
    drawEye(lx, cy, w, h, shock ? 0 : px, shock ? 0 : py, closed && !shock, pr);
    drawEye(rx, cy, w, h, shock ? 0 : px, shock ? 0 : py, closed && !shock, pr);
    int by = cy - h / 2 - 6 - (shock ? 4 : (tilted ? 2 : 0));
    if (by < 1) by = 1;
    int bk = shock ? 2 : gs.brow;
    int hw = w / 2 - 2;
    drawBrow(lx, by, hw, bk, +1);
    drawBrow(rx, by, hw, bk, -1);
    drawMouth(shock ? 4 : (tilted ? 3 : gs.mouth), shock ? 56 : 55);
  } else {                                              // 기본
    int w = es, h = es, cy = 29;
    if (shock) { w = 42; h = 42; cy = 27; }
    else if (tilted) { w = es - 4; h = es - 7; }
    drawEye(lx, cy, w, h, shock ? 0 : px, shock ? 0 : py, closed && !shock, gs.pupil);
    drawEye(rx, cy, w, h, shock ? 0 : px, shock ? 0 : py, closed && !shock, gs.pupil);
    if (shock) display.drawCircle(64, 56, 5, SSD1306_WHITE);
    else drawMouth(tilted ? 3 : gs.mouth, 55);
  }
  if (shock) display.drawChar(120, 0, '!', SSD1306_WHITE, SSD1306_BLACK, 1);
}

// ---------- [연결 표시] ----------
// 블루투스 모양(룬)을 (cx, cy) 가운데에 그린다. s = 크기(세로 길이의 1/4), thick = 굵기
void drawBtRune(int cx, int cy, int s, int thick) {
  for (int t = 0; t < thick; t++) {
    int x = cx + t;
    display.drawLine(x, cy - 2 * s, x, cy + 2 * s, SSD1306_WHITE);              // 세로 줄
    display.drawLine(x, cy - 2 * s, x + s, cy - s, SSD1306_WHITE);              // 위 꺾쇠
    display.drawLine(x + s, cy - s, x - s, cy + s, SSD1306_WHITE);
    display.drawLine(x, cy + 2 * s, x + s, cy + s, SSD1306_WHITE);              // 아래 꺾쇠
    display.drawLine(x + s, cy + s, x - s, cy - s, SSD1306_WHITE);
  }
}
// 연결됨: 블루투스 모양 + 퍼지는 물결 + 체크 /  끊김: 블루투스 모양 + X
void drawLinkScreen(unsigned long now) {
  display.clearDisplay();
  long left = (long)(bleLinkShowUntil - now);
  if (bleLinkShowOn) {
    drawBtRune(40, 28, 9, 3);
    int waves = ((1800 - left) / 200) % 4;                  // 물결이 하나씩 퍼짐
    for (int i = 1; i <= waves; i++) display.drawCircleHelper(54, 28, 2 + i * 5, 0x2 | 0x4, SSD1306_WHITE);   // 오른쪽 반원
    for (int t = 0; t < 3; t++) {                           // 체크
      display.drawLine(92, 30 + t, 99, 37 + t, SSD1306_WHITE);
      display.drawLine(99, 37 + t, 114, 20 + t, SSD1306_WHITE);
    }
  } else {
    drawBtRune(48, 28, 9, 3);
    for (int t = 0; t < 3; t++) {                           // X
      display.drawLine(80 + t, 18, 98 + t, 36, SSD1306_WHITE);
      display.drawLine(98 + t, 18, 80 + t, 36, SSD1306_WHITE);
    }
  }
  display.setTextSize(1);
  display.setTextColor(SSD1306_WHITE);
  const char *txt = bleLinkShowOn ? "CONNECTED" : "DISCONNECTED";
  display.setCursor((128 - (int)strlen(txt) * 6) / 2, 54);
  display.print(txt);
}
// 연결되어 있는 동안 얼굴 화면 오른쪽 위에 작은 블루투스 표시 (가로 7점 x 세로 9점)
void drawBtIconSmall() {
  if (!deviceConnected) return;
  display.fillRect(120, 0, 8, 10, SSD1306_BLACK);
  drawBtRune(123, 4, 2, 1);
}

void drawFace() {
  unsigned long now = millis();
  if (smileUntil != 0) {
    if ((long)(now - smileUntil) < 0) { drawSmileFace(); return; }
    smileUntil = 0;
  }
  if (bleLinkShowUntil != 0) {                // 방금 연결됨 / 끊김
    if ((long)(now - bleLinkShowUntil) < 0) {
      drawLinkScreen(now);
      display.display();
      if (bleLinkSoundPending) { bleLinkSoundPending = false; sound(HAPPY); }
      return;
    }
    bleLinkShowUntil = 0;
  }
  display.clearDisplay();

  if (shockDetected) {
    drawGurumiFace(true, false, false, 0, 0);
    display.display();

    static unsigned long lastShockSoundTime = 0;
    if (now - lastShockSoundTime > SHOCK_COOLDOWN) {
      lastShockSoundTime = now;
      sound(UH_OH);
    }
    return;
  }

  // 녹음 모드 또는 텍스트/BLE AI 수신 중일 때 OLED 출력
  if (isRecordingMode || (now < overlayUntil && overlayText.length() > 0)) {
    display.setTextColor(SSD1306_WHITE);
    String txtToShow = (overlayText.length() > 0) ? overlayText : "recording...";
    display.setTextSize(txtToShow.length() <= 10 ? 2 : 1);
    display.setCursor(0, 20);
    display.println(txtToShow);
    display.display();
    return;
  } else {
    overlayText = "";
  }

  if (oledImgOn) {                // 블록 코딩에서 보낸 그림 (원래 얼굴로 돌릴 때까지)
    display.drawBitmap(0, 0, oledImg, 128, 64, SSD1306_WHITE);
    display.display();
    return;
  }

  bool tilted = gs.gyro && (fabs(pitchDeg) > 15 || fabs(rollDeg) > 15);

  if (!gs.blink) {
    blinking = false;
  } else {
    if (!blinking && now >= nextBlink) {
      blinking = true;
      blinkStart = now;
    }
    if (blinking && now - blinkStart >= 150) {
      blinking = false;
      nextBlink = now + random(2500, 5000);
    }
  }

  if (gs.gyro) {
    pupilX = constrain((int)(rollDeg / 45.0 * 5.0), -5, 5);
    pupilY = constrain((int)(pitchDeg / 45.0 * 5.0), -5, 5);
  } else {
    pupilX = 0; pupilY = 0;
  }

  drawGurumiFace(false, tilted, blinking, pupilX, pupilY);
  drawBatteryIcon();
  drawBtIconSmall();
  display.display();
}


void setup() {
  // 모터 핀을 제일 먼저 LOW 로 (새 PCB: 왼쪽 바퀴 IN1 = D6 = GPIO43 은 원래 시리얼(UART0 TX) 핀이라
  // 전원을 켠 직후 HIGH 로 떠 있고 부팅 글자가 나가서, 그대로 두면 켜지는 순간 왼쪽 바퀴가 움찔하거나 돈다)
  pinMode(MOTOR_A1, OUTPUT); digitalWrite(MOTOR_A1, LOW);
  pinMode(MOTOR_A2, OUTPUT); digitalWrite(MOTOR_A2, LOW);
  pinMode(MOTOR_B1, OUTPUT); digitalWrite(MOTOR_B1, LOW);
  pinMode(MOTOR_B2, OUTPUT); digitalWrite(MOTOR_B2, LOW);
  Serial.begin(115200);
  Serial.println("[BOOT] 구루미 펌웨어 (터치 짧은 주행 P: 명령 지원)");
  Serial.printf("[BOOT] 재시작 원인 코드=%d  (1=전원켬 3=소프트 4=오류(panic) 15=전압부족(brownout))\n", (int)esp_reset_reason());
  pinMode(SPKR, OUTPUT);

  commandQueue = xQueueCreate(10, sizeof(CommandPacket));

  if (commandQueue == nullptr) {
    Serial.println("[오류] BLE 명령 큐 생성 실패");
  }

  pinMode(MOTOR_A1, OUTPUT); pinMode(MOTOR_A2, OUTPUT);
  pinMode(MOTOR_B1, OUTPUT); pinMode(MOTOR_B2, OUTPUT);
  pinMode(LIGHT_PIN, OUTPUT);
  analogWrite(LIGHT_PIN, 0);       // 라이트는 꺼진 채로 시작

  motorMutex = xSemaphoreCreateMutex();
  esp_timer_create_args_t driveArgs = {};
  driveArgs.callback = &onDriveTimer;
  driveArgs.name = "drive";
  if (esp_timer_create(&driveArgs, &driveTimer) != ESP_OK) driveTimer = nullptr;

  pinMode(USER_LED, OUTPUT);
  digitalWrite(USER_LED, HIGH);
  analogSetPinAttenuation(BATT_PIN, ADC_11db);   // 배터리 전압 읽기 (0~약 3.1V 범위)
  updateBattery();

  // Seeed Studio 공식 오디오 라이브러리로 온보드 PDM 디지털 마이크(IO42 CLK, IO41 DATA) 가동
  initI2sPdmMicrophone();
  kwsModelMutex = xSemaphoreCreateMutex();
  gsLoad();                  // G-세팅 값 불러오기 (자이로/부저/마이크 켜짐, 얼굴 모양)

  // SPIFFS 파일 시스템 초기화 (AI 모델 저장용)
  if (SPIFFS.begin(true)) {
    spiffsReady = true;
    Serial.println("[SPIFFS] AI 모델 플래시 파일시스템 준비 완료!");
    loadModelFromSpiffs();   // 이전에 배포받은 모델이 있으면 바로 사용
  }
  kwsStart();                // "구루미" 음성 인식 시작 (모델이 없으면 모델이 올 때까지 대기)

  BLEDevice::init(GURUMI_BLE_NAME);
  BLEDevice::setMTU(247);

  BLEServer *pServer = BLEDevice::createServer();
  pServer->setCallbacks(new MyServerCallbacks());

  BLEService *pService = pServer->createService(SERVICE_UUID);

  BLECharacteristic *pCharacteristic = pService->createCharacteristic(
          CHARACTERISTIC_UUID,
          BLECharacteristic::PROPERTY_READ |
          BLECharacteristic::PROPERTY_WRITE |
          BLECharacteristic::PROPERTY_WRITE_NR      // 주행 명령용 "응답 없는 쓰기" (햄스터봇 방식)
  );

  pCharacteristic->addDescriptor(new BLE2902());
  pCharacteristic->setCallbacks(new MyCallbacks());

  // BLE 오디오 전용 Notify 특성 생성
  pAudioCharacteristic = pService->createCharacteristic(
          AUDIO_CHAR_UUID,
          BLECharacteristic::PROPERTY_NOTIFY
  );
  pAudioCharacteristic->addDescriptor(new BLE2902());

  pService->start();

  BLEAdvertising *pAdvertising = BLEDevice::getAdvertising();
  pAdvertising->addServiceUUID(SERVICE_UUID);
  pAdvertising->setScanResponse(false);
  pAdvertising->setMinInterval(0x020);
  pAdvertising->setMaxInterval(0x040);
  pAdvertising->start();

  Serial.println("\n[시스템] 안드로이드 맞춤형 BLE 'Gurumi' 가 준비되었습니다!");

  Wire.begin(OLED_SDA, OLED_SCL);
  Wire.setClock(400000);

  oledOk = display.begin(SSD1306_SWITCHCAPVCC, OLED_ADDRESS);
  if (!oledOk) Serial.println("[OLED] 화면을 찾지 못했어요 (선·전원 확인). 2초마다 다시 시도합니다");
  if (oledOk) {
    oledFastRefresh();
    display.clearDisplay();
    display.setTextColor(SSD1306_WHITE);
    display.setTextSize(1);
    display.setCursor(18, 25);
    display.println("GURUMI START");
    display.display();
    delay(800);
  }

  if (mpu.begin(0x68, &Wire)) {
    mpuReady = true;
    mpu.setAccelerometerRange(MPU6050_RANGE_8_G);
    mpu.setGyroRange(MPU6050_RANGE_500_DEG);
    mpu.setFilterBandwidth(MPU6050_BAND_21_HZ);
    // 자이로 영점 잡기 (켤 때 가만히 두세요). 그 뒤에도 멈춰 있을 때마다 조금씩 다시 맞춘다
    float sum = 0; int n = 0;
    for (int i = 0; i < 150; i++) {
      sensors_event_t a, g, t;
      mpu.getEvent(&a, &g, &t);
      sum += g.gyro.z * 57.29578f; n++;
      delay(4);
    }
    gyroBiasZ = n ? sum / n : 0;
    Serial.printf("[GYRO] 영점 %.2f 도/초\n", gyroBiasZ);
  }

  randomSeed(micros());
  nextBlink = millis() + 2000;
}

void loop() {
  unsigned long now = millis();

  updateUserLed();

  CommandPacket packet;

  while (commandQueue != nullptr &&
         xQueueReceive(commandQueue, &packet, 0) == pdTRUE) {
    currentCmdGen = packet.gen;
    handleCommand(String(packet.cmd));
  }
  updateVision();
  if (visionActive) updateVision();   // 눈을 켠 동안에는 사진 요청을 한 번 더 확인 (대기 시간 줄이기)

  // 녹음 모드일 때만 마이크를 읽어 BLE 로 보낸다 (평상시 마이크는 kwsMicTask 가 읽음)
  processMicSamplingAndAudioStream();

  if (kwsHeard) {            // 추론 태스크가 "구루미"를 알아들었다고 알려줌
    kwsHeard = false;
    if (gs.mic && gs.kws) onGurumiHeard();   // G-세팅에서 마이크나 "구루미" 판별을 끄면 반응하지 않음
  }

  if (gsDirty && millis() - gsDirtyAt > 1500) {   // G-세팅 값은 마지막으로 바뀐 뒤 1.5초 지나서 한 번만 저장
    gsDirty = false;
    gsSave();
  }

  static unsigned long lastSensorRead = 0;
  bool stepping = stepActive || stepQCount > 0;
  if (now - lastSensorRead >= (stepping ? 3UL : 10UL)) {   // 칸 가기·돌기 중에는 자이로를 더 자주 읽는다
    lastSensorRead = now;
    readMPU6050();
  }
  updateStep();
  if (!stepping) updateBattery();          // 1초에 한 번 (칸 가기·돌기 중에는 자이로를 먼저)
  oledWatchdog();                          // 2초에 한 번 OLED 가 살아 있는지 확인
  battLogSerialCommand();                  // 시리얼 BLOG / BLOG CLEAR (방전 기록)

  // 방향 알림 (시리얼에는 찍지 않음: 초당 20번이라서)
  if ((long)(yawStreamUntil - now) > 0 && now - lastYawSent >= YAW_STREAM_MS && deviceConnected && pAudioCharacteristic != nullptr) {
    lastYawSent = now;
    char r[24];
    snprintf(r, sizeof(r), "GM:YAW:%ld", (long)lroundf(yawDeg * 10.0f));
    pAudioCharacteristic->setValue((uint8_t *)r, strlen(r));
    pAudioCharacteristic->notify();
  }

  // 녹음 중에는 OLED 갱신(I2C 전송 약 25ms)이 마이크 버퍼를 넘치게 하므로 0.5초에 한 번만 갱신
  // 눈(카메라)을 켠 동안에는 OLED 갱신(약 25ms 동안 loop 가 멈춤)을 줄여서 사진 요청에 더 빨리 대답한다
  // 칸 가기·돌기 중에도 줄인다 (그동안 자이로를 못 읽으면 각도가 틀어짐)
  unsigned long frameInterval = isRecordingMode ? 500 : (visionActive ? 150 : (stepping ? 150 : 40));
  if (now - lastFrame >= frameInterval) {
    lastFrame = now;
    drawFace();
  }
}
