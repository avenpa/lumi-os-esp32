# Lumi OS for ESP32

Firmware that turns an ESP32-S3 voice board into a Lumi device: two eyes on the screen, a voice you talk to, and a line to your phone.

It is a fork of [78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32) (MIT) at upstream commit `831ffd1`. Upstream does the hard part: boards, audio, the voice protocol. This fork changes what the device looks like, how it is set up, and how the server reaches it between conversations.

<p>
  <img src="docs/lumi/eyes.gif" width="200" alt="Lumi's eyes">
  <img src="docs/lumi/expressions.png" width="520" alt="The expressions: neutral, happy, sad, curious, sleep and others">
</p>

## Status

Version 0.0.6. This is a source release, as is.

- A board that checks for updates at ai.avenpa.com updates itself when it starts, to the newest build for its exact board. Since 0.0.6 it installs only updates signed with the key in `main/ota_key.h` ([docs/ota.md](docs/ota.md)). Prebuilt images are attached to [GitHub Releases](https://github.com/avenpa/lumi-os-esp32/releases) for one board; for anything else, build it yourself.
- A real `bread-compact-wifi-lcd` board ran 0.0.1 and 0.0.2. The fixes in 0.0.3 and 0.0.4 (an idle restart, a slower screen clock) were tested only on the QEMU board (`lumi-qemu`). 0.0.5 changes comments and docs, not behaviour. 0.0.6 (signed updates, a password on the setup hotspot) has not run on a real board or in QEMU yet. See [CHANGELOG.md](CHANGELOG.md).
- The other boards come from upstream. With the Lumi options on, only `bread-compact-wifi-lcd`, `bread-compact-wifi` (128x64 OLED) and `otto-robot` have been built. The servo code has not moved a real servo.

## Flash a prebuilt image

For a `bread-compact-wifi-lcd` (ESP32-S3 with 16 MB flash and PSRAM, a 240x320 ST7789 screen, wiring in [config.h](main/boards/bread-compact-wifi-lcd/config.h)):

1. Download `lumi-os-esp32-<version>-bread-compact-wifi-lcd.bin` from the latest [release](https://github.com/avenpa/lumi-os-esp32/releases).
2. Connect the board over USB and write the file at offset `0x0`:

   ```sh
   pip install esptool
   esptool --chip esp32s3 write-flash 0x0 lumi-os-esp32-0.0.6-bread-compact-wifi-lcd.bin
   ```

   No Python? Espressif's browser flasher at <https://espressif.github.io/esptool-js/> does the same in Chrome or Edge: add the file at address `0x0` and press Program.
3. The board starts a Wi-Fi hotspot and shows it as a QR code. Join it with your phone and pick your Wi-Fi.

The prebuilt image talks to Lumi's hosted server (see [The server](#the-server)). To use another server, build it yourself with your own `CONFIG_OTA_URL`.

## Build

You need [ESP-IDF v6.1](https://docs.espressif.com/projects/esp-idf/en/release-v6.1/esp32s3/get-started/index.html).

```sh
. $IDF_PATH/export.sh
python scripts/build.py bread-compact-wifi-lcd --language en-US --wake-word lumi
esptool --chip esp32s3 write-flash 0x0 build/merged-binary.bin
```

- `--wake-word lumi` matters. Without it the build uses the stock "Hi ESP" wake word.
- `--language` sets the language the device starts in. English and Korean are both built in and switch at run time.
- `python scripts/build.py --list-boards` lists every board.
- The Lumi options are in `idf.py menuconfig` under *Xiaozhi Assistant > Lumi*: the eyes (`LUMI_EYES`), the line to the phone (`LUMI_LINK`) and servo pins (`LUMI_SERVO_GPIOS`).

To run it without hardware, build the `lumi-qemu` board and start it in [Espressif's QEMU](https://github.com/espressif/qemu) (`-M esp32s3`). See [docs/lumi/boards.md](docs/lumi/boards.md#qemu).

## What Lumi changes

| What | Where |
|---|---|
| Only the eyes on the screen. Words appear only when you must read them (Wi-Fi setup, the add code, an update, an error). The eye engine has no ESP-IDF dependency, so it also renders on a PC. | `main/lumi/eyes.*`, `main/lumi/face.*` |
| Setup by QR: the Wi-Fi hotspot as a QR code, then the page that adds the device to your account. A new Wi-Fi setup page in English and Korean. | `main/lumi/face.cc`, `components/esp-wifi-connect` |
| Wi-Fi over USB with [Improv Serial](https://www.improv-wifi.com/serial/). | `main/lumi/improv.*` |
| A line to the phone between conversations: one small WebSocket, so the app can change the face, volume, language or motors at any time. Stock xiaozhi firmware is reachable only while a conversation is open. | `main/lumi/link.*` |
| It answers to its name: "Hey Lumi", "루미야", or the name you give the device. An ESP-SR MultiNet model listens for it, only around speech. | `main/audio/wake_words/custom_wake_word.cc` |
| English and Korean in one build, switched at run time. | `scripts/gen_lang.py`, `main/lumi/link.cc` |
| Body detection: screen, sound, camera, battery, I2C chips, servos on GPIO or a PCA9685. The server reaches them as MCP tools (`self.body.*`, `self.face.*`). | `main/lumi/body.*` |
| The reason for the last restart, kept in RTC memory and sent with the next update check. After three quick crashes in a row it boots without the name model. | `main/lumi/bootlog.*` |
| A board for Espressif's QEMU, to run the firmware without hardware. | `main/boards/lumi-qemu` |

## The server

The firmware speaks the xiaozhi protocol ([WebSocket](docs/websocket.md), [MCP](docs/mcp-protocol.md)) to the address in `CONFIG_OTA_URL`.

- **Lumi (default).** `https://device.avenpa.com/xiaozhi/ota/` is [Lumi](https://ai.avenpa.com), Avenpa's hosted assistant: a paid service with a 7-day trial. It also accepts boards running stock xiaozhi firmware.
- **Your own server.** Any xiaozhi-compatible server works for voice, for example the open-source [xiaozhi-esp32-server](https://github.com/xinnan-tech/xiaozhi-esp32-server) (MIT), which you host yourself. Set its OTA address with `idf.py menuconfig` (*Xiaozhi Assistant > Default OTA URL*) and build.
- The phone line and the run-time language switch need a server that answers with `lumi_ctl`. Without it the device behaves like stock xiaozhi there. The messages are in [docs/lumi/protocol.md](docs/lumi/protocol.md).

## Documentation

| | |
|---|---|
| [Architecture](docs/lumi/architecture.md) | How the Lumi parts sit on top of xiaozhi: tasks, the face, the link, the body, the boot log. |
| [Protocol](docs/lumi/protocol.md) | The `lumi_ctl` WebSocket, the OTA fields Lumi adds, and the MCP tools. |
| [Boards](docs/lumi/boards.md) | Building for other boards, adding servos, and running in QEMU. |
| [Upstream docs](docs/) | xiaozhi's own pages: custom boards, MCP, WebSocket, MQTT+UDP, OTA. |
| [Lumi docs](https://docs.avenpa.com/open-source/esp32/) | The same material on the web, with the Lumi user guide. |

## Contributing

Issues and pull requests are welcome. See [CONTRIBUTING.md](CONTRIBUTING.md). Changes that belong to every xiaozhi board (audio, codecs, a new board) are better sent to [upstream](https://github.com/78/xiaozhi-esp32).

## License

MIT, the same as upstream. See [LICENSE](LICENSE) and [NOTICE](NOTICE) for third-party parts.

"Lumi" and the Lumi eyes are how Avenpa's own product looks. The code is yours to use under the license; please give your own product its own name.
