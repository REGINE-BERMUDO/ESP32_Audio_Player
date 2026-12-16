# Pocket Player

![Pocket Player overview with four playback sources and a labeled hardware signal path](docs/readme/pocket-player.svg)

![ESP32-S3 hardware](https://img.shields.io/badge/ESP32--S3-181818?logo=espressif&logoColor=white)
![ESP-IDF firmware](https://img.shields.io/badge/ESP--IDF-181818?logo=espressif&logoColor=white)
![PlatformIO build](https://img.shields.io/badge/PlatformIO-181818?logo=platformio&logoColor=white)
![LVGL 9.4 display](https://img.shields.io/badge/LVGL-9.4-181818)

[Playback modes](#features) · [Circuit photos](#circuit-photos) · [Wiring](#pin-configuration) · [FreeRTOS](#freertos-architecture) · [Setup](#getting-started) · [Demo video](#demo-video) · [Verification](#unit-testing) · [Development log](docs/development-log.md)

## Project Overview

Pocket Player grew out of our group's SD-card MP3 player. It now plays from onboard flash, Wi-Fi, a laptop, or a Bluetooth phone. The ESP32-S3 runs playback, the OLED, and the controls. An ESP32 Classic handles phone audio, and a MAX98357A drives the speaker in every mode.

## Features

| Playback mode | What it does |
| --- | --- |
| <img src="docs/readme/hard-drive.svg" width="22" alt=""> **SPIFFS** | Plays up to seven numbered MP3 files from onboard flash, offline. |
| <img src="docs/readme/cloud.svg" width="22" alt=""> **Cloud** | Streams MP3s over HTTPS and refreshes the GitHub catalog in the background. |
| <img src="docs/readme/usb.svg" width="22" alt=""> **USB Library** | Plays MP3s from a laptop through a Python bridge. The OLED displays available titles and durations. |
| <img src="docs/readme/bluetooth.svg" width="22" alt=""> **Bluetooth In** | Plays audio from a paired phone and shows pairing and playback status. |

The OLED shows the selected source, track information, playback progress, volume, and mute state where applicable. Double-click Middle to switch between track and volume controls. Hold Middle to cycle through playback sources.

| Control mode | Left / Right | Middle tap |
| --- | --- | --- |
| Track | Previous / next | Play, pause, or resume |
| Volume | Decrease / increase by 1%, hold to repeat | Mute / unmute |

Bluetooth track selection and transport stay on the phone.

## Learning Objectives

- Decode compressed MP3 frames into PCM and send audio over I²S.
- Use FreeRTOS tasks and buffers to keep playback separate from input and display updates.
- Integrate I²C, UART, native USB serial, Wi-Fi, and Classic Bluetooth in a physical prototype.

## System Architecture

```mermaid
flowchart LR
    Flash["SPIFFS flash"] --> Decode["S3 · minimp3"]
    Cloud["GitHub · HTTPS"] --> Decode
    USB["Laptop · USB bridge"] --> Decode
    Phone["Phone · A2DP"] --> Classic["ESP32 Classic · SBC decoder"]
    Classic -->|"UART · PCM"| Output["S3 · volume and PCM output"]
    Decode --> Output
    Output -->|"I²S"| Amp["MAX98357A"]
    Amp --> Speaker["Speaker"]
```

*Figure 1. The S3 decodes MP3s from three sources. Bluetooth arrives as PCM, and all sources share the same output stage.*

## FreeRTOS Architecture

Blocking reads and decoding run in separate tasks. The UI task owns LVGL and OLED updates. Catalog workers handle slow lookups off the controls task.

![FreeRTOS tasks grouped by ESP32-S3 core 0, core 1, or no explicit affinity, with the Classic Bluetooth sender shown separately](docs/readme/freertos-tasks.svg)

*Figure 2. The reader and decoder use different S3 cores. The MP3 and Bluetooth task pairs run when their source is selected.*

## Hardware / Simulated Components

| Hardware | Role |
| --- | --- |
| ESP32-S3-N16R8 | Playback, Wi-Fi, SPIFFS, native USB, OLED and buttons |
| ESP32-WROOM-32 | Classic Bluetooth A2DP receiver |
| SSD1306 128×64 OLED | Monochrome playback and control feedback |
| MAX98357A and wired speaker | I²S amplifier and audible output |
| Three momentary buttons | Source selection, track navigation and volume |

This is a physical adaptation of the Audio Player reference, which uses the ESP32-S3-BOX-Lite. The separate *Laboratory Activity 1* handout describes a Wokwi room monitor and buzzer. Its README structure informs this document.

### Circuit photos

| Overhead view | Side angle | Controls and speaker |
| --- | --- | --- |
| [![Overhead view of both ESP32 boards, the OLED, buttons, and wired speaker](docs/media/circuit-overhead.jpg)](docs/media/circuit-overhead.jpg) | [![Side view of the breadboard and its USB and speaker cables](docs/media/circuit-side.jpg)](docs/media/circuit-side.jpg) | [![Angled view of the three buttons, OLED, and speaker](docs/media/circuit-controls.jpg)](docs/media/circuit-controls.jpg) |

The photos show the assembled breadboard from three angles. Use the pin table below to trace the connections.

## Pin Configuration

Unplug both boards before wiring. Power each ESP32 from its own USB cable and join both grounds with the OLED and amplifier grounds.

| Connection | ESP32-S3 | Other end |
| --- | --- | --- |
| Amplifier audio | GPIO4 / GPIO5 / GPIO6 | MAX98357A BCLK / LRC / DIN |
| OLED data | GPIO8 / GPIO9 | SSD1306 SDA / SCL |
| OLED power | 3V3 / GND | OLED VCC / GND |
| Buttons | GPIO10 / GPIO11 / GPIO12 | Left / Middle / Right, each to GND |
| UART acknowledgment | GPIO7 TX | WROOM GPIO32 RX |
| UART audio and status | GPIO17 RX | WROOM GPIO26 TX |
| Bluetooth enable | GPIO18 | WROOM GPIO13 |
| Shared ground | GND | WROOM GND and amplifier GND |

In the demonstrated split-power setup, **WROOM V5 feeds MAX98357A VIN**. Connect the speaker across the amplifier's two speaker terminals. Leave S3 GPIO19 and GPIO20 available for native USB.

## Task Design

| Task | Priority | Work and wait condition |
| --- | ---: | --- |
| `playlist` | 1 | Dispatches track and source commands, waits on the button queue |
| `player_buttons` | 2 | Samples buttons on a 10 ms schedule using `xTaskDelayUntil()` |
| `player_ui` | 3 | Runs LVGL and updates the OLED from playback snapshots |
| `mp3_reader` | 5 | Reads compressed audio on core 0 and waits for buffer space |
| `mp3_decoder` | 6 | Decodes on core 1 and waits for stream data or I²S capacity |
| `cloud_catalog` / `usb_catalog` | 1 / 2 | Refreshes metadata on demand |
| `bt_uart` / `bluetooth_in` | 5 / 6 | Receives packets and feeds buffered stereo PCM to I²S |
| `bt_audio` on WROOM | 5 | Buffers phone PCM, sends UART packets and waits for acknowledgments |

## Inter-Task Communication

![Four FreeRTOS data paths showing what the action queue, MP3 stream buffer, snapshot queue, and stereo PCM queue carry](docs/readme/freertos-ipc.svg)

*Figure 3. The playlist task starts or stops playback in response to button events. The decoder publishes the latest playback snapshot for the OLED.*

A Wi-Fi event group tracks whether the station has an IP address. Short critical sections protect shared catalog metadata. Audio code uses a completion semaphore to coordinate the local or USB reader with its decoder.

## State Machine

![Simplified playback states showing when MP3 playback loads, plays, pauses, or buffers, and when Bluetooth waits for a phone, pairs, or plays](docs/readme/playback-states.svg)

*Figure 4. In track mode, tap Middle to pause or resume an MP3. Bluetooth playback follows the phone.*

## Repository Structure

| Path | Purpose |
| --- | --- |
| [src/](src/) and [include/](include/) | Player, drivers, catalogs and board pin definitions |
| [tools/usb_library.py](tools/usb_library.py) | Laptop-side USB catalog and MP3 streaming bridge |
| [platformio.ini](platformio.ini) | Build profiles for the S3 player and Classic receiver |
| [partitions.s3.csv](partitions.s3.csv) | S3 flash layout, including its 13 MiB music partition |
| [docs/readme/](docs/readme/) | README artwork and icons |
| [docs/media/](docs/media/) | Photos of the assembled circuit |
| [docs/development-log.md](docs/development-log.md) | Problems, fixes, and the checks used during development |

## Getting Started

Install PlatformIO, wire the boards using the pin table, and use `pio device list` to identify the ports. Use the S3 USB-to-UART socket for logs and firmware uploads when the native USB socket is in use by the bridge.

- **SPIFFS:** Create `data/` and add MP3s named `track01.mp3` through `track07.mp3`. The built-in playlist supplies their labels and artwork. The demo library uses 48 kbps mono files. [Track mapping](src/player_playlist.c)
- **Cloud:** Copy [the credentials template](include/wifi_credentials.example.h) to `include/wifi_credentials.h` and fill in your 2.4 GHz Wi-Fi details. The local copy is Git-ignored. The demo catalog comes from the [Pocket Player media repository](https://github.com/xavieryyyyyy/pocket-player-demo).
- **USB:** Put MP3s in `usb-music/`, connect the S3's native USB socket, and run `python tools/usb_library.py` in an environment with PySerial. Normal filenames work in nine slots alongside seven reserved numbered slots.
- **Bluetooth:** Flash the Classic, connect the board-to-board link, select **BT IN**, and pair with **Pocket Player** on the phone.

## Building the Project

```powershell
pio run -e esp32s3
pio run -e esp32_bt_receiver
pio run -e esp32s3 -t upload
pio run -e esp32_bt_receiver -t upload
pio run -e esp32s3 -t uploadfs
```

Specify `--upload-port` for the corresponding board when both are connected. On the demo laptop, the Classic used COM3, the S3 USB-to-UART socket used COM10, and the S3 native USB socket used COM8. The `uploadfs` command replaces the S3 music partition with `data/`. Close any monitor or USB bridge using the selected port before uploading.

## Unit Testing

Run the USB bridge tests from the repository root with PlatformIO. The `usb_host` profile runs the Python tests on your computer using synthetic MP3 headers and temporary folders.

```powershell
pio test -e usb_host
```

All 13 host tests passed. They cover tag parsing, audio offsets, duration estimation, reserved track slots, catalog updates, and UTF-8 title boundaries in the Python bridge. Physical output and firmware behavior are checked separately.

![VS Code terminal showing pio test -e usb_host and all 13 tests passing](docs/readme/pio-test-terminal.png)

[PlatformIO unit-test output](docs/readme/pio-test.txt)

## Static Code Analysis

Run Cppcheck through PlatformIO for both board profiles.

```powershell
pio check -e esp32s3 -e esp32_bt_receiver --skip-packages --src-filters "+<src/>" --fail-on-defect high
```

Both profiles passed the high-severity gate. The summary reported **0 high, 0 medium, and 135 low-severity findings** across the scanned source and LVGL files.

| Finding | Interpretation or resolution |
| --- | --- |
| `clarifyCalculation` in the Bluetooth receiver | Parenthesized the SBC mono bitmask before the conditional expression. |
| `constVariablePointer` in the Cloud catalog | Made the JSON flag pointer read-only. |
| `unusedFunction` in firmware entry points and profile-specific code | ESP-IDF calls `app_main`. CMake selects different source files for the receiver and the player. These reports need to be interpreted in the context of the target build. |

![VS Code terminal showing both Cppcheck profiles passed with 135 low-severity findings and zero high or medium findings](docs/readme/pio-check-summary.png)

<details>
<summary>View the command and individual Cppcheck findings</summary>

![VS Code terminal showing the pio check command and its initial findings](docs/readme/pio-check-command.png)

![VS Code terminal showing the S3 check passing and the Classic receiver check starting](docs/readme/pio-check-s3.png)

![VS Code terminal showing the Classic receiver findings](docs/readme/pio-check-receiver.png)

</details>

[PlatformIO static-analysis output](docs/readme/pio-check.txt)

## Functional Verification

| Check | Expected | Recorded observation |
| --- | --- | --- |
| Flash the Classic and S3 | Both images boot | Boot fingerprints matched the uploaded images. The receiver reported ready and the S3 started LVGL. |
| Restore offline library | SPIFFS mounts with the demo image | The image contained seven MP3s, the flash hash verified, and Pocket Player booted without a SPIFFS mount error. |
| Demonstrate local playback | Audible sound, artwork updates, pause/resume, and mute | End-to-end reassembly demo pending. |
| Demonstrate the other modes | Cloud streams, USB sees laptop tracks, and Bluetooth plays phone audio | Reassembly smoke test pending for each source. |

**Demo sequence.** Select SPIFFS and play **Risk It All**. Pause and resume, skip forward and back, then double-click Middle to demonstrate volume and mute. Show the OLED feedback at each step. Then demonstrate Cloud, USB, and Bluetooth as extensions.

### Demo video

The recording shows the assembled player, its OLED and physical controls, and playback from a phone.

https://github.com/user-attachments/assets/36c66e0a-0630-480a-bfbb-6d14cc91bad8

## Engineering Decisions

| Problem we saw | Change | How we checked it |
| --- | --- | --- |
| The OLED responded slowly during network or USB work. | Moved connection setup and catalog scans off the controls task. | A host harness exercised mode changes during pending scans, rapid skips, and automatic next-track playback. |
| The laptop library showed stale counts, generic titles, or missing lengths. | Added live catalog scans, ID3 title parsing, and duration estimates. | The PlatformIO host run passed 13 bridge tests. [Unit testing](#unit-testing) |
| Bluetooth paired while the speaker stayed silent or sounded distorted. | Restored shared ground, sent checked stereo PCM over UART, and used the S3’s shared I²S output. | The host comparison matched the SPIFFS digital output for identical PCM samples. Speaker playback requires a physical check. |
| SPIFFS failed to mount after the boards were reassembled. | Restored the seven-song partition through the S3’s USB-to-UART port when the native port was busy. | The flash hash verified, and the next boot completed without the mount error. |

The development log follows the build from the first SD timeout and garbled OLED text through the final terminal checks. [Development log and evidence index](docs/development-log.md)

## Limitations

Bluetooth requires the Classic receiver board. USB mode needs the laptop bridge running. Cloud requires Wi-Fi and the hosted files. The repository documents the physical setup and includes no Wokwi circuit.

## Future Improvements

Extend the host regression suite to cover firmware behavior and record end-to-end results for all four modes after reassembly.

## References and Acknowledgments

- [Original group repository](https://github.com/REGINE-BERMUDO/ESP32_Audio_Player), the starting point for Pocket Player.
- Audio Player reference chapter in *Developing IoT Projects with ESP32*, second edition. [Reference implementation](https://github.com/PacktPublishing/Developing-IoT-Projects-with-ESP32-2nd-edition/tree/main/ch5/audio_player)
- [ESP-IDF](https://github.com/espressif/esp-idf), [PlatformIO](https://platformio.org/), [LVGL](https://github.com/lvgl/lvgl), [minimp3](https://github.com/lieff/minimp3), and [PySerial](https://github.com/pyserial/pyserial).
- [Lucide](https://lucide.dev/) icons and [Shields.io](https://shields.io/) badges. The handout's README outline informed the section structure.
