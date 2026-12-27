#include <Arduino.h>
#include "esp_camera.h"
#include "gurumi_cam.h"

// XIAO ESP32-S3 Sense 카메라 핀 (Seeed 공식)
#define CAM_PIN_PWDN  -1
#define CAM_PIN_RESET -1
#define CAM_PIN_XCLK  10
#define CAM_PIN_SIOD  40
#define CAM_PIN_SIOC  39
#define CAM_PIN_D7    48
#define CAM_PIN_D6    11
#define CAM_PIN_D5    12
#define CAM_PIN_D4    14
#define CAM_PIN_D3    16
#define CAM_PIN_D2    18
#define CAM_PIN_D1    17
#define CAM_PIN_D0    15
#define CAM_PIN_VSYNC 38
#define CAM_PIN_HREF  47
#define CAM_PIN_PCLK  13

// [사진 크기/화질]  FPS 를 더 올리고 싶으면 여기를 바꿔 보세요.
//  CAM_FRAME_SIZE   : FRAMESIZE_QVGA(320x240, 지금) / FRAMESIZE_HQVGA(240x176) / FRAMESIZE_QQVGA(160x120, 가장 빠름)
//  CAM_JPEG_QUALITY : 숫자가 클수록 사진이 작아져서 빨리 간다 (10~63). 명찰 색 찾기에는 15 정도면 충분
#define CAM_FRAME_SIZE   FRAMESIZE_QVGA
#define CAM_JPEG_QUALITY 15
#define CAM_VFLIP        0       // 1 = 사진 위아래 뒤집기
#define CAM_HMIRROR      1       // 1 = 사진 좌우 뒤집기
#define CAM_LOG_EVERY    20      // 시리얼 로그는 20장에 한 번만 (매번 찍으면 그만큼 느려짐)

static bool s_ready = false;

bool gurumiCamReady() { return s_ready; }

bool gurumiCamInit() {
  if (s_ready) return true;
  if (!psramFound()) return false;                      // PSRAM 이 꺼져 있으면 시작하지 않는다
  camera_config_t c = {};
  c.ledc_channel = LEDC_CHANNEL_7;                      // 모터 PWM 과 겹치지 않게 끝쪽 채널/타이머 사용
  c.ledc_timer   = LEDC_TIMER_3;
  c.pin_d0 = CAM_PIN_D0; c.pin_d1 = CAM_PIN_D1; c.pin_d2 = CAM_PIN_D2; c.pin_d3 = CAM_PIN_D3;
  c.pin_d4 = CAM_PIN_D4; c.pin_d5 = CAM_PIN_D5; c.pin_d6 = CAM_PIN_D6; c.pin_d7 = CAM_PIN_D7;
  c.pin_xclk = CAM_PIN_XCLK; c.pin_pclk = CAM_PIN_PCLK; c.pin_vsync = CAM_PIN_VSYNC; c.pin_href = CAM_PIN_HREF;
  c.pin_sccb_sda = CAM_PIN_SIOD; c.pin_sccb_scl = CAM_PIN_SIOC;
  c.pin_pwdn = CAM_PIN_PWDN; c.pin_reset = CAM_PIN_RESET;
  c.xclk_freq_hz = 20000000;
  c.pixel_format = PIXFORMAT_JPEG;                      // 카메라가 직접 JPEG 로 압축 (전송량 작음)
  c.frame_size   = CAM_FRAME_SIZE;
  c.jpeg_quality = CAM_JPEG_QUALITY;                    // 숫자가 작을수록 고화질
  c.fb_count     = 2;
  c.fb_location  = CAMERA_FB_IN_PSRAM;
  c.grab_mode    = CAMERA_GRAB_LATEST;                  // 항상 가장 최근 사진
  esp_err_t err = esp_camera_init(&c);
  if (err != ESP_OK) {
    Serial.printf("[CAM] 초기화 실패 0x%x\n", err);
    return false;
  }
  // 카메라가 거꾸로 달려 있어서 사진이 상하좌우로 뒤집혀 나온다 -> 센서에서 바로 돌려 놓는다 (180도 회전)
  //  다시 뒤집히면 아래 두 값을 0 으로 바꾸세요. (상하만: VFLIP, 좌우만: HMIRROR)
  sensor_t *sen = esp_camera_sensor_get();
  if (sen) {
    sen->set_vflip(sen, CAM_VFLIP);
    sen->set_hmirror(sen, CAM_HMIRROR);
  }
  s_ready = true;
  for (int i = 0; i < 2; i++) {                         // 노출이 자리잡을 때까지 처음 사진 버리기
    camera_fb_t *fb = esp_camera_fb_get();
    if (fb) esp_camera_fb_return(fb);
  }
  return true;
}

void gurumiCamStop() {
  if (s_ready) { esp_camera_deinit(); s_ready = false; }
}

static int s_fails = 0;

void gurumiCamHandleJpg(WebServer &server) {
  uint32_t t0 = millis();
  camera_fb_t *fb = esp_camera_fb_get();
  uint32_t tGrab = millis() - t0;
  if (!fb) {
    s_fails++;
    Serial.printf("[CAM] 사진 얻기 실패 #%d (%lu ms 걸림)\n", s_fails, (unsigned long)tGrab);
    server.send(503, "text/plain", "no frame");
    if (s_fails >= 3) {                     // 카메라가 멈춘 것으로 보고 다시 시작
      Serial.println("[CAM] 카메라 재시작");
      gurumiCamStop();
      delay(150);
      gurumiCamInit();
      s_fails = 0;
    }
    return;
  }
  s_fails = 0;
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("Access-Control-Allow-Origin", "*");   // 블록코딩 웹페이지가 사진 색을 읽을 수 있게 (카메라 블록)
  server.setContentLength(fb->len);
  server.send(200, "image/jpeg", "");
  uint32_t t1 = millis();
  size_t w = server.client().write(fb->buf, fb->len);
  static uint32_t s_count = 0, s_lastLog = 0;
  s_count++;
  if (s_count % CAM_LOG_EVERY == 1) {
    uint32_t now = millis();
    float fps = (s_lastLog && now > s_lastLog) ? (CAM_LOG_EVERY * 1000.0f / (now - s_lastLog)) : 0;
    s_lastLog = now;
    Serial.printf("[JPG] %u바이트 (촬영 %lu ms, 전송 %lu ms, 보낸양 %u)  약 %.1f FPS\n", (unsigned)fb->len,
                  (unsigned long)tGrab, (unsigned long)(millis() - t1), (unsigned)w, fps);
  }
  esp_camera_fb_return(fb);
}
