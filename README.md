# wardrive-pager

Wi-Fi wardriving logger for the LILYGO T-LoRa-Pager (SX1262 build).
By default it listens for beacons only (passive, no probe requests); key A in Wardrive switches to
active scanning (see "Scan modes" below). Tags each network with the on-board GPS position and
writes WiGLE CSV v1.6 files to `/loot/wardrive/` on the SD card. Space pauses/resumes.

## What's new in 1.1.0

- **Surv Scan** (Blue Team) — a new passive watch for Axon body cameras / Tasers, Flock plate
  cameras, Cradlepoint routers and the BLE serial modules found inside some card skimmers, on BLE and
  2.4 GHz Wi-Fi at once. Each match is graded HIGH / MED / LOW and logged to `/loot/surv.csv`.
- **COPS+ROBBERS** (Blue Team) — a new passive detector for Flock ALPR cameras ("cops", Wi-Fi OUI and
  SSID plus BLE name) and Bluetooth card skimmers ("robbers", BLE module name and MAC prefix). Hits
  are scored HI (two signals) or LO (one) and logged to `/loot/cops/`.
- **Detection pop-up** — a new COPS+ROBBERS detection pops up over whatever screen is showing: a
  flashing light bar, a siren or cash-register chirp and a haptic buzz for HI hits, a small card and a
  blip for LO ones. Any key closes it; `M` in the app mutes the sound. Flock hits from the main menu's
  own auto-join Wi-Fi scan pop up too.
- **Bluetooth card-skimmer detection** in COPS+ROBBERS (BLE only: the ESP32-S3 cannot hear
  Bluetooth Classic modules such as the HC-05 / HC-06).
- Both detectors read one shared table of MAC prefixes and skimmer module names
  (`src/detect_signatures.cpp`); each keeps its own matching rules.
