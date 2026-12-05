# Contributing

Thanks for looking. A few notes so your time is well spent.

## Where a change belongs

- **Here:** anything under `main/lumi/`, the name model, the QR setup, the `lumi_ctl` line, the `lumi-qemu` board, and docs in `docs/lumi/`.
- **Upstream ([78/xiaozhi-esp32](https://github.com/78/xiaozhi-esp32)):** new boards, codecs, audio processing, the voice protocol. Fixes there reach every xiaozhi device, and this fork picks them up when it rebases.

## Before you open a pull request

1. Build at least `bread-compact-wifi-lcd` and `lumi-qemu`:

   ```sh
   python scripts/build.py bread-compact-wifi-lcd --language en-US --wake-word lumi
   python scripts/build.py lumi-qemu --name lumi-qemu
   ```

2. If you touched the face, boot `lumi-qemu` and look at the screen (see [docs/lumi/boards.md](docs/lumi/boards.md#qemu)).
3. Say in the pull request what you ran it on: a real board (which one) or QEMU only.

## Style

- Follow upstream's [code style](docs/code_style.md) in upstream files, and keep Lumi's hooks there to a line or two that call into `main/lumi/`.
- Comments explain why, briefly. Skip the history of how the code got here; that goes in the commit message.
- User-facing text goes through `lumi::Tr("한국어", "English")` or the language files in `main/assets/locales/`.

## Reporting a bug

Include the board, the firmware version (shown in the boot log and sent as `ver` in the hello), and the serial log around the problem. If the device restarted, the `Lumi-Boot` line in the log after the next boot says why.
