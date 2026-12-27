# ☁️ Gurumi Rover

<img width="200" height="191" alt="Gurumi Photo 02" src="https://github.com/user-attachments/assets/e457185f-40f3-4f22-baca-09668b881189" />
<img width="200" height="191" alt="Gurumi Photo 01" src="https://github.com/user-attachments/assets/2895c997-5587-4319-8e5d-40475935f619" />
<img width="200" height="191" alt="Gurumi Photo 00" src="https://github.com/user-attachments/assets/7dd6b039-9bf0-4f99-a960-1faf3317d746" />

**A small tracked rover project for simulation, robot control, computer vision, and Physical AI**

Gurumi is a small tracked rover project that you build yourself. It combines hardware construction with a web-based 3D simulator. Its goal is to enable step-by-step development of robot control with a keyboard, block coding, or a smartphone, as well as camera-based object recognition and autonomous navigation.

We are currently developing a web simulator and basic hardware design. PCB manufacturing and physical assembly are being prepared. The final goal is to build a **Physical AI rover** that can recognize its surroundings, make decisions, and move independently.

---

## 🚀 Project Overview

Gurumi is not just a project for building a robot that moves.

It connects the rover's hardware, sensors, motor control, 3D simulation, and programming environment in one project. This makes it possible to experiment directly with how the robot moves, recognizes its surroundings, and behaves autonomously.

The project is first being developed as a way to control a virtual Gurumi from a web browser. It will then be connected to real hardware and expanded with intelligent driving features.

### 🎮 Try the Gurumi Simulators

You can control Gurumi through three different web simulators.

