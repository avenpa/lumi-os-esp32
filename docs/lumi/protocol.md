# Protocol: what Lumi adds to xiaozhi

The voice side is unchanged xiaozhi: the OTA check, then a WebSocket (or MQTT+UDP) per conversation, with MCP tool calls inside it. See the upstream [ota.md](../ota.md), [websocket.md](../websocket.md) and [mcp-protocol.md](../mcp-protocol.md).

Lumi adds three things:

1. a few fields in the OTA exchange,
2. a second, small WebSocket, `lumi_ctl`, that stays open while the device is idle,
3. MCP tools for the face and the body.

A server that ignores all of this gets a device that behaves like stock xiaozhi.

## OTA check

### Request

The device sends the usual xiaozhi OTA request to `CONFIG_OTA_URL`, plus:

| Where | Field | Meaning |
|---|---|---|
| JSON body | `body` | What the device is built from: screen, audio, camera, battery, I2C chips and servos. Same JSON as the `self.body.describe` tool. |
| Header | `Lumi-Boot` | Why the last run ended, when there is something to say. A string of `key=value` pairs, e.g. `r=panic n=1 safe=0 up=37 st=idle ram=10432/3120 afe=212 ps=6120 t=audio_afe c1 x=fault pc=4201abcd ...`. |

`Lumi-Boot` keys:

| Key | Meaning |
|---|---|
| `r` | Reset reason: `power`, `sw`, `panic`, `int_wdt`, `task_wdt`, `wdt`, `brownout`, and so on. |
| `n` | Quick crashes in a row. |
| `safe` | `1` when this boot skipped the wake-word model after repeated crashes. |
| `up` | Seconds the previous run lasted. |
| `st` | Device state when it ended. |
| `ram` | Free internal RAM at the last once-a-second stamp / the lowest seen in that run, in bytes. |
| `afe` | Unused stack of the audio front-end task, in bytes. |
| `ps` | Free PSRAM at the last stamp, in KB. |
| `t`, `x`, `pc`, ... | For a crash: the task, the core, the exception, the program counter and a few registers. |

The exact list is in `main/lumi/bootlog.cc`. The values survive a restart or a crash, not a power cut.

### Response

Inside the response's `websocket` object, the device stores every key it gets. Lumi uses one more:

```json
{
  "websocket": {
    "url": "wss://example.com/xiaozhi/v1/",
    "token": "…",
    "lumi_ctl": "wss://example.com/lumi/ctl"
  }
}
```

If `lumi_ctl` is absent, the device never opens the control line.

## The control line (`lumi_ctl`)

A WebSocket from the device to the `lumi_ctl` address, open while the device is idle. The device closes it when a conversation or an update starts (one TLS connection at a time, for boards without PSRAM) and opens it again afterwards. During a conversation the server sends the same calls over the voice WebSocket instead.

### Connecting

Headers, the same as the voice WebSocket:

| Header | Value |
|---|---|
| `Authorization` | `Bearer <token>` from the OTA response |
| `Protocol-Version` | `1` |
| `Device-Id` | the MAC address |
| `Client-Id` | the board's UUID |

- The device pings every 25 seconds and reconnects if nothing arrives for 70 seconds.
- Retries back off from 2 to 60 seconds.
- HTTP 401 or 403 on connect means the server no longer knows the token. The device forgets it and restarts once, so the boot's OTA check can show the add code again. A second refusal after that restart only waits 60 seconds.
- Close code `4001` means another board with the same `Client-Id` took the line (a cloned flash, for example). The device waits about a minute before trying again.
- A newly updated firmware is marked valid once the line connects, or once any HTTP answer arrives, or after 3 minutes without a crash. If it restarts before that, the bootloader rolls back.

### Device to server

All messages are JSON text frames.

**`hello`**, right after connecting:

```json
{"type":"hello","lumi":1,"state":"idle","ver":"0.0.6","kind":"esp","lang":"en-US",
 "boot":"0123456789ab","caps":["web","update","volume","brightness","lang","wake"]}
```

