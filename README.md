# ESP32 Typing Trainer

A typing-practice board built on a Cheap Yellow Display (CYD). It shows a
Sentence of the Day on the 2.8" TFT and tracks your words per minute
and accuracy as you type it on a Bluetooth keyboard. No speaker is
fitted in the current build — the trainer is silent.

Built with ESP-IDF v5.4.4, with Arduino 3.3.13 as an ESP-IDF component.

> **Status, 2026-12-19:** the v1.0.0 release build (built by
> GitHub Actions, flashed from the release `.bin` files) is verified
> on a Stemedu dual-USB CYD board (ILI9341, confirmed by reading
> the panel ID registers): runtime WiFi setup, the Logitech K810
> pairs, typing registers with live WPM / accuracy, and WiFi
> fetches a fresh daily sentence. The current build is silent
> (`USE_SPEAKER 0`) — see below.

## What it does

1. On boot it fetches a fresh Sentence of the Day over WiFi (if
   configured) and shows it on the TFT.
2. Correct letters turn green, wrong letters turn red. Live WPM and
   accuracy show in the top bar. The timer starts on your first keystroke.
3. When you finish, it shows your result and saves your best WPM in
   NVS flash.
4. `Enter` = next lesson. `Esc` = restart the Sentence of the Day.

## Hardware

| Part | Notes |
|---|---|
| Cheap Yellow Display, ESP32-2432S028R | Original ESP32 (Classic Bluetooth), 2.8" 320×240 TFT, resistive touch. The firmware hard-codes an ILI9341 panel — see the note below. |
| Logitech K810 keyboard | Bluetooth 3.0 **Classic**, not BLE. Easy-Switch F1/F2/F3. |
| (Optional) 8 Ω, 1 W speaker, 2-pin JST 1.25 mm | Not used in the current build (`USE_SPEAKER 0`). The CYD amp (SC8002B) drives the P4 header on GPIO26 if you re-enable audio. |

No speaker or amplifier is needed for the current silent build.

### Panel warning: check your display chip first

Dual-USB CYD2USB boards ship with ILI9341, ST7789, or ILI9342 depending
on batch, and the listing name does not settle it. This firmware
hard-codes `lgfx::Panel_ILI9341`. If your board is not ILI9341, the
screen will come up wrong or dark.

The sure check is to ask the chip itself: read register D3h (RDID4)
indexed — `41 00 93 41` means ILI9341. A small diagnostic that does
exactly that over the CYD's SPI bus lives in a companion project;
flash it first if you are unsure, and only flash this firmware once
the chip is confirmed ILI9341.

## How it works

- **WiFi first, then Bluetooth — never both at once.** WiFi and
  Classic Bluetooth share one 2.4 GHz radio. At boot the trainer
  connects to WiFi and gets the date from NTP, which picks today's
  sentence from a curated plain-sentence list
  (`USE_CURATED_SENTENCES 1`, the default), then turns WiFi off and
  starts Classic Bluetooth. Typing itself is always offline after
  boot. With `USE_CURATED_SENTENCES 0` it instead fetches a quote
  from ZenQuotes `/today` (free, no key), filtered to plain single
  sentences.
- **Offline fallback.** If WiFi is blank, down, or the fetch fails,
  it falls back to a rotating set of built-in sentences.
- **Silent build.** `USE_SPEAKER 0` in `main/main.cpp` skips all
  speech and MP3 downloads; WiFi still provides the date that picks
  the daily sentence. The Talkie / Google TTS code is still in the
  tree behind that flag.
- **Bluetooth HID host.** Uses Espressif's `esp_hid_host` API
  (`esp_hid_gap_init` + `esp_hidh_init` + scan task), based on the
  `examples/bluetooth/esp_hid_host` example in ESP-IDF v5.4.
  Pairing is stored in NVS and should auto-reconnect; if the
  keyboard drops, the trainer keeps re-scanning.

## Build from source

### Prerequisites

- ESP-IDF v5.4.4 (`release/v5.4` branch)
- git, CMake, Ninja, Python 3

```bash
git clone --branch release/v5.4 --recursive https://github.com/espressif/esp-idf.git ~/esp-idf
cd ~/esp-idf && ./install.sh esp32 && . ./export.sh
```

Then, in this project directory:

```bash
idf.py set-target esp32
idf.py build
```

The first build downloads the Arduino component and its dependencies
from the Espressif component registry and takes several minutes.
Later builds are incremental. The silent app binary is about
0.9 MB and fits the 3 MB app partition with about 70% free.

### NixOS notes

- The ESP-IDF installer needs `programs.nix-ld.enable = true` in
  `/etc/nixos/configuration.nix`, plus `libusb1` in
  `programs.nix-ld.libraries` (for openocd), then
  `sudo nixos-rebuild switch`.
- esptool v5 is just `esptool` (not `esptool.py`), and it has no
  `monitor` subcommand. Use picocom for the serial log:
  `nix-shell -p picocom --run "sudo picocom -b 115200 /dev/ttyUSB0"`
  (exit with Ctrl-A then Ctrl-X).
