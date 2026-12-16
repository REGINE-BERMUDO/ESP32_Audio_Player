# Pocket Player development log

Pocket Player began with the group's SD-card MP3 player. The entries below connect the symptoms we saw to the changes we made and the evidence we kept. Commit links show the code changes. The terminal screenshots record the later verification run.

## Bring up the SD card and OLED

The original player sometimes timed out during SD initialization. Reseating the card and wiring got it mounting again. Once the serial monitor listed five MP3s and reported ongoing decode timing, we could test the amplifier separately. That recovery did not isolate a single cause for the timeout.

We first drew stripes on the OLED to check whether the panel could display a known pattern. The first LVGL text was garbled, so we checked the drawing path with a simple geometric mark and tried a small bitmap font on the 128×64 panel. The title became readable on the board. The later UI work added source, artwork, volume, and playback status. [OLED bring-up](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/25ebfd0) · [Playback screen](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/3b6c117)

## Keep controls responsive while streaming

Track changes could leave the controls waiting on HTTPS. The Cloud reader now handles connection setup, and the Cloud and USB workers refresh their catalogs independently of the controls task. For interrupted Cloud playback, the reader can request the next byte range after confirming the same version of the file. A host harness exercised switching modes while scans were pending, repeated skips, and automatic advance at the end of a song. A second harness checked cancellation of USB reads and HTTPS reader cleanup. [HTTPS recovery](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/8f90322) · [Playback handoff](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/b5d899d) · [Background catalog scans](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/4dd9372)

## Make the laptop library usable

The USB bridge initially reported no tracks when it was pointed at the S3's USB-to-UART port. We checked the port descriptions and used the native USB socket for the bridge. One run on that socket also returned access denied while the port was busy. In the demo setup, native USB handled the music bridge and the USB-to-UART connection handled logs.

Once playback worked, adding a file exposed stale counts and generic track names. The bridge now rescans the folder, retains existing slots, reads title tags, and estimates durations when an MP3 lacks a frame-count header. The committed host tests exercise those cases with synthetic inputs and temporary folders. [Live track count](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/4c954e1) · [Title tags](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/04675f8) · [Track duration](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/16c5a63) · [Unit-test screenshot](readme/pio-test-terminal.png)

## Follow Bluetooth audio from the phone to the speaker

Pairing could succeed while the speaker was silent or distorted. The physical check found a missing common ground between the boards. The firmware went through a clocked link before settling on UART packets with CRC checks and acknowledgments. The S3 queues the stereo samples and plays them through the same I²S output as the MP3 modes.

We compared SPIFFS and Bluetooth at the digital output with identical PCM input. The host harness produced 2,520 bit-identical frame and volume comparisons across seven songs at the nominal rate. That check covered the shared digital output. The phone, Bluetooth radio link, amplifier, and speaker still require a listening test on the assembled boards. [UART link](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/06d6bf0) · [Stereo buffering](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/c5555f6) · [PCM preservation](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/7874820)

## Restore the reassembled player

The serial boot banners revealed an older Bluetooth receiver on the Classic and a different application on the S3. We flashed the matching profiles and compared the boot fingerprints with the uploaded images. The S3 then reported a SPIFFS mount failure. The first filesystem upload could not open COM8. The retry over COM10 wrote the seven-song image at the music partition offset, passed flash hash verification, and rebooted without the mount error.

The upload and mount checks establish that the offline library was restored. The functional checklist in the README covers playback, controls, and source switching on the reassembled hardware. [Demo checklist](../README.md#functional-verification)

The two upload logs recorded these lines:

```text
Serial port COM8
A fatal error occurred: Could not open COM8, the port is busy or doesn't exist.

Serial port COM10
Wrote 13631488 bytes (9661631 compressed) at 0x00300000 in 215.6 seconds (effective 505.8 kbit/s)...
Hash of data verified.
```

## Review the analyzer findings

Cppcheck pointed out an ambiguous bitmask expression in the Bluetooth receiver and a JSON pointer that could be read-only. After those changes, the recorded terminal run reported zero high, zero medium, and 135 low-severity findings across the two profiles. The remaining output includes unused-function reports for target-specific functions and findings in bundled dependencies. [Code cleanup](https://github.com/xavieryyyyyy/ESP32_Audio_Player/commit/7bc68fe) · [Cppcheck screenshots](../README.md#static-code-analysis)

## Terminal screenshots

| Evidence | What it shows |
| --- | --- |
| [Unit tests](readme/pio-test-terminal.png) | The `pio test` command and 13 passing cases |
| [Static-analysis command](readme/pio-check-command.png) | The `pio check` command and initial findings |
| [ESP32-S3 pass](readme/pio-check-s3.png) | The S3 result and start of the Classic receiver check |
| [Classic receiver findings](readme/pio-check-receiver.png) | The remaining receiver findings |
| [Static-analysis summary](readme/pio-check-summary.png) | Both profiles passed and the severity totals |
