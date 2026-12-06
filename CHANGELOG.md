# Changelog

Versions are this fork's own (`PROJECT_VER`), not upstream xiaozhi's. All are based on upstream commit `831ffd1`.

## 0.0.6 (2026-12-06)

- Security: updates from an `avenpa.com` OTA server must now be signed (ECDSA P-256 over SHA-256 of the image, `firmware.sig`) and served over https; the board checks the signature before it switches to the new image. A server you set yourself is unchanged: unsigned still works there. See `docs/ota.md`, `scripts/sign_ota.py`.
- Security: the Wi-Fi setup hotspot is now WPA2 with a random 8-digit password per setup session, shown on the setup card (the QR joins in one tap) or spoken digit by digit when there is no screen.
- Not run on a real board; not run in the emulator.

## 0.0.5 (2026-12-05)

- First public source release. Code comments rewritten for outside readers; no change in behaviour from 0.0.4.
- New docs: [architecture](docs/lumi/architecture.md), [protocol](docs/lumi/protocol.md), [boards](docs/lumi/boards.md).
- A prebuilt image for `bread-compact-wifi-lcd` on GitHub Releases.

## 0.0.4 (2026-12-04)

- `bread-compact-wifi-lcd`: the screen's SPI clock is 20 MHz instead of 40, for more margin on long or loose wiring. Tested in QEMU only.

## 0.0.3 (2026-12-04)

- Fixed a restart every few seconds to a minute while idle on `bread-compact-wifi-lcd`, caused by the name model's scheduler. Tested in QEMU only.
- The reason for the last restart is sent with the next update check (`Lumi-Boot` header).
- After three quick crashes in a row the device boots without the name model (safe boot).

## 0.0.2 (2026-12-01)

- It answers to its name: "Hey Lumi", "루미야", or a name set from the app.
- English and Korean in one build, switched at run time.

## 0.0.1 (2026-11-28)

- Lumi's eyes on the screen, QR setup, Improv Wi-Fi over USB.
- The `lumi_ctl` control line, body detection and servo tools.
- Rollback protection until the control line connects.
- The `lumi-qemu` board.