- If `/dev/ttyUSB0` is not readable, flash with sudo
  (`sudo -E idf.py -p /dev/ttyUSB0 flash`), or add `dialout` to
  your user's `extraGroups` and log out and back in.

## Configure WiFi (runtime, no rebuild)

WiFi credentials are **not** compiled in. On first boot the board
starts its own WiFi network, `TypingTrainer-Setup`, and shows
instructions on the screen:

1. Join `TypingTrainer-Setup` with your phone.
2. Open http://192.168.4.1
3. Pick your home network, enter its password, save.

The board stores the credentials in flash (NVS), restarts, and
joins your network on every boot after that. To change networks,
power on normally and press the **BOOT** button when the screen
prompts, within 3 seconds of boot, then repeat. (Do not hold BOOT
while powering on — that puts the ESP32 in download mode and the
firmware never starts.) If nobody configures anything within
3 minutes, it continues offline.

So a release `.bin` works as-is — no local rebuild with your
password, and no password in the repo or the firmware. The
`WIFI_SSID` / `WIFI_PASS` constants in `main/main.cpp` remain only
as an override for local builds; leave them empty in anything you
publish. `TIME_ZONE` in the same block sets the timezone as a
POSIX TZ string with daylight-saving rules (default
`EST5EDT,M3.2.0,M11.1.0`, US Eastern).

## Flash

```bash
idf.py -p /dev/ttyUSB0 flash
```

Replace `/dev/ttyUSB0` with your board's serial port (on Linux check
`dmesg` after plugging it in; on macOS it is something like
`/dev/cu.usbserial-*`). Flash over the **micro-USB** port — on
dual-USB boards the USB-C port lacks CC-line resistors and will not
work with USB-C to USB-C cables.

Watch the log at 115200 baud. You should see the trainer banner,
then `Scanning for K810` (or the WiFi fetch first, if configured).

### Flashing a release `.bin`

For a normal update on a board already running this project, flash
**only the app bin** at `0x10000`. That leaves NVS and LittleFS
alone, so saved WiFi credentials, best WPM, and the paired keyboard
survive:

```bash
esptool --chip esp32 --port /dev/ttyUSB0 write-flash \
  0x10000 esp32-typing-trainer-vX.Y.Z.bin
```

Flash **all three** release files — bootloader at `0x1000`,
partition table at `0x8000`, app at `0x10000` — on a new or erased
board, or whenever `partitions.csv` changed since the last flash
(new sizes, offsets, or labels only take effect with the new
partition table):

```bash
esptool --chip esp32 --port /dev/ttyUSB0 write-flash \
  0x1000 bootloader.bin 0x8000 partition-table.bin \
  0x10000 esp32-typing-trainer-vX.Y.Z.bin
```

Flashing all three when only the app changed is harmless — the
bootloader and partition table are rewritten with identical
contents and saved settings still survive. The mistake to avoid is
the reverse: app-only after a partition change leaves the old
layout in place.

## Pair the K810

1. **Forget the K810 on your phone / PC first**, or it will not
   connect to the ESP32. Pick one Easy-Switch slot just for the
   trainer (say F1) and stick to it.
2. Power the CYD and wait for the "Put K810 in pairing mode"
   screen. Boot does WiFi and NTP first and only then starts the
   Bluetooth scan, so the keyboard comes second — put it in
   pairing mode too early and its pairing window can expire
   before the scan runs, leaving the screen stuck on "searching".
3. On the K810: press the Bluetooth connect button on the bottom,
   then press F1. Its light blinks fast — it is discoverable, and
   the trainer scans for "Logitech K810" and connects. If it sits
   on "searching", re-trigger pairing mode on the keyboard, or
   restart the board and repeat from step 2.
4. **If a PIN / passkey is needed:** the TFT shows the code. Type
   that code **on the K810 itself**, then press Enter on the K810.
   Legacy pairing uses the fixed PIN `1234`; Secure Simple Pairing
   shows a 6-digit passkey instead.
5. The top bar changes to `K810: connected` and the sentence appears.

## Project layout

- `CMakeLists.txt`, `sdkconfig.defaults`, `partitions.csv` — project,
  Bluetooth HID host config, 4 MB flash layout (app ~3 MB, LittleFS 1 MB)
- `main/main.cpp` — trainer (display, lessons, WPM, HID queue)
- `main/esp_hid_gap.c` / `.h` — Espressif's example GAP code, plus a
  hook that shows the pairing PIN / passkey on the TFT
- `main/wifi_tts.h` — WiFi-first daily sentence (NTP date + curated list; optional ZenQuotes; TTS code behind `USE_SPEAKER`)
- `main/idf_component.yml` — Arduino 3.3.13 as an IDF component
- `components/LovyanGFX` (1.2.0), `components/Talkie`,
  `components/ESP8266Audio`, `components/ArduinoJson` (7.x) — vendored
  Arduino libraries with CMake wrappers

