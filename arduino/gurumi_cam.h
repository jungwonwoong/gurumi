// =====================================================================
// gurumi_cam.h / gurumi_cam.cpp
//  카메라 코드는 별도 파일로 분리했다.
//  (esp_camera 의 sensor_t 와 Adafruit_MPU6050 의 sensor_t 가 이름이 같아서
//   한 파일에서 같이 include 하면 컴파일 오류가 난다)
// =====================================================================
#pragma once
#include <WebServer.h>

bool gurumiCamInit();                       // 카메라 시작 (PSRAM 필요). 성공하면 true
void gurumiCamStop();                       // 카메라 끄기
bool gurumiCamReady();
void gurumiCamHandleJpg(WebServer &server); // /jpg 요청에 사진 한 장을 보낸다
