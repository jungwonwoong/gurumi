# ☁️ Gurumi Rover

<img width="200" height="191" alt="Gurumi Photo 02" src="https://github.com/user-attachments/assets/e457185f-40f3-4f22-baca-09668b881189" />
<img width="200" height="191" alt="Gurumi Photo 01" src="https://github.com/user-attachments/assets/2895c997-5587-4319-8e5d-40475935f619" />
<img width="200" height="191" alt="Gurumi Photo 00" src="https://github.com/user-attachments/assets/7dd6b039-9bf0-4f99-a960-1faf3317d746" />

**A tiny tracked classroom robot on a XIAO ESP32-S3 Sense — voice, camera vision, block coding and a 3D simulator**

Gurumi (구루미) is a small tracked rover built for school classes. Its job isn't to be a useful gadget: it's meant to help kids get comfortable with AI. Kids *teach* the robot (their own voice, their own name tag), watch where it fails, and learn that a clear, well-structured instruction gets a better result.

The physical robot, the Android app and the web simulator work together, so students can start in the browser and move on to the real robot.

---

## ✨ What it can do

- **Wake word that only answers its owner** — the Android app records voice samples over BLE (ADPCM), trains a tiny keyword model *on the phone* (MFCC shared by the app and the firmware), and sends the model back to the robot over BLE. Three classes: `gurumi`, `noise`, `unknown`. A friend calling "Gurumi" is trained as `unknown`, so each robot answers only its owner.
- **Find the owner** — when called, Gurumi spins until the camera sees the student's colored name tag, then stops and smiles on the OLED.
- **Voice commands** — "go forward two cells", "turn right 10 degrees", "show a heart"… The phone parses the sentence and runs it step by step.
- **Camera driving** — the robot opens its own Wi-Fi AP and streams frames to the phone. The phone builds a top-view map of the road from a single camera and plans around small obstacles (stop → look → pivot → go).
- **Grid moves by watching the lines** — on an 80 mm grid mat, "move one cell" and "turn" use the white lines in the camera image instead of wheel timing.
- **Self-calibration stored on the robot** — turn overshoot, wheel imbalance, camera tilt and offset are learned while driving and saved in the ESP32's NVS, so any phone that connects uses the right values for that robot.
- **Block coding** — Blockly on the phone drives the real robot; the same style of blocks runs in the 3D simulator.
- **Simulator & multiplayer** — a Three.js + cannon-es simulator with map editing, plus a multiplayer room over a small Node.js relay.

---

## 🎮 Try it in the browser

