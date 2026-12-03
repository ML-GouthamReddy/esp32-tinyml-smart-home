# ESP32 Offline TinyML Smart Home Automation

## Overview

An offline voice-controlled smart home automation system
built using ESP32-WROOM-32 and TinyML.

The system uses a quantized Convolutional Neural Network
for keyword spotting and controls home appliances based
on recognized voice commands.

## Features

- Offline keyword spotting.
- Bluetooth Classic HFP audio input.
- MFCC-based audio feature extraction.
- Quantized CNN inference using TensorFlow Lite Micro.
- OLED-based system status display.
- LED and fan control through ESP32.

## Supported Commands

- Light On
- Light Off
- Fan On
- Fan Off
- Background

## Model Architecture

- 48-channel residual depthwise-separable CNN.
- 14,837 trainable parameters.
- Five output classes.

## Model Performance

QAT INT8 Model:

| Metric | Result |
|---|---:|
| Test Accuracy | 97.59% |
| Macro F1-score | 97.59% |
| Model Size | 34 KB |

The above results were obtained from the held-out
TensorFlow Lite evaluation in the training notebook.
They should not be interpreted as end-to-end accuracy
measured on the ESP32 hardware.

The evaluated model also recorded zero false positives
across 45 background test samples.

## Hardware

- ESP32-WROOM-32
- SSD1306 OLED Display
- LED
- Relay Module
- 5V DC Fan

## Technologies Used

- Python
- TensorFlow / Keras
- TensorFlow Lite Micro
- ESP-IDF
- ESP-DSP
- Bluetooth Classic HFP
- NumPy
- Librosa
- PlatformIO

## Repository Structure

```text
.
├── README.md
├── requirements.txt
├── KWS_Training_Quantization.ipynb
├── Dataset/
│   └── README.md
├── Report.pdf
└── firmware/
    ├── README.md
    ├── platformio.ini
    ├── model/
    └── main/
