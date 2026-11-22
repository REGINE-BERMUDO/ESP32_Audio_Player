# Description

This branch starts one cloud-hosted MP3 at 20% volume after Wi-Fi connects.

## Cloud playback test

1. Copy `include/wifi_credentials.example.h` to `include/wifi_credentials.h`.
2. Set the network name and password in the copy. Use a 2.4 GHz network or hotspot.
   Git ignores the copy.
3. Run `pio run -e esp32dev -t clean` after creating the credentials file for the first time.
4. With the SD adapter disconnected, upload with `pio run -e esp32dev -t upload`, then run
   `pio device monitor -b 115200`. Look for `Wi-Fi connected` and `First audio frame queued`,
   then listen for the track through the amplifier.

The current demo uses HTTP 206 to skip embedded metadata. If the hosted file changes,
its version no longer matches and the server sends the new MP3 in full with HTTP 200.

Double-click the middle button to switch between `CLOUD VOL` and `CLOUD TRK`.
In volume mode, Left and Right adjust volume and a middle tap toggles mute.
In track mode, a middle tap pauses or resumes the current stream. The elapsed
timer pauses with the audio. Left and Right are reserved for playlist navigation.

# Pin(s) Diagram

<div align="center">

#### SD-CARD
| Pin Name           | Pin Number |
| :----------------: | :--------: |
| PIN_NUM_MOSI       | 23         |
| PIN_NUM_MISO       | 19         |
| PIN_NUM_CLK or SCK | 18         |
| PIN_NUM_CS         | 5          |

#### AMPLIFIER
| Pin Name         | Pin Number        |
| :--------------: | :---------------: |
| LRC(LRCLK or WS) | 25                |
| BCLK             | 27                |
| DIN              | 26                |
| GND              | GND (ESP32)       |
| VIN              | 5V or Vin (ESP32) |

</div>

# References
#### SD-Card SPI Implementation
- https://docs.espressif.com/projects/esp-idf/en/latest/esp32/api-reference/storage/fatfs.html

#### MP3 Decoder
- https://github.com/lieff/minimp3
