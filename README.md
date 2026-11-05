# wardrive-pager

Wi-Fi wardriving logger for the LILYGO T-LoRa-Pager (SX1262 build).
By default it listens for beacons only (passive, no probe requests); key A in Wardrive switches to
active scanning (see "Scan modes" below). Tags each network with the on-board GPS position and
writes WiGLE CSV v1.6 files to `/loot/wardrive/` on the SD card. Space pauses/resumes.

## Screenshots

Captured straight from the device's screen (480x222, shown at 2x).

<img src="docs/screenshots/01-main-menu.png" width="480" alt="Main menu"> <img src="docs/screenshots/08-settings.png" width="480" alt="Settings">

*Main menu (four categories) and Settings.*

<img src="docs/screenshots/06-subghz-waterfall.png" width="480" alt="Subghz waterfall"> <img src="docs/screenshots/03-wifi-channels.png" width="480" alt="Wifi Chans">

*Subghz View's scrolling waterfall (150-960 MHz wideband) and the 2.4 GHz channel analyzer.*

<img src="docs/screenshots/07-nfc-inspect.png" width="480" alt="NFC Inspect">

*NFC Inspect, waiting for a tag.*

<img src="docs/screenshots/11-wd-core.png" width="480" alt="WD Core"> <img src="docs/screenshots/12-wd-upload.png" width="480" alt="WD Upload">

*WD Core, collecting from nodes, and WD Upload (the Wi-Fi name and MAC address are masked in these images).*

<img src="docs/screenshots/13-wardrive.png" width="480" alt="Wardrive with the SCAN line"> <img src="docs/screenshots/10-help.png" width="480" alt="Help">

*Wardrive with the SCAN mode line, and the Help screen.*

## What you need

- A LILYGO T-LoRa-Pager (SX1262 build) and a USB-C data cable.
- An SD card, FAT32, 32 GB or smaller, inserted before power-on. The app creates its own
  `/loot/...` folders on it for logs, captures and settings files.
- Windows with Python 3.9+. Run every command below from **PowerShell** (the ESP-IDF tool installer
  fails under Git Bash).

## Install: build from source and flash over USB

    python -m pip install platformio
    git clone https://github.com/riverrat81/trash-app-pager.git
    cd trash-app-pager
    python -m platformio run -t upload --upload-port COM18

(This is for a Pager running the plain firmware layout. On a Pager that has Launcher installed, a USB
upload overwrites Launcher; see "Install through bmorcelli's Launcher" below.)

Replace `COM18` with the Pager's port (Device Manager → Ports (COM & LPT)), or leave the
`--upload-port` option off to auto-detect. The first build downloads the toolchain and libraries and
takes several minutes. If the upload can't connect, hold **BOOT**, tap **RESET**, release BOOT, and
retry. To build without flashing, use `python -m platformio run`.

## Install: flash a prebuilt firmware from your browser (no build tools)