- The Help screen's title list now scrolls to follow the selection.
- `tools/make_tiles.py` renders a range of zoom levels in one run (see "Offline map tiles").
- The browser simulator (`sim/pager-sim.html`) has a COPS+ROBBERS screen with its pop-ups.
- Builds are reproducible (pinned platform and libraries, the project's own `lv_conf.h`), and CI
  keeps the built `firmware.factory.bin` as a downloadable artifact.

Surv Scan and COPS+ROBBERS have not yet been verified on real hardware.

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
    git clone https://github.com/TrashPanda-549/trash-app-pager.git
    cd trash-app-pager
    python -m platformio run -t upload --upload-port COM18

(This is for a Pager running the plain firmware layout. On a Pager that has Launcher installed, a USB
upload overwrites Launcher; see "Install through bmorcelli's Launcher" below.)

Replace `COM18` with the Pager's port (Device Manager → Ports (COM & LPT)), or leave the
`--upload-port` option off to auto-detect. The first build downloads the toolchain and libraries and
takes several minutes. If the upload can't connect, hold **BOOT**, tap **RESET**, release BOOT, and
retry. To build without flashing, use `python -m platformio run`.

**Reproducible build.** The ESP32 platform, LVGL and LilyGoLib are pinned to exact versions in
`platformio.ini` (not floating `^` ranges), so a clean checkout builds the same bytes on any machine
and on CI. The project also ships its own `include/lv_conf.h` — LVGL is pointed at it explicitly via
`tools/lv_conf_path.py` (which sets `LV_CONF_PATH`) instead of letting LVGL discover a config on the
include path. That matters because LilyGoLib bundles its own `lv_conf.h` with `LV_USE_SNAPSHOT` off,
which the screen-mirror feature needs on; owning the file keeps the flag set no matter what a
dependency reinstall writes. GitHub Actions builds this same configuration on every push (see
[`.github/workflows/ci.yml`](.github/workflows/ci.yml)). If you bump LVGL or LilyGoLib, re-diff
`include/lv_conf.h` against the library's own `lv_conf.h` and keep `LV_USE_SNAPSHOT 1`.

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
- **BLE Audit** — active BLE client (NimBLE) for auditing your own BLE gear: scan, connect to a device
  you pick, and walk its GATT — services and characteristics with their `R/W/N/I` (read/write/notify/
  indicate) properties — while reporting the link's security (**encrypted / authenticated / bonded**),
  so you can see whether your device uses weak pairing. Connect and discovery block for a few seconds.
  Unlike BLE Scan it connects; point it at your own devices.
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
  (unrecognized SAK)". For a **Type 2 tag** (NTAG / MIFARE Ultralight, SAK `00`), **press the wheel to
  dump** its pages with the standard READ command (no keys, no Crypto1) to `/loot/nfc/tag-NNNN.bin`.
  **MIFARE Classic dumps aren't supported** — the pinned RFAL fork has no Crypto1/MIFARE-Classic auth,
  so only keyless Type 2 reads work. It never writes to a tag. Built against the low-level RFAL driver
  (`rfalT2TPollerRead`) rather than LilyGoLib's higher-level NFC API.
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
### Blue team (defense + monitoring, receive only)

These watch the air for attacks on your own networks. None of them transmit.

- **Deauth Det** — promiscuous-mode detector for deauthentication (subtype 12) and disassociation
  (subtype 10) frames, the frames a deauth attack floods out to knock clients off Wi-Fi. Tallies them
  by sender (the frame's transmitter + the AP it names), hopping channels 1-13; scroll to a sender and
  press the wheel to lock onto its channel, press again to resume hopping. Shows a live frames/min rate
  and a **FLOOD** banner when it crosses 60/min. Detail gives sender, BSSID, channel, RSSI and 802.11
  reason code.
- **Probe Log** — captures probe-request frames (the frames devices send hunting for networks they
  know) and tallies them by client MAC + requested SSID, exposing nearby devices and their
  preferred-network lists. Directed probes show the named SSID; broadcast probes show `(bcast)`. New
  client+SSID pairs are appended to `/loot/probes.csv`.
- **New Dev Watch** — a change detector. **LEARN** builds a baseline of the access points around you;
  press the wheel to lock it and switch to **WATCH**, which flags any BSSID that wasn't in the
  baseline. Press again to fold the new ones in and keep learning; `R` resets. Wi-Fi scan based.
- **Beacon Anom** — the defensive counterpart to Beacon Flood: watches for a beacon flood's signature,
  an abnormal crowd of APs in one scan (over 40) or a burst of brand-new SSIDs (over 20 in one scan),
  and raises a **FLOOD** flag. Wi-Fi scan based, a heuristic rather than a definitive judgement.
- **BLE Tracker** — anti-stalking watch. Lists nearby BLE trackers (the same Find My / Tile / SmartTag
  heuristics as BLE Scan) and flags any that stay with you over time — seen for 5+ minutes across 10+
  sightings — as possibly following you. Walking around helps tell a follower from fixed background
  devices. A rough aid, not proof.
- **Surv Scan** — passive watch for surveillance gear and card skimmers, on BLE and 2.4 GHz Wi-Fi at
  once. Tags each match **AX** (Axon body cameras / Tasers, by MAC prefix `00:25:DF`), **FL** (Flock
  plate cameras: `Flock-` setup SSIDs, `Penguin-` / `FS Ext Battery` battery packs, Flock's own MAC
  prefix, and steady wildcard probes from chip prefixes field researchers have tied to the cameras),
  **CP** (Cradlepoint routers, common in police vehicles but also in buses, kiosks and shops) or
  **SK** (default names of BLE serial modules found inside some skimmers: HC-08, HMSoft, BT05, JDY-…).
  Each match carries a confidence — red HIGH, yellow MED, dim LOW; `L` hides the LOW ones, `C` clears
  the list, and pressing the wheel locks Wi-Fi onto the selected device's channel so its signal
  updates fast enough to walk toward. Matches are appended to `/loot/surv.csv` with time and
  position when there is a fix. Matching is in `src/survsig.h`; the MAC-prefix and module-name lists
  are shared with COPS+ROBBERS in `src/detect_signatures.cpp` (both host-tested).
  **Limits:** the ESP32-S3 has no Bluetooth Classic, so the classic HC-05 / HC-06 modules used in
  most gas-pump skimmers are invisible to it, as is anything on 5 GHz Wi-Fi; skimmers that store
  cards or sit over the slot emit nothing at all. A quiet list is not an all-clear, and a match is a
  reason to look, not proof. Flock signatures come from the
  [flock-you](https://github.com/colonelpanichacks/flock-you) project. Not yet verified on real
  hardware.
- **Pcap Sniff** — captures 802.11 management frames in promiscuous mode and writes them to
  `/loot/cap-NNNN.pcap` on the SD card (classic libpcap format, link type 105, 256-byte snap length)
  for Wireshark or hcxpcapngtool. Hops 1-13 or locks a channel (press). `DROPPED` counts frames lost
  when the write queue filled. Needs an SD card.
- **Station List** — passive map of which client device is associated to which AP, read from the
  To-DS/From-DS bits and address fields of data frames (`src/sta_parse.h`, host-tested). Hops 1–13 or
  locks a channel. Shows `client → AP` with a frame count; detail gives both full MACs, channel and age.
- **Karma Detect** — flags a karma / Wi-Fi Pineapple style evil AP: one that answers probe requests for
  many different SSIDs (a real AP answers to one). Tracks probe responses per BSSID and flags any
  responding for 4+ distinct SSIDs (`src/karma_parse.h`, host-tested). Receive only.
- **Audit Report** — scans Wi-Fi, classifies each AP (open / WEP / WPA / WPA2 / WPA3), and on a press
  writes a findings report to `/loot/report-NNNN.txt`: every AP with its security plus a `WEAK` note on
  open/WEP, and summary counts — a quick pentest deliverable. Receive only.
- **PMF Check** — the deauth-hardening test. Reads each AP's beacon RSN capabilities (`src/rsn_parse.h`,
  host-tested) and reports 802.11w / Protected Management Frames: **REQUIRED** = hardened against deauth,
  **CAPABLE** = optional (clients without it can still be kicked), **OFF** = vulnerable. Pair it with AP
  Stress: if PMF is Required, your clients shouldn't drop. Receive only.
- (**Rogue AP**, above, is also grouped here — it's an evil-twin detector.)
- **COPS+ROBBERS** — passive detector for Flock ALPR camera gear ("cops") and Bluetooth gas-pump card
  skimmers ("robbers"). Flock: back-to-back passive Wi-Fi scans matched on camera OUIs (+40) and Flock
  SSID patterns (+50), plus BLE advertised names (+40). Skimmers: BLE names of serial modules seen in
  skimmers (HC-05, HM-10, JDY-, ...; +40) and MAC prefixes `00:06:66` / `98:D3:31` (+50). A score of 70
  or more (two signals) is **HI**, one signal is **LO**; both are listed and logged. Each new device (and
  a later LO → HI upgrade) raises a pop-up over whatever screen is showing: HI gets a flashing light bar,
  a siren chirp (cops) or a cash-register chirp (robbers) and a haptic buzz; LO gets a small calm card and
  a blip. Any key closes the pop-up without reaching the screen underneath; `M` mutes the alert sound
  (saved; the buzz stays). The main menu's own known-network auto-join scan is also checked for Flock
  matches, so Wi-Fi hits can pop up from the menu; skimmer (BLE) detection only runs inside the app.
  Every hit goes to `/loot/cops/cops-<date>-<time>.csv`, with or without a GPS fix (blank lat/lon;
  without a GPS clock the file is `cops-noclock-NNNN.csv` and the timestamp is `uptime+<s>s`). Matching
  logic is in `src/detect_signatures.{h,cpp}` (host-tested), copied from the separate cops-and-robbers
  repo; its MAC-prefix and skimmer-name tables are the same ones Surv Scan reads, with a flag per
  entry saying which app uses it (Surv Scan grades matches differently, see above). Several skimmer modules (HC-05/06/03, RN42, RNBT) are Bluetooth Classic, which the ESP32-S3
  cannot hear; only the BLE ones (HM-10, CC41-A, JDY- BLE parts) can match by name.

### Red team (authorized active tests — these TRANSMIT)

Each of these transmits and is gated behind a CONFIRM step. **Only use them on a network and devices
you own or are explicitly authorized to test.**

- **AP Stress** — a deauth resilience test. Scan for and pick one AP, CONFIRM, and it sends broadcast
  deauth frames at that BSSID on its channel to see how its clients cope with and recover from a deauth
  attack. Press or `S` stops; Backspace steps back from run → confirm → picker.
- **Beacon Flood** — broadcasts a crowd of fake open access points across channels 1-11 (random
  SSIDs/BSSIDs, reshuffled as it runs) to stress scanners and client behaviour. CONFIRM to start, press
  or `S` to stop.
- **Evil Twin** — stands up an open SoftAP cloning an SSID you pick from a scan, with a captive portal,
  to test whether your own devices auto-associate with a familiar-looking network and whether a portal
  can reach them. The portal page is a plain authorized-test notice with **no sign-in and no data
  collection** (`src/portal.h`) — this is an association / reachability test, not a credential-phishing
  tool. Shows how many clients joined and how many loaded the portal. CONFIRM to start; press, `S` or
  Backspace to stop and tear the AP down. Press **`L`** in the picker instead to rotate through a list
  of your own SSIDs (`/loot/twin_ssids.txt`, one name per line) — a karma-style test of which of your
  networks a device will auto-join; the header shows `LIST k/N` as it cycles.
- **Deauth Cap** — the deauth + handshake-capture workflow (PMKID Cap, by contrast, is clientless).
  Pick an AP, CONFIRM, and it captures that BSSID's beacons and EAPOL frames to
  `/loot/handshakes/catch-NNNN.pcap` while sending periodic broadcast deauths so its clients reconnect
  and push their WPA 4-way handshake back onto the air. `EAPOL` counts captured key frames; 4 or more
  is likely a full handshake (shown in green). Nothing is cracked on-device — take the `.pcap` to a PC
  with hcxpcapngtool + hashcat. Press or `S` stops; Backspace steps run → confirm → picker.
- **PW Test** — an on-device weak-password quick-check. Pick an AP, CONFIRM, and it captures a
  handshake (deauthing so a client reconnects) and then tries a wordlist against it *on the Pager* to
  see if the passphrase is weak. The wordlist is `/loot/wordlist.txt` (one 8–63 character passphrase
  per line) if present, otherwise a small built-in list of common passwords. The WPA key math
  (PBKDF2-HMAC-SHA1 → PMK → PTK/KCK → EAPOL MIC) is in `src/wpa_crack.h`, host-tested against the
  SHA1/HMAC/PBKDF2 published vectors. **This is not a real cracker** — the ESP32 does only a few
  guesses per second, so it's for spotting an obviously weak/common passphrase, not brute-forcing;
  the thorough test is still hcxpcapngtool + hashcat on a PC. Supports WPA2 key-descriptor version 2
  (the usual CCMP case); WPA/TKIP (v1) and WPA3/802.11w (v3) handshakes aren't tested. Validate it
  against a passphrase you know is in the list before trusting a "not found" result. Own networks only.
- (**Pmkid Cap**, above, is also grouped here — it transmits to capture a handshake.)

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

The Pager boots to a main menu of categories — **Wi-Fi** (Wardrive, WD Core, WD Upload,
Wifi Chans, Net Recon), **BLE & Mesh** (BLE Scan, BLE Audit, Fox Hunt, MC Chat), **Radio & NFC**
(Subghz View, NFC Inspect), **Blue Team** (Deauth Det, Probe Log, New Dev Watch, Beacon Anom, BLE
Tracker, Surv Scan, Pcap Sniff, Station List, Karma Detect, Audit Report, PMF Check, Rogue AP, COPS+ROBBERS), **Red Team** (AP Stress, Deauth Cap, PW Test, Beacon Flood, Evil Twin,
Pmkid Cap — all transmit, each behind a confirm), **Settings**, and **Help**. Each app lives in exactly
one category — Rogue AP under Blue Team, Pmkid Cap under Red Team. A category with only one app in it (Settings, for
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
- `/loot/cops/cops-<date>-<time>.csv`: COPS+ROBBERS hits (Flock cameras and card skimmers), columns
  `timestamp,mac,name,rssi,radio,score,confidence,lat,lon,type,source`. Kept out of `/loot/wardrive/`
  so the uploader never sends it to WiGLE.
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
Map tiles live on the card as /tiles/<zoom>/<x>/<y>.raw. The map follows your GPS fix, so tiles for
any area work - the bundled set is just Denver. Make your own area below.
Map data (c) OpenStreetMap contributors, basemap tiles by Protomaps.

Check a file before uploading:

    python tools/validate_wigle.py wardrive-20261102-140309.csv

## Offline map tiles (make your own)

The Wardrive map is fully offline. It centres on your GPS fix and draws 256x256 tiles read from the
SD card at `/tiles/<zoom>/<x>/<y>.raw`, so tiles for **any** place on Earth work - the bundled set
just happens to be Denver. To map your own area, render a tile pack once and copy it to the card.

**1. Install the two libraries the tool needs** (one-time; needs Python 3.9+):

    python -m pip install pmtiles pillow

**2. Find the bounding box for your area** - `west,south,east,north` in decimal degrees. Draw a box at
[bboxfinder.com](http://bboxfinder.com) and copy the four numbers it prints (already in W,S,E,N order).

**3. Render the tiles** - zoom 12-15 (the range the map uses) in one command:

    python tools/make_tiles.py --bbox <W>,<S>,<E>,<N> --out tiles

For example, central London:

    python tools/make_tiles.py --bbox -0.25,51.44,0.02,51.56 --out tiles

The tool prints the tile count and size first. A metro area is roughly 150-250 MB and takes 10-20
minutes - it streams only the bytes it needs from a Protomaps daily build. Re-running skips tiles
already made, so you can stop and resume.

**4. Copy the `tiles` folder to the root of the SD card**, so the card has `/tiles/12/...` through
`/tiles/15/...`. Put the card back in the Pager, open Wardrive, and the map is yours.

Tips:
- `--preview-only` renders a 3x3 PNG sample to `sim/tiles_preview.png` and writes no tiles - a quick
  way to check the look before a full render.
- `--zoom 15` (or `14-15`) makes a smaller pack if you only want close-in detail; the map just shows
  blank if you zoom out past what you rendered.
- Area and render time both grow fast, so keep the box to the ground you'll actually drive.

Map data (c) OpenStreetMap contributors (ODbL). Basemap tiles by Protomaps.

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

The pure logic (record parser, WiGLE label map, hex coding, channel split, theme colour remap, Flock and
skimmer signatures) has host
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

- The modular app architecture — one source module per app, plus the dual-core background worker
  (continuous GPS draining and batched SD logging pinned to Core 0), the PSRAM allocator for large
  lists, the SX1262 radio arbiter, encrypted settings backups and WPA3-SAE support — was contributed by
  **[skonSolo (olosnoks)](https://github.com/olosnoks)** in [PR #1](https://github.com/TrashPanda-549/trash-app-pager/pull/1).
- WD Core follows the node protocol of [justcallmekoko's ESP32DualBandWardriver](https://github.com/justcallmekoko/ESP32DualBandWardriver) (MIT).
- Biscuit / WarHog node support, Core heartbeat, role and channel configuration, and the
  per-channel dwell timings powering the TABLE scan mode contributed by
  [skonSolo / olosnoks](https://github.com/olosnoks) ([WarHog](https://github.com/olosnoks/warhog)) and
  [Hamspiced](https://github.com/Hamspiced/piglet) ([Piglet](https://github.com/Hamspiced/piglet)).
- MeshCore library (MIT) under `lib/MeshCoreLib`; map data (c) OpenStreetMap contributors, basemap tiles by Protomaps.

## License

This project is licensed under the MIT License; see the [LICENSE](LICENSE) file for the full text.

Vendored components under `lib/` retain their own licenses: `lib/ed25519` is zlib-style
(see `lib/ed25519/license.txt`) and `lib/MeshCoreLib` is MIT (see `lib/MeshCoreLib/NOTICE.txt`).
