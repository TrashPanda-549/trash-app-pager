# Trash App (wardrive-pager)

Firmware for the LilyGO T-LoRa-Pager (ESP32-S3): a wardriving logger (Wi-Fi, BLE, Meshtastic/MeshCore), MeshCore messaging, blue-team and red-team apps, and an LVGL UI. The repo is `wardrive-pager`; the app is called Trash App. The version is `APP_VERSION` in `platformio.ini`.

## The one rule

**This Pager runs bmorcelli's [Launcher](https://github.com/bmorcelli/Launcher). Never run `pio run -t upload`, and never write anything at `0x10000` over USB.** `0x10000` is Launcher's own app slot, and writing there overwrites Launcher. A full flash at `0x0` wipes Launcher and the saved settings (they are restored from `/loot/settings.bak` on the SD card).

If your board does not run Launcher you can flash however you like, but these notes assume a Launcher device, because that is what the hardware ships with.

## Building

Build only (no upload):

```
pio run -e tlora_pager
```

`tlora_pager` is the default environment. The build produces `.pio/build/tlora_pager/firmware.factory.bin` (the full image, with partition table) and, via the post-build script, an app-only binary under `dist/`.

## Getting a build onto the Pager

1. Build with `pio run -e tlora_pager`.
2. Copy `.pio/build/tlora_pager/firmware.factory.bin` (the full image) to the SD card and install it from Launcher. Do not use the app-only `dist/` binary for the SD install: it has no partition table and boots to a black screen.
3. You can write an OTA slot by hand for a quick test, but only after re-reading the partition table, because Launcher rewrites it. Leave the Pager booting a known-good slot.

The factory image carries its partition table at `0x8000` (nvs, otadata, app0), so the same file works both for the Launcher SD install and for a full USB flash at `0x0`.

## Watch and test

- Serial: capture the Pager's serial port read-only to watch logs; decode panic backtraces against `.pio/build/tlora_pager/firmware.elf`. Close `tools/screen_mirror.py` first, since it holds the same port.
- Host tests (pure logic, built with ASan/UBSan) live in `tests/`. Run them from a POSIX shell (Linux, macOS, or WSL on Windows):

  ```
  cd tests && bash run.sh
  ```

- `sim/pager-sim.html` is a browser mock of the UI.

## Contributing

- Commit focused, working changes with clear messages.
- Keep firmware changes buildable (`pio run -e tlora_pager`) and host logic covered by the tests in `tests/` where practical.
- Flag anything that has not been verified on real hardware.
