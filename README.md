# NFC Roller

A Flipper Zero application (`.fap`) written in C using [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) that cycles through and emulates `.nfc` files stored on the SD card.

## Features

- Scans `/ext/nfc/` (`EXT_PATH("nfc")`) for all `.nfc` files, automatically skipping subdirectories (such as `assets`) and hidden dotfiles (`.`).
- All keys are selected by default, with a built-in **Select Keys** menu (`Select All`, `Select None`, and per-key toggles).
- Continuously loops through the selected keys, wrapping back to the first key after the last one.
- Displays the active filename, card index (e.g., `1/10`), current delay interval in seconds, and status (`Stopped` / `Rolling`).
- Uses Flipper Zero's `nfc_device_load` and `nfc_listener` APIs to emulate each card in sequence.
- Properly stops and frees `NfcListener` and `NfcDevice` instances between every switch and upon exit.

## Controls

### Main View

| Button | Action |
| --- | --- |
| **OK** | Start / stop automatic rolling |
| **Up / Down** | Adjust switching delay (`0.5 s` steps, `0.5 s` – `5.0 s`, default `1.0 s`) |
| **Right** | Open **Select Keys** menu |
| **Left** | Manually advance to the next selected key |
| **Back** | Stop emulation and exit the app |

### Select Keys View

| Button | Action |
| --- | --- |
| **Up / Down** | Navigate `Select All`, `Select None`, and individual `.nfc` files |
| **OK** | Trigger `Select All` / `Select None` or toggle `[x]` / `[ ]` for the highlighted key |
| **Back / Left** | Return to the main view |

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
