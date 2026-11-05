# Trash App (wardrive-pager)

Firmware for the LilyGO T-LoRa-Pager (ESP32-S3): a wardriving logger (Wi-Fi, BLE, Meshtastic/MeshCore), MeshCore messaging, blue-team and red-team apps, and an LVGL UI. The repo is `wardrive-pager`; the app is called Trash App. The version is `APP_VERSION` in platformio.ini.

## The one rule

**This Pager (COM18) runs bmorcelli's Launcher. Never run `pio run -t upload`, and never write anything at 0x10000 over USB.** 0x10000 is Launcher's own app slot, and writing there has already overwritten Launcher once. A full flash at 0x0 wipes Launcher and the saved settings (they come back from `/loot/settings.bak` on the SD card).

To get a build onto the Pager:

1. Build with `pio-build` (the default env is `tlora_pager`).
2. Copy `.pio\build\tlora_pager\firmware.factory.bin` (the full image) to the SD card and install it from Launcher. Don't use `dist\wardrive-pager.bin`: the post-build script writes it app-only, with no partition table, and it gave a black screen.
3. You can write an OTA slot by hand for a quick test, but only after re-reading the partition table, because Launcher rewrites it. Leave the Pager booting a known-good slot. The layout and the otadata math are in the notes below.

## Watch and test

- Serial: `serialcap COM18 -t 15 --elf .pio\build\tlora_pager\firmware.elf`. Close `tools/screen_mirror.py` first, because it holds the same port.
- Host tests (pure logic, built with ASan/UBSan) run in WSL: `wsl bash -c "cd /mnt/c/Users/Rusty/wardrive-pager/tests && bash run.sh"`
- `sim/pager-sim.html` is a browser mock of the UI.

## Releases

Only when I ask. Releases go to the private GitHub repo that testers share. Each one carries a single asset, `TrashApp-vX.Y.Z.bin`, which is the factory image (its partition table at 0x8000 lists nvs, otadata and app0). That one file works both for the Launcher SD install and for a full USB flash at 0x0.

## Older notes

- `C:\Users\Rusty\.claude\projects\C--Users-Rusty\memory\launcher-pager-flash-layout.md`: partition layout, OTA slots and the otadata CRC.
- `C:\Users\Rusty\.claude\projects\C--Users-Rusty\memory\user-autonomy-and-releases.md`: push and release rules.
