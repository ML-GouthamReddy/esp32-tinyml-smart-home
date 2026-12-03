# ESP32-WROOM-32 Offline TinyML Smart Home with OnePlus Nord Buds 4 Pro

Offline voice-controlled Smart Home Automation running on **ESP32-WROOM-32** using **ESP-IDF + Bluedroid Classic Bluetooth HFP Audio Gateway**, **OnePlus Nord Buds 4 Pro** wireless microphone, **ESP-DSP** MFCC extraction, and **TensorFlow Lite Micro (ESP-NN)** INT8 keyword spotting.

---

## 1. Audio & Control Architecture

- **Audio Input**: **OnePlus Nord Buds 4 Pro ONLY** via Bluetooth Classic HFP AG (`mSBC 16 kHz` wideband preferred; `CVSD 8 kHz` resampled to `16 kHz` fallback).
- **INMP441 Disabled**: Even if physically wired to the breadboard, I2S microphone drivers and GPIOs `26 / 25 / 33` are never initialized and never used as a fallback.
- **No Push Buttons**: GPIOs `32` and `27` are not used; all control is 100% offline voice-controlled.
- **Startup State**: Both **LED (GPIO 4)** and **5 V Fan Relay (GPIO 18)** deliberately initialize **ON** at boot, independent of Bluetooth connection state.

---

## 2. Complete Hardware Pin Mapping

| Device | Pin / Terminal | ESP32-WROOM-32 Pin | Notes |
|---|---|---|---|
| **OnePlus Nord Buds 4 Pro** | Wireless | Bluetooth Classic HFP | No jumper wires required |
| **OLED (SSD1306)** | `SCL` | `GPIO 22` | I2C clock (`400 kHz`) |
| **OLED (SSD1306)** | `SDA` | `GPIO 21` | I2C data (`0x3C` / `0x3D` auto-scan) |
| **OLED (SSD1306)** | `VCC` | `3.3V` | |
| **OLED (SSD1306)** | `GND` | `GND` | Common logic ground |
| **LED** | Anode (`+`) via `220–330 Ω` | `GPIO 4` | Starts **ON** at boot |
| **LED** | Cathode (`-`) | `GND` | Common logic ground |
| **Relay Module** | `IN` | `GPIO 18` | Starts **ON** at boot (`RELAY_ACTIVE_LOW 1` in `device_control.cpp`) |
| **Relay Module** | `VCC` | `3.3V` (or `5V` with NPN/level shifter) | `3.3V` ensures `3.3V` `HIGH` turns active-LOW relay cleanly OFF |
| **Relay Module** | `GND` | `GND` | Common logic ground with ESP32 |
| **Relay Terminals** | `COM` | Regulated `5V (+)` | Fan supply positive |
| **Relay Terminals** | `NO` | Fan `(+)` wire | Normally Open contact |
| **Relay Terminals** | `NC` | *Unconnected* | Unused |
| **5 V DC Fan** | `(-)` wire | Regulated `5V (-)` | Return to 5 V fan supply negative |

### Safety Warnings
1. **Never connect the 9 V battery directly to the 5 V fan or ESP32 pins.** Use a regulated 5 V supply or an adequately rated 9 V-to-5 V buck converter.
2. **Verify relay module `VCC` and `IN` polarity** (`RELAY_ACTIVE_LOW` in `main/device_control.cpp`) before powering on. Never feed a 5 V signal into an ESP32 GPIO.
3. **Low-voltage DC only** — never connect mains AC to the relay.

---

## 3. Build, Upload & Serial Monitor (PlatformIO ESP-IDF)

```bash
cd firmware/

# Build firmware
pio run

# Flash to ESP32-WROOM-32
pio run -t upload

# Open interactive Serial Monitor (115200 baud)
pio device monitor -b 115200
```

### Supported Serial Commands
- `HELP` — List commands
- `PAIR` — Scan for `OnePlus Nord Buds 4 Pro` and establish HFP SLC + eSCO audio
- `RECONNECT` — Reconnect to bonded earbuds stored in NVS
- `SELECT <idx>` — Connect to a discovered candidate by index
- `MIC_TEST` / `AUDIO_STATS` — Print HFP packets, codec, sample rate, RMS, peak, clipping, ring occupancy
- `INFERENCE_STATS` — Print separate MFCC, quantization, and TFLM Invoke timings
- `STATUS` — Print BT state, device states, heap, and tensor arena usage
- `RETRY` — Reset audio stats and retry connection
- `REC <label>` — Stream a 1.2 s 16 kHz PCM window with CRC32 for calibration

---

## 4. Interactive Testing Procedure (TEST A – TEST K)

- **TEST A (Startup)**: Power on ESP32 → LED **ON**, Fan **ON**, OLED shows `LIGHT: ON`, `FAN: ON`, BT waits for `PAIR`.
- **TEST B (Pairing)**: Put OnePlus Nord Buds 4 Pro in pairing mode (case open, hold function button ~2 s until white LED flashes, phone BT off), type `PAIR` → Device discovered, HFP SLC & audio connected.
- **TEST C (Mic Validation)**: Speak near earbuds → `HFP packet count`, `PCM samples`, and `RMS` increase; OLED displays `MIC AUDIO ACTIVE`.
- **TEST D–G (Voice Commands)**: Say *"Light On"* (`LIGHT ALREADY ON`), *"Light Off"* (LED OFF), *"Fan On"* (`FAN ALREADY ON`), *"Fan Off"* (Fan OFF).
- **TEST H (Repeated Commands)**: Cooldown + 3-prediction smoothing prevent unintended rapid toggling.
- **TEST I (Background)**: Ambient noise produces no hardware state change.
- **TEST J (Disconnection)**: Turn off/disconnect buds → OLED/Serial reports disconnection, LED/Fan states stay unchanged, no INMP441 fallback.
- **TEST K (Restart)**: Power-cycle ESP32 → LED **ON**, Fan **ON**, automatic NVS reconnection attempted.
