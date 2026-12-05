# Architecture

Lumi is a thin layer on xiaozhi-esp32. Almost everything lives in `main/lumi/`, with small hooks in upstream files. Keeping the hooks small keeps the fork easy to rebase on upstream.

```
main/
  lumi/
    eyes.*      eye engine: expressions, springs, blink, gaze, mood, and a small anti-aliased renderer (no ESP-IDF)
    face.*      the screen: eyes on black, the QR setup card, the notice pill (LVGL)
    link.*      the lumi_ctl control line and the face MCP tools
    body.*      what the device is built from, servos, the self.body.* tools
    improv.*    Improv Wi-Fi over the USB serial console
    bootlog.*   why the last run ended, and the safe boot
    third/      Nayuki QR code generator (MIT)
  audio/wake_words/custom_wake_word.cc   the device's name with an ESP-SR MultiNet model
  boards/lumi-qemu/                      a board for Espressif's QEMU
scripts/gen_lang.py                      several languages in one build
components/esp-wifi-connect/             the Wi-Fi setup page and captive portal changes
```

## Start-up

| Step | Code | What happens |
|---|---|---|
| 1 | `main.cc` → `BootlogStart()` | Reads and clears what the last run left in RTC memory. Runs first, before anything else can crash. |
| 2 | `Application::Initialize()` | Upstream start-up. The display constructor creates `lumi::Face` when `LUMI_EYES` is on (`lcd_display.cc`, `oled_display.cc`). |
| 3 | same | `Body::Detect()` probes the board: screen, codec, camera, battery, I2C chips by address and chip ID, servos. Then the face and body MCP tools are added and the Improv reader starts. |
| 4 | Wi-Fi | No saved network: the hotspot starts and the face shows it as a Wi-Fi QR code (`wifi_board.cc`). |
| 5 | OTA check (`ota.cc`) | The request carries `body` and the `Lumi-Boot` header. If the device is not added to an account yet, the face shows a QR for the add page and the 6-digit code. |
| 6 | `Link::Start()` | If the OTA response had `lumi_ctl`, the control line task starts. |
| 7 | `BootlogWatch()` | After the audio engine is up, a once-a-second stamp of uptime, state, free RAM and the audio task's stack. |

## Tasks and threads

- **Main task.** Upstream's event loop. Everything that touches the application or the display from another task goes through `Application::Schedule()`. Link messages are handled there.
- **`lumi_link`** (priority 2). Connects, pings every 25 s, reconnects with back-off. It only moves bytes; handling happens on the main task.
- **Face.** An LVGL timer inside the LVGL task draws the eyes into a canvas. Only the changed box is redrawn and sent to the panel.
- **Body.** A queue and a task play servo motions so a gesture never blocks the caller.
- **Improv.** Reads the console for `IMPROV` packets and skips ordinary log lines.

## The face

`eyes.cc` is plain C++: an `Eyes` state with spring physics per parameter, an `Expr` table of about thirty expressions, and a `Brain` that drifts mood and energy, looks around when idle, gets sleepy after 2 minutes and sleeps after 5. `render()` draws into a `Target` that can be RGB565, 8-bit grey or 1-bit mono, and returns the changed box.

`face.cc` maps device states and server emotions onto the eyes, and owns the few screens with text:

- the QR card for Wi-Fi setup and for adding the device (a white card, so dark modules scan on any screen),
- the 6-digit code,
- a small pill at the top for notices, volume and update progress,
- errors.

Text from the conversation is not shown; it only steers the eyes. Screens under 48 px cannot show a scannable QR, so the caller falls back to text.

## The link

See [protocol.md](protocol.md). Design points:

- **One TLS connection at a time.** The link closes whenever a conversation or update starts (`busy()` in `link.cc`). Boards without PSRAM cannot hold two TLS sessions.
- **The device is the client.** It needs no open port and works behind NAT.
- **The server decides.** Without `lumi_ctl` in the OTA response nothing changes from stock xiaozhi.
- **Rollback safety.** A new firmware is held as "pending verify" until the line connects, the server answers, or 3 minutes pass.

## The name

`custom_wake_word.cc` runs an ESP-SR MultiNet model with the device's name as custom commands: "hey lumi", "hi lumi", "okay lumi", "lumi" and a few spellings of it by default, or the phrases the server sends in a `wake` message. The English model is used for both languages; it also hears "루미야". The model only runs around speech, which keeps the CPU free otherwise. After three quick crashes in a row, `SafeBoot()` skips the model so the board stays usable from the button and the phone.

## Languages

Upstream builds one language per image. `scripts/gen_lang.py` can build several (`LANG_MULTI`), and `Lang::Use()` switches at run time. The choice is stored in NVS (`lumi/lang`) and survives restarts. Lumi builds English and Korean together.

## The body

`Body::Detect()` builds an inventory once at boot. I2C chips are recognised by address and, where possible, a chip-ID register, so a random device on the same address is not mistaken for a known part. PWM servos cannot announce themselves: on first setup the server moves each one with `self.body.wiggle` and asks the user which part moved, then stores it with `self.body.set_part`. Per-part limits (`max`, `flip`, `trim`) apply to every motion, including the small gestures that follow the face's emotions.

## Settings in NVS

| Namespace | Key | Meaning |
|---|---|---|
| `websocket` | `url`, `token`, `lumi_ctl`, ... | From the OTA response. |
| `lumi` | `lang` | The running language. |
| `lumi` | `wake_en`, `wake_say_en`, `wake_say_ko` | The device's name, from the server. |
| `qemu` | `audio` | QEMU only: a TCP port on the host for test audio. |

Servo parts and limits are stored by `body.cc` as well.
