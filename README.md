# Description

Pocket Player plays MP3s from the cloud, onboard flash, or a USB-connected laptop.
Bluetooth In plays phone audio through the same wired speaker.
A 128×64 OLED shows each song's title, artist, pixel artwork, playback progress,
and volume.

## ESP32-S3 playback modes

Use the `esp32s3` environment for the ESP32-S3-N16R8. Unplug USB before moving
the signal wires. Connect the amplifier and OLED grounds to ESP32 ground.

| Peripheral | Signal | ESP32-S3 pin |
| --- | --- | --- |
| MAX98357A | BCLK / LRC / DIN | GPIO4 / GPIO5 / GPIO6 |
| SSD1306 | SDA / SCL | GPIO8 / GPIO9 |
| Left / Middle / Right buttons | Other leg to GND | GPIO10 / GPIO11 / GPIO12 |

Power the OLED from 3V3 and the MAX98357A from 5V. Wire the speaker across the
amplifier's two speaker outputs. Keep GPIO19 and GPIO20 available for native USB.
For the tested split-power setup, connect amplifier VIN to WROOM V5 and keep
its three audio inputs on the S3. Connect both boards and the amplifier to a
shared ground. Each ESP32 uses its own USB cable.

1. Upload the firmware with `pio run -e esp32s3 -t upload`.
2. Hold Middle for about one second to cycle **CLOUD → SPIFFS → USB → BT IN → CLOUD**.
   The OLED appends `V` for volume controls or `T` for track controls. Double-click
   Middle to switch between those controls. All modes use the same volume curve.
3. Power-cycle with Wi-Fi unavailable, then select **SPIFFS**. Verify that a local
   track plays through to the next one. Select **USB** to try the laptop library
   with the bridge running.

### SPIFFS

Put the compressed local copies in `data/`. Use MP3 at 48 kbps mono and omit
embedded cover art. Aim for about 9.6 MB total for the full seven-track library.
Upload the music after the firmware with `pio run -e esp32s3 -t uploadfs`.
This replaces the music partition. Reset the board if the files do not appear
after upload.

### USB library

Put MP3 originals in `usb-music/`. Connect the S3's **native USB** port (often
marked USB or OTG) to the laptop. The bridge finds this port automatically
and reconnects if the cable is unplugged. During short dropouts the S3 retries
the same position in the track. Run the bridge with a Python interpreter that
has PySerial installed.

After installing this firmware, restart any already-running copy of the bridge
once so it loads the updated script. You can then copy up to nine additional
MP3s into `usb-music/` using their normal filenames. The player checks the folder
while idle, playing, or paused. Added tracks show the MP3 title tag when present
and the filename when it is missing. USB track lengths appear on selection.
Tracks without a frame-count header show an estimate while the bridge checks
the audio frames in the background.

```powershell
python tools/usb_library.py
```

PlatformIO's Python environment includes PySerial. Close the bridge before
uploading or opening another program on that COM port. Use the USB-to-UART port
for firmware logs if your board exposes it separately.

| OLED message | What to do |
| --- | --- |
| `CONNECT USB` | Connect the native USB socket with a data cable. |
| `RUN BRIDGE` | Start the Python bridge and leave it open. |
| `NO MP3S` | Put MP3s in `usb-music/`. |

### Bluetooth In

Upload both firmware profiles before connecting the boards. The Bluetooth link
sends checked stereo PCM and pairing status over a dedicated UART. The S3 buffers
received audio before sending it through the same speaker output as local tracks.

```powershell
pio run -e esp32_bt_receiver -t upload --upload-port COM3
pio run -e esp32s3 -t upload --upload-port COM8
```

COM3 is the WROOM and COM8 is the S3 on the demo laptop. Close the USB Library
bridge before uploading to COM8. Check `pio device list` if the ports change.

Unplug both boards and add these connections. Keep the amplifier's BCLK,
LRC and DIN on the S3 and its VIN on the WROOM's V5.

| ESP32-S3 | ESP32-WROOM | Signal direction |
| --- | --- | --- |
| GPIO7 | G32 | Acknowledgements from S3 |
| GPIO17 | G26 | Audio and pairing status from WROOM |
| GPIO18 | G13 | Receiver enable from S3 |
| GND | GND | Shared ground |

Remove the old jumpers from GPIO15 to G25 and GPIO16 to G14 before upgrading
from the clocked Bluetooth link. The amplifier gets its clocks from GPIO4
and GPIO5.

Power both boards over USB. Select **BT IN** on the OLED, pair your phone
with **Pocket Player** in Bluetooth settings, and play a song from the phone.
The OLED shows **PAIRED** while the phone is connected and **PLAYING** when
the S3 detects incoming audio.
The phone controls what plays. Use the player's volume buttons in **V** mode.

### Track slots

Use these numbered filenames for SPIFFS. USB also recognizes them and uses the
matching built-in titles and artwork. Missing slots are skipped. Both music
folders are Git-ignored.

| File | Title |
| --- | --- |
| `track01.mp3` | Risk It All |
| `track02.mp3` | Baby 123 |
| `track03.mp3` | Closer |
| `track04.mp3` | Na Para Bang |
| `track05.mp3` | Alabang |
| `track06.mp3` | Eyes Can't Lie |
| `track07.mp3` | Dahon Na Laya |

## Cloud playback test

Add MP3s you have permission to host to the top level of `main` in the
[`pocket-player-demo` repository](https://github.com/xavieryyyyyy/pocket-player-demo).
The player checks GitHub on the first Wi-Fi connection in Cloud mode, then
at most once every two minutes while idle or between tracks. It supports nine
additional filenames alongside the six built-in entries. If GitHub is
unreachable, the player keeps its last catalog. No firmware upload is needed
for these library changes.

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
