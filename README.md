# TVM Pankha Controller

An ESP-IDF (v5.5.1) implementation of the TVM Pankha Controller featuring an asynchronous waveform engine, IR remote control support, captive portal setup, and a modernized no-scroll Web UI.

## Features
- **Compact No-Scroll Web UI:** Modern dark theme interface designed to fit fully on the screen without scrolling. Features single-page tab layouts, configuration modal overlays, and toast notification alerts.
- **Asynchronous Buzzer Feedback:** Operates on Core 0 via a low-priority FreeRTOS task, completely decoupled from the timing-critical waveform engine on Core 1. Provides quick status chirps (80ms) for IR command confirmations.
- **MOSFET Safety Clamping:** Enforces a minimum safety floor limit of `5.0%` for DAC outputs to protect driver MOSFETs from overheating/burn-out during low duty cycles.
- **Captive Portal & DNS Redirection:** Automatic redirection to the device setup portal (`http://192.168.4.1`) when connected to the controller's Access Point.
- **Web OTA updates:** Supports uploading new firmware `.bin` files directly through the Settings page with real-time progress bar feedback.
- **Accurate Test Cycles:** Form parameters from the Web UI's Test tab (pull, release, min, and max amplitudes) are strictly applied to the waveform during test mode.

---

## Hardware Configuration (Pin Map)
| Component | GPIO Pin | Description |
|---|---|---|
| **Mode Button** | GPIO 0 | Press to toggle Configuration / Run Mode (Active Low) |
| **Status LED** | GPIO 2 | Blinks in Configuration Mode, OFF in Run Mode |
| **IR Receiver** | GPIO 15 | TSOP1738 / VS1838B IR Receiver (Dyson remote protocol) |
| **Motor Relay** | GPIO 17 | Controls the 1/2 HP AC motor power |
| **Buzzer** | GPIO 25 | Output to NPN BC847 driven active buzzer |
| **MCP4725 SDA** | GPIO 21 | I2C Data line for Clutch DAC |
| **MCP4725 SCL** | GPIO 22 | I2C Clock line for Clutch DAC |
| **Pull LED** | GPIO 18 | High during the pull phase of the waveform |
| **Release LED** | GPIO 23 | High during the release phase of the waveform |

---

## System State Machine
- **OFF State:** Relay is OFF, DAC output is set to 0. Fully powered down.
- **BALANCE State:** Relay is ON, DAC output is held at the minimum amplitude setting (`min_amp_pct`, minimum 5.0%). Waveform is paused.
- **RUNNING State:** Relay is ON, DAC output dynamically follows the logarithmic pull and exponential decay release curve.

### Timer Notifications (Chirps)
- Setting a timer triggers short beep confirmations based on the selected hours:
  - **3 Hours:** 1 beep (1 step)
  - **6 Hours:** 2 beeps (2 steps)
  - **9 Hours:** 3 beeps (3 steps)
  - **12 Hours:** 4 beeps (4 steps)

---

## How to Build & Flash

### Prerequisites
1. Install [ESP-IDF v5.5.1](https://docs.espressif.com/projects/esp-idf/en/stable/esp32/get-started/).
2. Open the ESP-IDF terminal.

### Building
Compile the project:
```bash
idf.py build
```

### Flashing & Monitoring
Flash the compiled binary to your ESP32 board and start the serial monitor:
```bash
idf.py -p PORT flash monitor
```
*(Replace `PORT` with your ESP32's COM port, e.g., `COM3` on Windows).*
