# Boards

## Which boards

Every board in `main/boards/` builds from upstream. With the Lumi options on, these have been built:

| Board | Screen | Tested on hardware |
|---|---|---|
| `bread-compact-wifi-lcd` | 240x320 ST7789 (SPI) | 0.0.1 and 0.0.2 on a real board; 0.0.3 and 0.0.4 only in QEMU (0.0.5 changes no code); 0.0.6 built only |
| `bread-compact-wifi` | 128x64 SSD1306 OLED, 1-bit eyes | built only |
| `otto-robot` | 240x240 | built only; its servos have not been moved by this firmware |
| `lumi-qemu` | 240x320 framebuffer | QEMU |

Other boards are likely to work: the face draws through LVGL at any size and colour depth, and the Lumi code has no board-specific parts. They have not been tried.

## Building for another board

```sh
python scripts/build.py --list-boards
python scripts/build.py <board> --language en-US --wake-word lumi
```

The name model (ESP-SR MultiNet) is meant for boards with PSRAM. On a board without PSRAM, leave `--wake-word lumi` out; it then uses the board's default wake word, and the phone can still start a conversation.

A board with 4 MB flash has no second app slot, so it cannot take over-the-air updates (`update` is missing from its `caps`).

To add a new board, follow upstream's [custom-board.md](../custom-board.md). Nothing Lumi-specific is needed; `LUMI_EYES` and `LUMI_LINK` default to on.

## Servos

Two kinds are found:

- **PWM servos on GPIO pins.** List the pins in `menuconfig` under *Xiaozhi Assistant > Lumi > Servo GPIOs*, e.g. `38,39`. They use LEDC timer 3 and channels from 2 up (channels 0 and 1 are often the backlight).
- **A PCA9685 on I2C** at 0x40 to 0x47, found by itself on the board's I2C bus. Its 16 channels become servos 100 to 115.

A servo does not say which part it moves. On first setup the server calls `self.body.wiggle` on each one, asks the user what moved, and stores the answer with `self.body.set_part` (NVS namespace `lumi_body`). From then on the face's emotions come with small gestures, within the limits set by `self.body.set_limits`. `self.body.stop` releases every servo.

The servo code has been exercised in QEMU and with the MCP tools, not on a real servo. Start with the limits low.

## QEMU

`lumi-qemu` is the `bread-compact-wifi-lcd` as far as the firmware can tell, running in Espressif's QEMU:

| Part | In QEMU |
|---|---|
| Screen | a 240x320 RGB565 framebuffer in PSRAM (`lumi_fb`), with the SPI timing of the real board |
| Network | QEMU's open_eth Ethernet with user networking; the host is `10.0.2.2` |
| Sound | silence by default; a TCP bridge to the host for tests (NVS `qemu/audio` = port) |
| Wake word | off in `lumi-qemu`, on in `lumi-qemu-kws` |

Build and run it:

```sh
python scripts/build.py lumi-qemu --name lumi-qemu
cp build/merged-binary.bin flash.bin && truncate -s 16M flash.bin   # QEMU takes 2, 4, 8 or 16 MB images
head -c 1024 /dev/zero > efuse.bin
SDL_VIDEODRIVER=offscreen qemu-system-xtensa -M esp32s3 -m 8M -display sdl \
  -drive file=flash.bin,if=mtd,format=raw \
  -drive file=efuse.bin,if=none,format=raw,id=efuse \
  -global driver=nvram.esp32s3.efuse,property=drive,value=efuse \
  -global driver=timer.esp32s3.timg,property=wdt_disable,value=true \
  -global driver=ssi_psram,property=is_octal,value=true \
  -nic user,model=open_eth -serial stdio -monitor none
```

QEMU needs a display backend: with `-nographic` it crashes a few seconds into the boot, so the command uses SDL on its offscreen driver. A healthy boot prints `App version: 0.0.5`, `LumiFace: screen 240x320 up`, and a `LUMIPERF` line every 2 seconds.

`qemu-system-xtensa` comes with ESP-IDF (`python $IDF_PATH/tools/idf_tools.py install qemu-xtensa`). The OTA address in this build is `http://10.0.2.2:9443/xiaozhi/ota/`, so run a server there on the host, or change `CONFIG_OTA_URL` in `main/boards/lumi-qemu/config.json`.

To see the screen, read `lumi_fb` from guest memory over QMP (`memsave`); the board prints `LUMIPERF` lines with frame and CPU numbers every 2 seconds.

The audio bridge frames are `[type u8][length u16 LE][bytes]`: type 1 is the microphone (16 kHz PCM from the host), 2 a button, 3 the speaker (24 kHz PCM to the host).
