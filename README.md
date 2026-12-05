# Lumi OS for ESP32

Firmware that makes an ESP32-S3 voice board a Lumi device: two eyes on the screen, a voice you talk to, and a line to your phone.

It is a fork of [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) (MIT) at upstream commit `831ffd1`, with Lumi's changes on top. The upstream project does the hard part (boards, audio, the voice protocol). This fork changes what the device looks like and how it is set up and reached.

<p>
  <img src="docs/lumi/eyes.gif" width="200" alt="Lumi's eyes on a 240x240 screen">
  <img src="docs/lumi/expressions.png" width="520" alt="The expressions: neutral, happy, sad, curious, sleep and others">
</p>

## Status

This is a source release, as is.

- Version 0.0.4. Avenpa no longer ships builds or over-the-air updates for it (since 2026-12-05). You build and flash it yourself.
- A real `bread-compact-wifi-lcd` board ran 0.0.1 and 0.0.2. On that board 0.0.2 restarted while idle. 0.0.3 holds the fix and 0.0.4 lowers the screen's SPI clock. Both were checked only on the QEMU board (`lumi-qemu`), not yet on a real one.
- The other boards come from upstream. With the Lumi options, only `bread-compact-wifi-lcd`, `bread-compact-wifi` (128x64 OLED) and `otto-robot` were ever built, and the motor code has not moved a real servo.

## What Lumi changes

| What | Where |
|---|---|
| Only the eyes on the screen. Words appear only when you must read them (Wi-Fi setup, the code, an update, an error). The eye engine has no ESP-IDF in it, so it renders on a PC too. | `main/lumi/eyes.*`, `main/lumi/face.*` |
| Setup by QR: the Wi-Fi hotspot as a QR code, then the page that adds the device to your account. The Wi-Fi setup page is new, in English and Korean. | `main/lumi/face.cc`, `components/esp-wifi-connect` |
| Wi-Fi over USB with [Improv Serial](https://www.improv-wifi.com/serial/). | `main/lumi/improv.*` |
| A line to the phone between conversations: one small WebSocket, so the app can change the face, the volume, the language or the motors at any time. Stock xiaozhi firmware is reachable only while a conversation is open. | `main/lumi/link.*` |
| It answers to its name: "Hey Lumi", "루미야", or the name you gave the device. An ESP-SR MultiNet model hears it, and it listens only around speech. | `main/audio/wake_words/custom_wake_word.cc` |
| English and Korean in one build, switched at run time. | `scripts/gen_lang.py`, `main/lumi/link.cc` |
| Body detection: screen, sound, camera, battery, chips on I2C, servos on GPIO or a PCA9685. The server reaches them as MCP tools (`self.body.*`, `self.face.*`). | `main/lumi/body.*` |
| Why it last restarted, kept in RTC memory and sent with the next update check. After three crashes in a row it starts without the name model. | `main/lumi/bootlog.*` |
| A board for Espressif's QEMU (`-M esp32s3`), to run the firmware without hardware. | `main/boards/lumi-qemu` |

## Build

You need [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/release-v6.1/esp32s3/get-started/index.html).

```sh
. $IDF_PATH/export.sh
python scripts/build.py bread-compact-wifi-lcd --language en-US --wake-word lumi
```

`--wake-word lumi` matters: without it the build uses the stock "Hi ESP" wake word. The image for a blank board is `build/merged-binary.bin`:

```sh
esptool.py --chip esp32s3 write_flash 0x0 build/merged-binary.bin
```

The wiring for `bread-compact-wifi-lcd` is in `main/boards/bread-compact-wifi-lcd/config.h`. `python scripts/build.py --list-boards` lists every board.

The Lumi options are in `idf.py menuconfig` under "Lumi": the eyes (`LUMI_EYES`), the phone line (`LUMI_LINK`) and the servo pins (`LUMI_SERVO_GPIOS`).

## The server

The firmware speaks the xiaozhi protocol ([WebSocket](docs/websocket.md), [MCP](docs/mcp-protocol.md)) to the address in `CONFIG_OTA_URL`.

- The default is `https://device.avenpa.com/xiaozhi/ota/`. That is [Lumi](https://ai.avenpa.com), Avenpa's hosted assistant, a paid service with a 7-day trial. The same address also takes boards that run stock xiaozhi firmware.
- Any other xiaozhi-compatible server works for voice. The phone line and the run-time language switch need a server that speaks `lumi_ctl` (see `main/lumi/link.cc`).

## License

MIT, the same as upstream. See [LICENSE](LICENSE) and [NOTICE](NOTICE).

"Lumi" and the Lumi eyes are how Avenpa's own product looks. The code is yours to use under the license. Please give your own product its own name.