You need a `firmware.factory.bin` (bootloader, partition table and app in one file) from whoever
shared this project (see this repo's Releases page). Then use
[ESPConnect](https://thelastoutpostworkshop.github.io/ESPConnect/), a browser-based flasher:

1. Open ESPConnect in **Chrome, Edge or Brave** on a computer (other browsers can't talk to USB
   serial devices). Close anything else using the Pager's serial port first (PlatformIO, a serial
   monitor, `tools/screen_mirror.py`).
2. Plug in the Pager and click **Connect**, then pick its serial port in the browser's popup.
3. Open the **Flash Firmware** tab, choose `firmware.factory.bin`, and set the flash offset to
   **0x0** (this file already includes the bootloader and partition table, so it goes at the very
   start of flash).
4. Optional but recommended if the Pager was running something else before (Launcher, another
   firmware): tick the option to **erase the entire chip** first, so no leftover partitions or
   settings interfere. Skip it if you want to keep saved settings.
5. Start the flash and wait for it to finish, then unplug and replug the Pager (or use ESPConnect's
   reset). It boots to the Trash App menu.

If it can't connect, hold **BOOT**, tap **RESET**, keep holding BOOT while you click Connect, and
release when ESPConnect shows the ROM banner. If transfers stall or time out, pick **115200** in the
baud-rate selector *before* connecting. Flashing may reset saved settings, including the MeshCore
node identity (a new one is generated on next boot).

## Install through bmorcelli's Launcher

**Don't flash to 0x10000 over USB on a Pager that has Launcher.** Launcher keeps its own app there; the
apps it installs live in other partitions. Writing this firmware's `firmware.bin` at 0x10000 overwrites
Launcher. Update by copying the new `firmware.factory.bin` to the SD card and installing it from
Launcher, or flash the full image at 0x0 (which replaces Launcher).


If the Pager already runs [Launcher](https://github.com/bmorcelli/Launcher), you can install from the
SD card instead of flashing over USB. Use the **full image** (`firmware.factory.bin`, the file attached
to this repo's release): copy it to the SD card, then in Launcher pick the SD install option and
choose it. Tested with Launcher 2.9.1 on a T-LoRa-Pager. Launcher reads the partition table inside the
full image and creates a 3 MB slot for the app, so the app's ~2.2 MB size is not a problem.

Don't use the app-only `dist/wardrive-pager.bin` that the build step writes: it has no partition
table, and an install from it showed a black screen earlier (I haven't re-tested that file, so treat
it as unreliable). Flashing over USB replaces Launcher.

## Apps

- **Wardrive** — Wi-Fi + BLE + Meshtastic/MeshCore logger with a live Denver map. See "Logs and upload" below.
- **WD Core** — the collecting end of a group of ESP32-C5 wardriving nodes. Receives each node's Wi-Fi
  and BLE sightings over ESP-NOW (channel 6, unencrypted, up to 20 nodes), adds this Pager's GPS
  position and writes one merged WiGLE CSV, `/loot/wardrive/core-<date>-<time>.csv`. It speaks the
  node protocol of [justcallmekoko's ESP32DualBandWardriver](https://github.com/justcallmekoko/ESP32DualBandWardriver)
  (MIT): flash a C5 with that firmware in **Node** mode, with encryption **off**, and leave its Core
  MAC empty or set it to the MAC shown on this screen. Other node firmwares (for example Biscuit
  Node) use a different protocol and won't connect. The Core hands each node a slice of the channel
  list, so more nodes means each covers fewer channels; the Pager itself doesn't scan, and it only
  writes a record once it has a good GPS fix; records that arrive without one are held (up to 150, shown as HELD) and written when the fix returns, at the position of the fix, instead of being dropped. Positions are the
  Pager's, not the node's. The node's security labels are translated to WiGLE's (`[WPA2-PSK-CCMP][ESS]`).
  Radio is locked to channel 6 while it runs; don't use other Wi-Fi apps at the same time.
  Wardrive stays the "solo" mode: open one or the other.
- **WD Upload** — sends finished CSVs from `/loot/wardrive` to WiGLE and WDGWars over HTTPS, each file
  once per service (tracked in `/loot/wardrive/uploaded.txt`). It joins the network in
  `/loot/network.csv`, gets a clock from NTP (GPS time as fallback, TLS needs a valid date) and
  verifies the server certificates. Press U (or the wheel) to start. Keys: create any of these
  one-line text files in `/loot/` on the SD card; they're imported into the Pager's flash when you
  open the app and then deleted from the card: `wigle_api_name.txt` and `wigle_api_token.txt` (the
  API name and token from your WiGLE account page) and `wdg_key.txt` (your WDGWars API key). Keys
  are stored unencrypted in flash, so don't use a key you can't afford to rotate. Files sent are
  `wardrive-`, `ble-` and `core-` CSVs; mesh CSVs are a different format and are skipped.
  All pending files for a service go up as one merged CSV (falling back to one file at a time if that
  is refused), and a WDGWars "already uploaded" reply counts as done. You can also type the keys in
  Settings, UPLOAD KEYS; they are shown while you type and never again. While Wardrive is running and
  hears the Wi-Fi saved in `/loot/network.csv`, its header offers `U` to jump here and upload.
- **BLE Scan** — passive BLE scanner with a full-screen tracker alert (same heuristic and CSV as Wardrive's BLE logging, run on its own without Wi-Fi/mesh).
- **Fox Hunt** — pick a Wi-Fi, BLE or mesh device from what's nearby (wheel to select, scrolls past 5;
  press to lock on), then track it on a radar screen: a sweep spins continuously as a "still searching"
  animation, and a blip's *distance* from center (not its angle) tracks signal strength, plus a dBm
  readout, WARMER/COLDER trend, and a 24-sample history sparkline. The board has no antenna array, so
  there's no real bearing — the blip always sits straight up; only how far out it is means anything.
  Visual only for now, no beeper — the Pager has an I2S audio codec, but the pinned LilyGoLib version
  (0.2.1) doesn't expose the higher-level tone API the newer library ships. Backspace (or press/G)
  unlocks back to the pick list; Backspace again returns to the menu. Nothing is logged to SD.
  A BLE device with no advertised name shows its maker instead of a bare MAC when recognized (a
  small built-in list of common consumer brands - Apple, Samsung, Google, Tile, Garmin, etc.), or
  its raw Bluetooth SIG company ID in hex when the maker isn't in that list; a device with no
  manufacturer data at all still falls back to its MAC. The resolved name also shows once you've
  locked on, in the "TRACKING" header, not just in the pick list.
- **MC Chat** — a real MeshCore node, not just a listener: generates and persists a proper Ed25519
  identity on first boot, advertises itself, and joins a shared channel (public by default) other
  MeshCore nodes already use, so you can send and receive plain-text chat with people actually
  nearby. Built on the official MeshCore library (vendored under `lib/MeshCoreLib`, MIT licensed).
  Type on the keyboard, Enter sends, Backspace deletes (or exits once the message box is empty).
  A checkmark next to the title turns green when the radio has heard any packet (not just chat -
  any MeshCore traffic at all) in the last 5 seconds, gray otherwise - a quick "is anyone in range"
  signal. Uses its own separate radio driver object on the same SX1262 - only one radio feature can
  be active at a time, same as every other app here, and this one releases the radio back to
  standby on exit. **Transmits.** One channel only.
  Node name and the channel (name + base64 key together - changing the key is what actually
  switches which channel you join; the name alone is just a label) are both set from Settings.
  MC Chat has four tabs, switched with the wheel at the top level (press or just start typing to go
  in; Backspace steps back one level and only leaves the app from the tab bar):
  **CHAT** is the public channel. **NODES** lists every node heard advertising, newest first, with its
  type (CHT chat, RPT repeater, ROM room, SNS sensor), hops, signal, how long ago, and position if it
  shares one. **DMS** lists your conversations; press a chat node in NODES (or a conversation here) to
  open a direct message. Sent messages show `..` (sending), `OK` (the other node acknowledged) or
  `FAIL` (three tries, the last as a flood, got no acknowledgement). Only chat nodes can be messaged;
  one message is in flight at a time with a short queue behind it. **ME** shows this node and sends an
  advert when you press. It also shows `HEARD adv / dm / chan`: how many adverts, direct messages and
  channel messages the radio has picked up, which helps when something isn't showing up.
  **To receive DMs from a node, the Pager must have heard that node advertise first** (an advert carries
  the key the messages are encrypted to), so ask the other device to send an advert while you are close
  and wait for it to appear in NODES. The other device likewise needs your advert before it can message
  you.
  Adverts go out when the app opens, every 30 minutes while it is open, and on demand. They carry the
  node name only, never a position. The Pager does **not** relay other nodes' packets (it is a handheld
  client, not a repeater). Known nodes are saved to `/loot/mesh_contacts.bin` and reloaded next time.
  Direct-message history (the last 14 messages per conversation, with unread counts) is saved to
  `/loot/mesh_dms.bin` when you leave MC Chat and about once a minute while it is open; a message that was
  still sending when the Pager stopped is shown as failed.
  In NODES, `F` marks the selected node as a favorite (`*` in the list; favorites sort first and the mark
  is saved with the contact) and `T` cycles the filter: ALL, FAVORITES, CHAT NODES, REPEATERS.
  The node clock is set from GPS (or NTP) and never starts below the last time it used, because other
  nodes drop an advert that isn't newer than the last they saw from you. The Pager only hears MeshCore
  while MC Chat is open, so a DM sent to it while another app is running is missed. The main menu says
  so: it shows `N UNREAD DMS - OPEN MC CHAT` in red when there are unread messages, and once MC Chat has
  been closed for ten minutes or more (with nodes known) it warns that MeshCore is off and DMs sent
  meanwhile are missed. Settings, MESH MENU NOTE turns that line off (both messages) or back on.
- **Rogue AP** — scans continuously and flags two things: an SSID seen with mismatched security
  (e.g. one BSSID open, another WPA2, under the same name — WPA/WPA2/WPA3 differences alone don't
  count, that's normal for one AP's bands), and, if you put an optional `/loot/trusted_aps.csv`
  on the SD card (one `SSID,BSSID` per line, no header), any of those SSIDs showing up on a BSSID
  not in that list. With no trusted list, only the mismatch heuristic runs. Passive, nothing logged.
- **Subghz View** — steps the SX1262 across 902-928 MHz (US ISM; press B to cycle to 433-435 MHz,
  then to a 150-960 MHz wideband sweep) in 34 steps, reading instantaneous channel energy at each
  one (no demodulation, nothing transmitted) and draws a scrolling waterfall: one column per bin,
  newest sweep on the top row, 20 rows of history, color from dark (quiet) through cyan/green/yellow
  to magenta (loud) - a signal that stays on shows up as a vertical streak. (Built as a grid of
  plain rectangles; raw-pixel image/canvas widgets never drew on this build.) This is energy
  detection, not a spectrum analyzer or a decoder — a bright cell means something's loud on that
  frequency at that moment, not what it is. The wideband sweep spreads the same
  34 bins across ~810 MHz instead of ~26 MHz, so resolution is much coarser (~24 MHz/bin), and the
  board's antenna is matched for the two sub-GHz ISM bands, not this whole range — levels well
  outside 902-928/433-435 read quieter than reality. Treat it as a rough "where's the activity"
  overview, then switch to a narrow band to look closer. Nothing logged.
- **Wifi Chans** — live per-channel view of 2.4 GHz channels 1-14: AP count (bar height/color),
  strongest signal, and a security mix (open/WEP/WPA2/WPA3), rebuilt fresh every scan pass. Wheel
  selects a channel for its own detail line. "Fewest APs" is a crowding count, not interference-aware
  channel planning (adjacent channels overlap even when empty by this metric).
- **NFC Inspect** — reads an ISO14443-A tag's UID and guesses its type from the SAK byte (MIFARE
  Classic 1K/4K, Mini, Ultralight/NTAG, Type 4/DESFire-class); unrecognized SAKs show as "NFC-A
  (unrecognized SAK)". Read-only - no writes, no sector reads, no key attempts. Built directly
  against the low-level RFAL driver rather than LilyGoLib's higher-level NFC API, which needs a
  newer library version than this project is pinned to.
- **Net Recon** — joins a network and sends traffic (two apps do, this and Pmkid Cap below; every
  other app only listens). Credentials come from `/loot/network.csv` on the SD card
  (`SSID,PASSWORD`, one line, no header) - nothing is typed on the device or stored in the
  firmware. G joins and starts an ICMP sweep of the joined network's /24 (bounded to that size
  regardless of the actual subnet mask); wheel browses hosts found alive; press port-scans the
  selected host against 16 common ports (21-8080) with a banner grab on whatever responds. S
  disconnects. **Only point this at a network you own or are explicitly authorized to test.**
- **Pmkid Cap** — pick a nearby AP (wheel + press), and it injects a single Open-System
  Authentication + Association Request (a standard WPA2-PSK/CCMP RSN IE, covering the common case -
  not TKIP-only or WPA3-SAE) to prompt the AP into starting its 4-way handshake, re-sending up to 6
  times a few seconds apart. Every beacon and EAPOL frame seen from that BSSID is written to
  `/loot/handshakes/pmkid-<date>-<time>.pcap`. Nothing is parsed, decrypted or cracked on the device -
  take the pcap to a PC and run `hcxpcapngtool` (from hcxtools) to convert it to hashcat's `.22000`
  format, then hashcat with a wordlist, the normal offline-audit workflow. **Only point this at an
  AP you own or are explicitly authorized to test.**
- **Settings** — its own menu category, 4 rows: **Brightness** (1-16, saved across reboots), **Screen
  Timeout** (OFF/15S/30S/60S/2M/5M, saved across reboots - dims the backlight on idle, and swallows
  the next input as a "wake" tap rather than also acting on it), **Wi-Fi**, and **MeshCore**. Wheel
  selects a row; press enters "adjust" on Brightness/Timeout (wheel changes the value, press
  confirms). Press Wi-Fi while disconnected to scan for nearby APs; wheel browses the results, press
  picks one — an open network connects immediately, a secured one drops into a password field (typed
  on the device's own keyboard, pre-filled if it matches a network you've connected to before).
  Backspace cancels out of the scan/list/password steps one at a time. A successful connection is
  saved to `/loot/network.csv` (the same file Net Recon reads), so it reconnects instantly next time
  without rescanning — pressing Wi-Fi while already connected just disconnects. Unlike Net Recon,
  this connection is *not* dropped when you leave the screen, so it stays available in the
  background. Press MeshCore for a 3-item list — **Node Name**, **Channel Name** and **Channel Key**
  (base64) — press any to edit it on the same keyboard-typed field; changing the key is what
  actually switches which MeshCore channel MC Chat joins (the name is just a cosmetic label, and
  must decode to exactly a 16 or 32-byte key or the edit is rejected). All three persist across
  reboots and take effect immediately.

## Menu and adding functions

The Pager boots to a main menu of 4 categories — **Wi-Fi** (Wardrive, Rogue AP, Wifi Chans, Net
Recon, Pmkid Cap), **BLE & Mesh** (BLE Scan, Fox Hunt, MC Chat), **Radio & NFC** (Subghz View, NFC Inspect),
**Settings** (brightness, screen timeout, Wi-Fi). A category with only one app in it (Settings, for
now) opens straight to that app instead of showing a pointless one-item list first. Unused rows in
a list are just blank now — no "EMPTY SLOT" placeholder.
Turn the wheel to select, press the wheel (or Enter, or the number key) to open a category, then
again to open an app inside it. Backspace steps back one page at a time: out of an app, out of a
category's app list, back to the top — never more than one level per press. Leaving Wardrive stops
it and closes its files.

To add a function: write four functions (`enter`, `leave`, `loop`, `back`, see `src/app.h`), add a
row to the `APPS` table near the bottom of `src/main.cpp` (and to the `AppIdx` enum just above it,
in the same order), then add that `AppIdx` to whichever `CAT_*` array in the `CATEGORIES` table fits
it best — or start a new category by adding another entry there. `back()` lets an app with sub-pages
step back one at a time on Backspace (return `true` while there's still a page to unwind, `false`
once you're at the app's own top page, which hands control back to the menu); an app with only one
page can just return `false` always. `src/theme.h` has the colors and helpers (`themeNewScreen`,
`themeAddBgLeft`, `themeBar`, `themeDivider`, `themeRowList`) so new screens match.

## Logs and upload

Files on the SD card:

- `/loot/wardrive/wardrive-<date>-<time>.csv`: Wi-Fi networks in WiGLE CSV 1.6 (pre-header line plus
  14 columns). Upload it to wigle.net, or to wdgwars.pl (`POST /api/upload-csv`, header `X-API-Key`,
  limit 40 MB).
- `/loot/wardrive/ble-<date>-<time>.csv`: BLE advertisements, same WiGLE CSV 1.6 layout (`Type=BLE`,
  `MfgrId` holds the Bluetooth SIG company ID in hex). Written by both the Wardrive app and the
  standalone BLE Scan app.
- `/loot/wardrive/mesh-<date>-<time>.csv`: Meshtastic and MeshCore packets. Custom layout, not WiGLE.
- `/loot/handshakes/pmkid-<date>-<time>.pcap`: beacon/EAPOL captures from Pmkid Cap. See its entry
  under Apps above.
- `/loot/network.csv`, `/loot/trusted_aps.csv`: config files you create yourself (Net Recon's
  credentials, Rogue AP's trusted-AP list) — these sit at the top of `/loot/`, not in a subfolder,
  since they're input you write, not captured data.

BLE devices from makers known for trackers (Apple Find My, Tile, Samsung SmartTag) are flagged by a
manufacturer-ID heuristic, not a confirmed match — expect false positives and false negatives. Wardrive
shows a `TRACKER` badge on the map panel for 15s after any flagged device is seen; the BLE Scan app
(its own menu entry) gives a full-screen alert and a running count of flagged devices.

Scan modes (key A cycles them, the SCAN line on screen shows the current one):
- `PASS300` — passive, 300 ms per channel. The default: it never transmits.
- `ACT100` — active, 100 ms per channel. **Transmits probe requests**; this is the style of scan the
  WarHog project uses, and it also draws out some hidden SSIDs.
- `TABLE` — active with a per-channel dwell, one channel per scan: 70 ms on channels 1/6/11, 50 ms on
  the other 2.4 GHz channels, 120 ms passive on 12-13. The timings come from WarHog's node scheduler.

Each mode keeps its own count, so you can compare them. The SCAN line reads like `SCAN ACT100 142 52/M 2.1s`:
the unique networks that mode has heard, networks per minute of scanning, then average sweep time.
Pressing A shows the mode you just left.
For a fair test, drive or walk the same route once per mode. A new session (E) resets the counts.
The mode you pick is remembered across reboots. Nothing here has been measured yet, so the default stays passive until real numbers say otherwise.

Keys: G starts and S stops the wardrive (Space toggles). Stopping halts Wi-Fi scanning and mesh
listening and closes the CSVs, so the card is safe to pull. M cycles mesh mode (ALL / MT / MC / OFF).
E closes the open files and starts a new session (counters reset, the next fix opens new timestamped
files). Files also roll over at 50,000 rows. The Pager boots stopped; press G to begin (START_ON_BOOT in main.cpp controls this).

Scroll wheel: turn to zoom the map (clockwise = in, zoom 12 to 15), press to return to zoom 15.
Map tiles live on the card as /tiles/<zoom>/<x>/<y>.raw, made by `python tools/make_tiles.py --zoom N`.
Map data (c) OpenStreetMap contributors, basemap tiles by Protomaps.

Check a file before uploading:

    python tools/validate_wigle.py wardrive-20261102-140309.csv

## Themes and help

Settings, THEME opens a list of five palettes to choose from: SYNTHWAVE (the default), MATRIX, AMBER, ICE and CONTRAST (white
and yellow on black, for sunlight). The Pager restarts to apply the choice, which is saved (and backed up
with the other settings). Screens are written with the default palette's colours; a theme remaps them as
text is set, so every screen follows it. The left-column artwork becomes a faint tinted watermark on the
other themes. HELP (its own entry on the main menu) has one page per app listing its keys. The main menu shows GPS
fix and satellite count, SD status and battery percentage (red at 15% or less, `+` while charging);
Wardrive and Core show LOW BATTERY in the header too.

Settings, POWER (the last row) opens SHUT DOWN, SLEEP and RESTART. Each needs a second press within five
seconds to confirm. SHUT DOWN opens the battery path (the power button, or plugging in USB-C, starts the
Pager again); with USB-C already plugged in the Pager can't switch itself off and says so. SLEEP turns the
screen and radios off and the BOOT button wakes it. Settings and the SD card backup are saved first.

## Tests

The pure logic (record parser, WiGLE label map, hex coding, channel split, theme colour remap) has host
tests that run on a PC. On Windows use WSL:

    wsl bash -c "cd /mnt/c/path/to/wardrive-pager/tests && bash run.sh"

They compile with address and undefined-behaviour sanitizers. Firmware logic that needs the radio or SD
card is not covered.

## Known Wi-Fi networks

`/loot/network.csv` can hold up to five lines of `SSID,PASSWORD`. Connecting from Settings saves the
network as the first line and keeps the others. While you're on the main menu and not connected, the
Pager scans every minute or so and joins the strongest known network in range by itself, so WD Upload and
the menu's Wi-Fi icon are ready without a visit to Settings. It never does this while an app is open
(apps own the radio), and choosing Disconnect in Settings turns it off until you connect again or reboot.

## Settings backup

The Pager copies its saved settings (display, MeshCore name/identity/channel, upload keys, scan mode) to
`/loot/settings.bak` on the SD card whenever they change. If the Pager's memory is ever empty (after a
full USB flash, for example) and the card has that file, it loads them back at boot, so a reflash no
longer loses your keys. The file holds the API keys and the MeshCore private key in the clear
(hex-encoded, not encrypted), so keep the card private. Delete the file to turn the restore off.

The firmware version shows on the main menu next to the title and in the `appRelease` field of the
WiGLE CSV headers. Wardrive and Core show a red NO SD CARD banner when there is no card to save to.
In the WD Core node list a trailing letter marks the node type: W WarHog, P Piglet, B other Biscuit-style,
blank for a C5 Wardriver node.

## Credits

- WD Core follows the node protocol of [justcallmekoko's ESP32DualBandWardriver](https://github.com/justcallmekoko/ESP32DualBandWardriver) (MIT).
- Biscuit-node support (role and channel-config messages, Core heartbeat) was worked out from the public
  [Piglet](https://github.com/Hamspiced/piglet) and [WarHog](https://github.com/olosnoks/warhog) source and docs.
  Both are CC BY-NC-SA 4.0, so no code was copied from them; only the protocol behaviour and the
  per-channel scan timings used by the `TABLE` scan mode were taken as ideas.
- MeshCore library (MIT) under `lib/MeshCoreLib`; map data (c) OpenStreetMap contributors, basemap tiles by Protomaps.
