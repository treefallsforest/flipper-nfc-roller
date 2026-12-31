# NFC Roller

A Flipper Zero application (`.fap`) written in C using [uFBT](https://github.com/flipperdevices/flipperzero-ufbt) that cycles through and emulates `.nfc` files stored on the SD card.

## Features

- Scans `/ext/nfc/` (`EXT_PATH("nfc")`) by default for all `.nfc` files, automatically skipping subdirectories (such as `assets`) and hidden dotfiles (`.`).
- Built-in folder browser inside the **Select Keys** menu (`Dir: /ext/nfc`) to pick any directory on the SD card.
- All keys in the active folder are selected by default, with `Select All`, `Select None`, and per-key toggles.
- Continuously loops through the selected keys, wrapping back to the first key after the last one.
- Displays the active filename, card index (e.g., `1/10`), emulation delay, inter-card gap, and status (`Stopped` / `Rolling` / `Gap`).
- Configurable silent pause (**Gap**) between cards (`0.0 s` – `2.0 s` in `0.2 s` steps, default `0.2 s`) for readers that need a card-removal pause before accepting the next tag.
- Uses Flipper Zero's `nfc_device_load` and `nfc_listener` APIs to emulate each card in sequence, safely falling back to parent protocols (e.g. `MIFARE DESFire` / `MIFARE Plus` → `ISO14443-4A`) and automatically skipping unsupported or unreadable files without crashing.
- Properly stops and frees `NfcListener` and `NfcDevice` instances between every switch and upon exit.

## NFC Capabilities & Protocol Support

NFC Roller supports all NFC card emulation protocols provided by the Flipper Zero firmware (`nfc_device_load` + `nfc_listener`):

- **Direct emulation:**
  - `ISO 14443-3A` (NFC-A)
  - `ISO 14443-4A` (NFC-A)
  - `MIFARE Ultralight` / `NTAG`
  - `MIFARE Classic` (Mini / 1K / 4K)
  - `FeliCa`
- **Parent-protocol fallback (matching Flipper's built-in NFC app):**
  - `MIFARE DESFire` (EV1 / EV2 / EV3) → emulated at `ISO 14443-4A` level (UID, ATQA, SAK, ATS)
  - `MIFARE Plus` → emulated at `ISO 14443-4A` level (UID, ATQA, SAK, ATS)
- **Unsupported / unreadable files:** Protocols without `nfc_listener` support in Flipper's SDK (`ISO 15693-3`, `SLIX`, `ISO 14443-3B`, `ISO 14443-4B`, `ST25TB`) or corrupted `.nfc` files are automatically skipped without crashing.
- **Accurate emulation timing:** The active roll duration (`Delay`, `0.5 s` – `5.0 s`, default `3.0 s`) starts **only after** loading the `.nfc` file from the SD card and starting `nfc_listener`, so loading large 4K cards never reduces active emulation time.
- **Inter-card RF silence (`Gap`):** Optionally stops emulation for `0.0 s` – `2.0 s` (default `0.2 s`) between cards for readers that require a card-removal pause before accepting the next UID.

## Reading and Preparing Keys

NFC Roller does not read, crack, or extract NFC cards itself. Reading and saving NFC keys relies entirely on Flipper Zero's built-in **NFC** application:

1. Use Flipper Zero's built-in **NFC → Read** (and any standard Flipper NFC tools) to read and save your tags as `.nfc` files.
2. By default, Flipper Zero saves them to `/ext/nfc/` on the SD card, which NFC Roller scans automatically (or you can choose another folder from the **Keys → Dir** menu).

## Controls

### Main View

| Button | Action |
| --- | --- |
| **OK** | Start / stop automatic rolling |
| **Up / Down** | Adjust switching delay (`0.5 s` steps, `0.5 s` – `5.0 s`, default `3.0 s`) |
| **Right** | Open **Select Keys** menu |
| **Left** | Manually advance to the next selected key |
| **Back** | Stop emulation and exit the app |

### Select Keys View

| Button | Action |
| --- | --- |
| **Up / Down** | Navigate `Dir: ...`, `Gap: < 0.2 s >`, `Select All`, `Select None`, and individual `.nfc` files |
| **OK** | Open folder browser (`Dir:`), cycle `Gap`, trigger `Select All` / `Select None`, or toggle `[x]` / `[ ]` |
| **Left / Right** | Adjust `Gap` (`0.0 s` – `2.0 s`, `0.2 s` steps) when highlighted; `Left` on other rows returns to the main view |
| **Back** | Return to the main view |

### Folder Browser View

| Button | Action |
| --- | --- |
| **Up / Down** | Navigate `[Use this folder]`, `.. (Up)`, and subdirectories |
| **OK** | Select current folder, go up, or enter a subdirectory |
| **Left** | Go up one directory level |
| **Back** | Cancel and return to **Select Keys** |

## Installation (Prebuilt `.fap`)

You don't need to compile the app yourself if you are running Flipper Zero Official Firmware **1.5.1** (API `88.2`):

1. Download the ready-to-use `nfc_roller.fap` from the [Latest Release](https://github.com/treefallsforest/flipper-nfc-roller/releases/latest) or directly from [`dist/nfc_roller.fap`](dist/nfc_roller.fap).
2. Connect your Flipper Zero via USB and open **qFlipper** → **File Manager**.
3. Copy `nfc_roller.fap` to `SD Card/apps/NFC/nfc_roller.fap`.
4. Launch **Apps → NFC → NFC Roller** on your Flipper Zero.

## Building from Source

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

## License

This project is licensed under the [MIT License](LICENSE).
