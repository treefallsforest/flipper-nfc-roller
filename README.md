# NFC Roller

A Flipper Zero application (`.fap`) written in C using [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) that cycles through and emulates `.nfc` files stored on the SD card.

## Features

- Scans `/ext/nfc/` (`EXT_PATH("nfc")`) for all `.nfc` files, automatically skipping subdirectories (such as `assets`) and hidden dotfiles (`.`).
- Displays the active filename, card index (e.g., `1/10`), current delay interval in seconds, and status (`Stopped` / `Rolling`).
- Uses Flipper Zero's `nfc_device_load` and `nfc_listener` APIs to emulate each card in sequence.
- Properly stops and frees `NfcListener` and `NfcDevice` instances between every switch and upon exit.

## Controls

| Button | Action |
| --- | --- |
| **OK** | Start / stop automatic rolling |
| **Up / Down** | Adjust switching delay (`0.5 s` steps, `0.5 s` – `5.0 s`, default `1.0 s`) |
| **Left / Right** | Manually step to the previous / next card |
| **Back** | Stop emulation and exit the app |

## Building

Install [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) and build the `.fap`:

```sh
ufbt
```

The compiled application is written to `dist/nfc_roller.fap`. Copy it to `/ext/apps/NFC/nfc_roller.fap` on your Flipper Zero SD card, or launch it directly over USB:

```sh
ufbt launch
```

## Legal Notice

This software is for educational and personal backup purposes only. Ensure you comply with local laws and only use it with tags and data you own.