| Control method | Description | Run |
|---|---|---|
| ⌨️ Keyboard and smartphone control | Move a 3D Gurumi directly with a keyboard | [Open simulator](https://gurumi.dothome.co.kr/gurumi_pc_smart.html) |
| 🧩 Block coding | Combine blocks to program the Gurumi's behavior | [Open block coding](https://gurumi.dothome.co.kr/gurumi_blockly_sim.html) |

These environments let you experiment with both direct control and program-designed operation.

---

## ✨ Main Development Goals

- **3D simulation:** Experiment with driving and control behavior in the web before building the real rover.
- **Multiple control methods:** Develop keyboard, block-coding, and smartphone control environments.
- **Physical rover:** Build a real, moving Gurumi using a compact PCB and electronic components.
- **Sensor-based control:** Use tilt and motion data from a gyroscope sensor to determine the rover's state.
- **Camera-based recognition:** Use camera images for object detection and environmental awareness.
- **Autonomous navigation:** Detect and avoid obstacles and move independently.
- **Physical AI:** Recognize the environment through sensors and a camera, make decisions, and translate them into real robot movement.

---

## 🛠️ Hardware Design

The first hardware version is being designed as a small tracked rover.

At present, we are manufacturing a test PCB using modules to verify each component and accelerate development. After testing, we plan to review integrated, smaller-scale circuitry.

### Main Components

| Component | Purpose |
|---|---|
| XIAO ESP32-S3 | Rover control and sensor data processing |
| DRV8833 motor driver module | Control of the left and right DC motors |
| MPU6050 (GY-521) | Acceleration and angular velocity measurement |
| SSD1306 0.96-inch OLED | Display of the Gurumi's facial expressions |
| 3.7V 500mAh battery | Rover power supply |
| ON/OFF switch | Power control |
| Two DC gear motors | Drive the left and right tracks |

<img width="2362" height="1672" alt="SCH_Gurumi_1-P1_2026-10-30" src="https://github.com/user-attachments/assets/65e2acd7-8f10-4385-b708-19e6b658add4" />

※ The list above describes the main components currently planned. The final PCB and physical assembly may use different configurations.

### ⚡ Power and Control Structure

The basic design uses a single-cell 3.7V battery.

- Supplies battery power to the ESP32-S3 and motor drive circuit.
- Uses a DRV8833 to control the left and right motors independently.
- Reads tilt and motion data from the MPU6050.
- Shares I²C communication between the OLED and MPU6050.
- Separates motor wiring from sensor signal wiring to reduce electrical noise.

The power circuit will be verified after checking the battery voltage and the actual voltage ratings of each module. Testing is especially needed for voltage drops and inrush current during motor operation.

---

## 👀 Gurumi's Face and Sensors

Gurumi implements a simple face by displaying two eyes on an OLED.
It will also show the battery status and Bluetooth connection status.
The ESP32-S3 controls the OLED, and MPU6050 motion data is intended to drive changes in expression.

The current development process covers the following items:

- Displaying two round, cute eyes on the OLED and supporting custom expressions
- Eye-blinking and other facial animations
- Reading acceleration and angular velocity data from the MPU6050
- Processing data to detect tilt and impacts
- Extending expressions and behavior based on sensor information

These features are not merely decorative. They can grow into an interface that communicates the robot's status to the user.

---

## 🌐 Web-Based 3D Simulation

While building the physical hardware, we are developing a Three.js-based web simulation environment.

The simulator is a development tool for experimenting with the real rover's control methods and future features.

### 1. Keyboard-Control Simulator

Move a virtual Gurumi with keyboard input and check its driving behavior.

[▶ Open the keyboard and smartphone simulator](https://gurumi.dothome.co.kr/gurumi_pc_smart.html)

### 2. Block-Coding Simulator

This environment combines blocks to construct and program Gurumi's behavior. It aims to let users experiment with sequential commands and control logic without directly writing robot operation code.

[▶ Open the block-coding simulator](https://gurumi.dothome.co.kr/gurumi_blockly_sim.html)

### 📷 Camera Preview

The simulator also includes a camera preview for developing camera-based features.

Camera-based object detection, obstacle avoidance, and autonomous navigation are now complete.

---

## 🧠 Final Goal: Camera-Based Physical AI

The core goal of Gurumi is to install a camera on the rover and use camera images and sensor data to recognize the surroundings and move independently.

### Development Roadmap

- [x] Develop the Gurumi hardware configuration and PCB design
- [x] Develop a keyboard-based 3D simulator
- [x] Develop a block-coding-based simulator
- [x] Develop a smartphone-based simulator
- [x] Configure the simulator screen for future camera features
- [x] Manufacture the test PCB and assemble the physical rover
- [x] Implement independent left/right motor control and driving tests
- [x] Integrate MPU6050 sensor data with driving control
- [x] Integrate OLED expressions with rover status
- [x] Install the camera and verify video input
- [x] Implement camera-based object detection
- [x] Implement obstacle detection and avoidance
- [x] Implement autonomous navigation using sensor and camera data
- [x] Integrate the control methods of the physical rover and simulator
- [ ] Implement Physical AI that recognizes the environment and decides how to act

The list above describes the project's development goals. Checked items indicate work completed during development. Integration and physical verification of individual features remain ongoing.

---

## 🔬 Development Direction

Gurumi is intended to evolve through the following stages:

**Stage 1 — Simulation**

Experiment with rover movement and different control methods in the web.

**Stage 2 — Hardware**

Manufacture the PCB and connect the motors, sensors, and OLED to the real rover.

**Stage 3 — Environmental Recognition**

Recognize objects and obstacles with a camera and use sensor data together.

**Stage 4 — Autonomous Navigation**

Determine the movement direction from the recognized information and avoid obstacles.

**Stage 5 — Physical AI**

Connect the virtual simulator with the real rover so it can recognize and understand its surroundings, make decisions, and act as an intelligent robot.

We plan to verify hardware and software together at each stage and expand the capabilities gradually.

---

## 📸 Build Log

The physical build process and test results will be added here as the project progresses.

- [x] PCB manufacturing results
<img width="1000" height="723" alt="3D_PCB1_1_2026-12-27" src="https://github.com/user-attachments/assets/dc656f8b-9dae-4be3-a739-6fbe253ad236" />
<img width="500" height="533" alt="3D_PCB1_1_2026-12-271" src="https://github.com/user-attachments/assets/aaa05a2a-fdd7-4d3b-be4b-1a69522158b2" />

[Gerber_PCB1_1_2026-12-27.zip](https://github.com/user-attachments/files/36890029/Gerber_PCB1_1_2026-12-27.zip)
- [x] Component assembly and wiring
- [x] Photos of the physical Gurumi
<img width="1000" height="903" alt="20261212_213826 (1)" src="https://github.com/user-attachments/assets/466c37c2-896d-4fbe-b767-1d6ad9ce7b22" />
- [x] Motor operation test videos
- [x] OLED expression operation videos
- [x] Camera recognition and obstacle-avoidance tests
- [x] Autonomous navigation test videos

https://github.com/user-attachments/assets/a3d4b6d4-af52-44f7-abc0-165a66b082a4


Real photos and test videos will be updated when manufacturing and verification are complete.

---

## 💻 Development Environment and Technologies

The main technologies and development environment used by the project are:

- **Hardware:** XIAO ESP32-S3, DRV8833, MPU6050, SSD1306 OLED
- **Firmware:** Arduino IDE, C/C++
- **Web simulation:** HTML, CSS, JavaScript, Three.js
- **Robot control:** Keyboard, block coding, and smartphone touch interface
- **PCB design:** EasyEDA
- **Development:** Computer vision, object detection, autonomous navigation, Physical AI

※ The actual technologies and libraries used may vary depending on the source code and implementation stage.

---

## 🤝 About the Project

Gurumi is an experiment that connects electronic circuits, embedded programming, 3D simulation, robot control, computer vision, and Physical AI while personally designing and building a small rover.

We will document the hardware construction and software development process, including trial and error and test results.

Although many features are not complete yet, the goal is to begin with simulation and develop it into a robot that moves in the real world and understands its surroundings.

**Until the small rover Gurumi can recognize and move through the world on its own, we will continue recording the development process.**