| Simulator | Description | Run |
|---|---|---|
| ⌨️ Keyboard & smartphone control | Drive a 3D Gurumi with the keyboard, or scan the QR code and use your phone as a controller | [Open simulator](https://gurumi.dothome.co.kr/gurumi_pc_smart.html) |
| 🧩 Block coding | Stage-based courses: stack blocks to reach the finish | [Open block coding](https://gurumi.dothome.co.kr/gurumi_blockly_sim.html) |

The simulator includes a robot-camera preview, so camera blocks (color detection, road following, obstacles) can be tried without hardware.

---

## 🛠️ Hardware

| Component | Purpose |
|---|---|
| Seeed XIAO ESP32-S3 Sense | Main MCU, BLE + Wi-Fi, PDM microphone, OV2640 camera (120° lens) |
| DRV8833 motor driver | Left / right DC gear motors |
| Two DC gear motors + rubber O-ring tracks | Tank-style drive, turns in place |
| MPU6050 (GY-521) | Gyro for turning and heading hold |
| SSD1306 0.96" OLED (128×64) | Face, emoji, battery and connection status |
| Buzzer, front LED | Sounds and "headlight" |
| 3.7 V 500 mAh LiPo + switch | Power (charged through the XIAO's USB-C / VBUS) |

Footprint: about **40 × 50 mm**. The body is 3D-printed.

### Pin map

| XIAO pin | Use |
|---|---|
| D0 | Front LED |
| D6 (GPIO43), D1, D2, D3 | DRV8833 IN1–IN4 |
| D4 / D5 | I²C SDA / SCL (OLED + MPU6050) |
| D10 (GPIO9) | Battery voltage (2 × 220 kΩ divider) |
| D8, D9 | Spare, on the harness connector (servo etc.) |
| VBUS / GND | Charging contacts for the planned docking station |

<img width="2362" height="1672" alt="SCH_Gurumi_1-P1_2026-10-30" src="https://github.com/user-attachments/assets/65e2acd7-8f10-4385-b708-19e6b658add4" />

### Notes from building it
- The Sense board's SD-card pull-ups interfere with D10, so **J3 is cut and R4–R6 (4.7 kΩ) are removed** for battery sensing.
- A camera flex cable that is bent repeatedly can fail **only at boot** while video works fine once running — the camera is now mounted fixed and straight ahead.
- Phone cameras show rolling bands when filming the SSD1306; raising its display clock (`0xD5 → 0xF0`) helps a lot.
- BLE service discovery took ~12 s on some phones; the app now shows "connected" immediately and does discovery/MTU afterwards.

---

## 📁 Repository

| Path | Contents |
|---|---|
| `arduino/Gurumi_BLE_Audio_Collector.ino` | Main firmware (motors, gyro, OLED, BLE commands, audio, camera AP, keyword spotting, learned-value storage) |
| `arduino/gurumi_kws.h`, `gurumi_audio_match.h` | Keyword-spotting model runtime and audio features |
| `arduino/gurumi_cam.cpp/.h` | Camera setup and streaming |
| `arduino/pitches.h` | Buzzer notes |

Built with Arduino IDE, ESP32 core 3.3.x.
The Android app (Kotlin) and the web simulator pages are not in this repository yet.

---

## 🗺️ Roadmap

- [x] Hardware design, PCB, and physical assembly
- [x] Keyboard, smartphone and block-coding simulators
- [x] Motor control, gyro turning and heading hold
- [x] OLED face, emoji and status display
- [x] Voice data collection over BLE and on-phone wake-word training
- [x] Camera: owner finding, color detection, road following
- [x] Top-view mapping and obstacle avoidance
- [x] Grid-cell moves and turns using line detection
- [x] Per-robot calibration stored on the robot
- [ ] Auto-docking charging station
- [ ] Physical AI: controlling Gurumi with a large language model

---

## 📸 Build Log

**PCB**

<img width="1000" height="723" alt="3D_PCB1_1_2026-12-27" src="https://github.com/user-attachments/assets/dc656f8b-9dae-4be3-a739-6fbe253ad236" />
<img width="500" height="533" alt="3D_PCB1_1_2026-12-271" src="https://github.com/user-attachments/assets/aaa05a2a-fdd7-4d3b-be4b-1a69522158b2" />

Gerber files: [Gerber_PCB1_1_2026-12-27.zip](https://github.com/user-attachments/files/36890029/Gerber_PCB1_1_2026-12-27.zip)

**The real Gurumi**

<img width="1000" height="903" alt="20261212_213826 (1)" src="https://github.com/user-attachments/assets/466c37c2-896d-4fbe-b767-1d6ad9ce7b22" />

**Autonomous driving test**

https://github.com/user-attachments/assets/a3d4b6d4-af52-44f7-abc0-165a66b082a4

---

## 🎓 Learning path

1. **Connect** — phone, PC and robot are linked by Bluetooth, Wi-Fi, mic, screen and sensors: they are all one system.
2. **Owner** — teach Gurumi your voice and your name tag, and retrain it when it gets confused.
3. **Code** — block coding in the simulator, then on the real robot; later, a single "prompt" block that takes plain sentences.
4. **AI** — machine learning with your own data, autonomous driving, and finally controlling Gurumi with a large language model.

---

## 🤝 About

Gurumi is being built for after-school robotics and AI classes in Korea. Hardware, firmware, app and simulator are all developed together, and the trial-and-error is part of the lesson.

Questions and feedback are welcome — please open an issue.