## Known issues fixed on real hardware

These were all found by flashing on a real board, not by reading
datasheets. They are recorded here so the next person does not
re-discover them.

| Date | Symptom | Cause | Fix |
|---|---|---|---|
| 2026-11-29 | Boot loop before `setup()`: `i2c: CONFLICT! driver_ng is not allowed...` | Arduino links both I2C drivers; IDF 5.4 aborts on the conflict | `CONFIG_I2C_SKIP_LEGACY_CONFLICT_CHECK=y` in `sdkconfig.defaults` |
| 2026-11-30 | App runs, screen stays dark: `spi_bus_initialize: no support changing io default level` | LovyanGFX fills the SPI bus config with all-ones, setting IDF 5.4's new `data_io_default_level` to 0xFFFFFFFF, which IDF rejects | In `components/LovyanGFX/.../common.cpp`, after the `memset(&buscfg, ~0u, ...)`, add `buscfg.data_io_default_level = 0;` |
| 2026-12-01 | Boot loop at Bluetooth init: `esp_bt_controller_init failed: 259` | Arduino's `initArduino()` frees Classic Bluetooth memory at boot because no library has claimed it | `#include "esp32-hal-alloc-bt-classic-mem.h"` in `main/main.cpp` — its constructor tells Arduino Classic BT is in use |
| 2026-12-01 | WiFi TTS never runs; always falls back to Talkie: `partition "spiffs" could not be found` | `partitions.csv` labelled the LittleFS partition `littlefs`, but Arduino LittleFS looks up the label `spiffs` | Rename the partition label to `spiffs` in `partitions.csv` (offset/size unchanged) |
| 2026-12-21 | K810 will not pair; screen sits on "Put K810 in pairing mode" / "searching" | Keyboard was put in pairing mode before the board booted, and its pairing window expired during the WiFi-first boot, before the Bluetooth scan started | Power the board first, wait for the pairing screen, then put the K810 in pairing mode; restart the board if it is already stuck |

Build fixes also applied in `sdkconfig.defaults`: `CONFIG_MBEDTLS_PSK_MODES=y`
plus `CONFIG_MBEDTLS_KEY_EXCHANGE_PSK=y` (WiFiClientSecure's `ssl_init`
is compiled out without them), and `CONFIG_COMPILER_OPTIMIZATION_SIZE=y`
(the `-Og` build overflowed IRAM by ~5.7 KB). A removed Bluedroid
event (`ESP_BT_GAP_SNIFF_SUBRATING_EVT`) is guarded out in
`main/esp_hid_gap.c`.

## What is verified / not yet verified

Verified on hardware, 2026-12-19, using the v1.0.0 GitHub Actions
release build flashed from the release `.bin` files:

- Runtime WiFi setup (setup access point, web form, credentials
  saved to NVS) and the daily sentence fetch over WiFi.
- Logitech K810 pairing over Classic Bluetooth, typing with live
  WPM / accuracy, and the display.

Not yet verified:

- **Speaker / TTS sound** — intentionally removed from the current
  build (`USE_SPEAKER 0`), not tested. The DAC patches behind that
  flag are untested guesses: Talkie `DAC_PIN 25 → 26` and
  ESP8266Audio mono DAC `CH0 → CH1`, because the CYD amp is on
  GPIO26 while both libraries default to GPIO25.
- **Changing WiFi networks** — the "Press BOOT now to change WiFi"
  prompt after boot has not been tested on hardware yet.
- **Incremental typing redraw** — keystrokes now redraw only the
  changed character, cursor, and top bar instead of clearing the
  whole screen (which flickered). Compiled clean; cursor tracking
  across line breaks and backspace still need a hardware check.
- **Google TTS is unofficial** and can break or rate-limit at any
  time; it is only used if you re-enable the speaker.
- Sentences come from a curated plain-sentence list by default
  (`USE_CURATED_SENTENCES 1`). The optional ZenQuotes source
  (`USE_CURATED_SENTENCES 0`) is a quote source, not a
  typing-sentence source — expect the odd nonsensical sentence.

## Why ESP-IDF, not Arduino / PlatformIO?

The Arduino/PlatformIO version of this trainer cannot link: the
prebuilt Bluedroid in Arduino-ESP32 3.x was built without Classic
HID host, so `esp_bt_hid_host_*` is undefined no matter what flags
you set. This port builds Bluedroid from source with
`CONFIG_BT_HID_HOST_ENABLED=y`, which is the actual fix. Arduino is
kept as a component so the display, WiFi, and typing code survive
unchanged.

## Credits

- Espressif's `esp_hid_host` example (CC0) for the GAP / HID host code
- LovyanGFX, Talkie, ESP8266Audio, ArduinoJson

## License

GNU General Public License v3.0 — see [LICENSE](LICENSE).

This project vendors and links Talkie and ESP8266Audio, which are
GPLv3, so the project as a whole is distributed under GPL-3.0.
Vendored components under `components/` retain their own license
notices in their source files.