| Field | Meaning |
|---|---|
| `state` | `starting`, `wifi`, `activating`, `idle`, `connecting`, `listening`, `speaking`, `upgrading`, `error` |
| `ver` | Firmware version (`PROJECT_VER`). |
| `lang` | The language of its own words and prompts. |
| `boot` | Random per boot, the same across reconnects. Two boards sharing a `Client-Id` have different values. |
| `caps` | What the server may ask: `web` always; `update` if there is a second app slot; `volume` with an audio codec; `brightness` with a backlight; `body` with known motors; `lang` when several languages are built in; `wake` when it answers to its name. |

**`state`**, on each state change while the line is open. It also carries `bat` (0 to 100, boards with a battery) and `rssi` (Wi-Fi, dBm) when they change, checked about once a minute:

```json
{"type":"state","state":"idle","bat":82,"rssi":-61}
```

**`wake`**, what the device answers to. Sent after the hello once audio is up, and after each name or language change:

```json
{"type":"wake","by":"mn-en","say":"Hey Lumi","en":"hey nova|nova","say_en":"Hey Nova","say_ko":"노바야"}
```

`by` is `mn-en` or `mn-cn` (a MultiNet name model), `wakenet` (a fixed wake word from older assets) or empty (none). `en`, `say_en` and `say_ko` echo what the server sent last.

**`lang`**, the reply to a `lang` message: the language it now runs.

**`mcp`**, the reply to an `mcp` call: `{"type":"mcp","payload":<JSON-RPC response>}`.

### Server to device

| `type` | Fields | What the device does |
|---|---|---|
| `mcp` | `payload`: a JSON-RPC MCP request | Runs it with the same tools the voice server uses, replies with `mcp`. |
| `talk` | | Opens a conversation as if woken by its name. |
| `web` | `what`: `typing`, `thinking`, `reply`, `idle`; `mood`: an expression name | Shows the web chat's state on the eyes. Only while idle. |
| `update` | | Runs the OTA check now. |
| `lang` | `lang`, e.g. `en-US` or `ko-KR` | Switches language if it is built in, keeps it across boots, replies with `lang`. |
| `wake` | `en`: phrases, lower-case a-z, spaces and `\|`, up to 240 chars; `say_en`, `say_ko`: what to tell people to say, up to 60 chars | Stores the device's name for the name model, reloads it, replies with `wake`. A value it cannot take is ignored. |
| `quiet` | `left`: milliseconds, 0 to end | Do not disturb: the resting face is sleepy. It still wakes to its name, and alarms still ring. |
| `ring_done` | `id` | An alarm or timer was answered elsewhere: stop ringing it here. |

## MCP tools

Lumi adds these tools next to upstream's `self.*` tools (`self.get_device_status`, `self.audio_speaker.set_volume`, `self.screen.set_brightness` and others).

| Tool | Who | Does |
|---|---|---|
| `self.face.show` | user only | Shows an expression for a few seconds. `expression`: one of the names in `main/lumi/eyes.cc` (`happy`, `sad`, `surprised`, `sleepy`, `curious`, `love`, `laugh`, `confused` and about twenty more). |
| `self.face.look` | user only | Looks toward `x`, `y` (-100 to 100) for a few seconds. |
| `self.body.describe` | AI | The parts the device has (the `body` JSON). |
| `self.body.wiggle` | AI | Moves one servo a little, to find out which part it is. |
| `self.body.set_part` | AI | Names a servo's part (`head_pan`, `head_tilt`, `arm_left`, ...). Stored on the device. |
| `self.body.move` | AI | Moves a named part to an angle over a time. |
| `self.body.gesture` | AI | `nod`, `shake`, `tilt`, `up`, `down`, `happy`. |
| `self.body.set_limits` | AI | Per-part limits: `{"<part>": {"max": 10..90, "flip": bool, "trim": -30..30}}`. Replaces the whole set. |
| `self.body.stop` | AI | Drops queued motion and releases every servo. |

"User only" tools are listed only when `tools/list` asks for them with `withUserTools` (see upstream [mcp-protocol.md](../mcp-protocol.md)), so a voice model does not see them by default; the app calls them over the control line. `self.body.describe` is always there; the other `self.body.*` tools exist only on boards that found servos.
