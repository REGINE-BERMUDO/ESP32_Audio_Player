# Description

Pocket Player streams a six-track MP3 library over Wi-Fi. A 128×64 OLED shows each
song's title, artist, pixel artwork, playback progress, and volume.

## Cloud playback test

1. Copy `include/wifi_credentials.example.h` to `include/wifi_credentials.h`.
2. Set the network name and password in the copy. Use a 2.4 GHz network or hotspot.
   Git ignores the copy.
3. Run `pio run -e esp32dev -t clean` after creating the credentials file for the first time.
4. With the SD adapter disconnected, upload with `pio run -e esp32dev -t upload`, then run
   `pio device monitor -b 115200`. Look for `Wi-Fi connected` and `First audio frame queued`,
   then listen for the track through the amplifier.

The player uses HTTP 206 to skip embedded metadata. If the hosted file changes,
its version no longer matches and the server sends the new MP3 in full with HTTP 200.
The OLED shows `OFFLINE` while Wi-Fi is unavailable, `LOADING` when a track starts,
and `BUFFERING` while a playing track waits for more audio data.
If a stream drops, the player tries to resume at the next byte of the same file.
If the server cannot resume the same file, tap Middle in track mode to play it again.

## Controls and lab check

Wire each button between its pin and ground. Left uses GPIO32, Middle GPIO33, and Right GPIO13.
Double-click Middle to switch between `VOLUME` and `TRACK`.

| OLED mode | Left and Right | Middle tap |
| --- | --- | --- |
| `VOLUME` | Adjust by 1% or hold to repeat | Mute or unmute |
| `TRACK` | Previous or next track | Play, pause, or resume |

1. At startup, confirm `Risk It All`, `01/06`, and `VOL 20%` on the OLED.
2. In track mode, tap Right while the song plays. Check that the title, artwork,
   and track number change, and the timer starts again from zero. Tap Left to return.
3. Tap Middle to pause. Wait a few seconds and tap again to verify that the audio
   and timer resume from the same spot.
4. In volume mode, mute, adjust the volume, then unmute. Confirm that playback
   returns at the percentage displayed next to `MUTED`.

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
