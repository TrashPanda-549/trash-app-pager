# Prompt for Claude: Fix Technical Debt & Architecture Weaknesses in trash-app-pager

> **Target Project:** `trash-app-pager-main` (LilyGO T-LoRa-Pager / ESP32-S3 + SX1262 LoRa firmware)  
> **Framework:** Arduino / ESP-IDF on PlatformIO (`platform = espressif32`, `board = lilygo-t-lora-pager`)  
> **Key Libraries Available:** `lvgl 9.4.0`, `RadioLib 7.4.0`, `LilyGoLib 0.2.0`, `rweather/Crypto 0.4.0`, `NimBLE-Arduino`

---

## Objective

Refactor the four core weaknesses and technical debt items identified in the codebase:
1. **Modularize monolithic `main.cpp` (~4,975 lines)** into dedicated app modules conforming to `struct App`.
2. **Implement Radio State Arbitration** for the SX1262 LoRa module shared across Sub-GHz view, Wardrive mesh sniffing, and MeshCore chat.
3. **Eliminate plain-text key storage and backups** in `/loot/settings.bak` by applying authenticated encryption (AES-256-GCM) with device-derived keys.
4. **Upgrade rigid PMKID injection in `src/pmkid.cpp`** to dynamically parse and echo Beacon / Probe Response RSN/WPA Information Elements (enabling WPA2/WPA3 Transition Mode and legacy cipher support).

---

## Detailed Task Specifications

### Task 1: Modularize Monolithic `main.cpp`

#### Problem
`src/main.cpp` currently exceeds 4,900 lines. While modules like `wdcore`, `wdupload`, `pmkid`, and `meshsniff` exist as standalone files, UI handling, state variables, and execution loops for all device applications are stuffed directly into `main.cpp`:
- Wardrive (`wardriveEnter`, `wardriveLoop`, `wardriveLeave`, map canvas)
- BLE Scanner (`bleEnter`, `bleLoop`, `bleLeave`)
- Fox Hunt (`foxEnter`, `foxLoop`, `foxLeave`)
- Rogue AP / Evil-Twin Detector (`rogueEnter`, etc.)
- Sub-GHz Spectrum View (`subghzEnter`, `subghzLoop`, `subghzLeave`)
- Wi-Fi Channel Analyzer (`chanEnter`, `chanLoop`, `chanLeave`)
- NFC Tag Inspector (`nfcEnter`, etc.)
- Network Recon (`netEnter`, etc.)
- PMKID Capture UI (`pmkEnter`, etc.)
- MeshCore Chat UI (`mcEnter`, `mcLoop`, `mcLeave`)
- Settings & Help (`settingsEnter`, `helpEnter`)

#### Refactoring Plan
1. **Create `src/app_context.h`:**
   Expose shared device facilities needed across applications to prevent circular dependencies:
   - Shared LVGL display pointers (`lv_obj_t *` references or accessors)
   - Status indicators, battery, GPS fix status (`lat`, `lon`, `fix`)
   - SD card status (`sdOk`)
   - Notification toasts (`void toast(const char *fmt, ...)`)
   - Keyboard/wheel input dispatch helpers

2. **Extract Each App into `src/apps/`:**
   Create modular files conforming to `struct App` (defined in `src/app.h`):
   - `src/apps/app_wardrive.cpp` & `.h`
   - `src/apps/app_ble_scan.cpp` & `.h`
   - `src/apps/app_fox_hunt.cpp` & `.h`
   - `src/apps/app_rogue_ap.cpp` & `.h`
   - `src/apps/app_subghz.cpp` & `.h`
   - `src/apps/app_wifi_chans.cpp` & `.h`
   - `src/apps/app_nfc.cpp` & `.h`
   - `src/apps/app_net_recon.cpp` & `.h`
   - `src/apps/app_pmkid.cpp` & `.h`
   - `src/apps/app_mc_chat.cpp` & `.h`
   - `src/apps/app_settings.cpp` & `.h`
   - `src/apps/app_help.cpp` & `.h`

3. **Simplify `main.cpp`:**
   `main.cpp` should only contain:
   - Hardware initialization (`setup()`)
   - Device power management and sleep transitions
   - The top-level menu rendering and category switcher
   - The centralized `APPS[]` dispatch table registering the exported `App` definitions
   - Main `loop()` event pumping

---

### Task 2: Implement SX1262 Radio State Arbitration

#### Problem
The physical Semtech SX1262 LoRa transceiver is shared between:
- **Sub-GHz Spectrum View** (`subghzInitRadio()`, hopping frequencies and reading instantaneous RSSI)
- **Wardrive Mesh Sniffing** (`meshsniff.cpp`, listening for Meshtastic/MeshCore packets)
- **MeshCore Chat** (`meshcore_node.cpp`, bi-directional mesh transceiver using a standalone `RadioLib` instance)

Currently, transitions rely strictly on cooperative `enter()` and `leave()` calls. If an application hangs, encounters a soft panic, or exits abruptly, the transceiver can be left stuck in an active state, causing the next app to hang or experience SPI bus errors.

#### Refactoring Plan
1. **Create `src/radio_arbiter.h` & `src/radio_arbiter.cpp`:**
   Implement a centralized manager managing access to the SX1262:
   ```cpp
   enum RadioOwner {
       RADIO_OWNER_NONE,
       RADIO_OWNER_MESHSNIFF,
       RADIO_OWNER_SUBGHZ,
       RADIO_OWNER_MESHCORE
   };

   class RadioArbiter {
   public:
       static RadioArbiter &instance();
       bool acquire(RadioOwner owner, uint32_t timeoutMs = 1000);
       void release(RadioOwner owner);
       RadioOwner currentOwner() const;
       void forceResetHardware(); // Hardware pin reset & standby
   };
   ```
2. **Enforce Hard Reset / Standby on App Switching:**
   In `main.cpp` (or the app dispatch loop), when switching apps or returning to the main menu:
   - Call `RadioArbiter::instance().release(...)`.
   - If switching to another radio consumer, invoke `forceResetHardware()` to ensure the SX1262 is put into a known clean `STANDBY` state with all interrupts cleared.
3. **Unify RadioLib Instances:**
   Ensure `MeshCoreLib` and `LilyGoLib` do not hold conflicting uncoordinated pointers to the SX1262 SPI bus. Re-initialize radio parameters deterministically upon each acquisition.

---

### Task 3: Secure Key Storage & Encrypted Backup

#### Problem
In `src/settings_backup.cpp`:
- All entries under NVS namespaces `settings`, `meshcore`, `wdup`, and `wd` are exported into `/loot/settings.bak` on the SD card.
- WiGLE API credentials, WDGWars tokens, and MeshCore Ed25519 private keys are stored in plaintext hex format.
- Anyone ejecting the SD card gets full access to private signing keys and API tokens.

#### Refactoring Plan
1. **Use `rweather/Crypto` (already available in `platformio.ini`):**
   Utilize `AESSOC` or `AES256` + `GCM<AES256>` from `<Crypto.h>`.
2. **Hardware-Derived Key Generation:**
   Derive a 256-bit encryption key using HMAC/SHA-256 over:
   - The device unique MAC address (`esp_efuse_mac_get_default()`)
   - An application salt constant
   - (Optional) A user-defined PIN if configured in Settings
3. **Encrypted File Format for `/loot/settings.bak`:**
   - File Header: Magic bytes `TRSH_ENC\x01`
   - 12-byte random IV/Nonce (generated via `esp_fill_random`)
   - 16-byte Poly1305/GCM Authentication Tag
   - Ciphertext of the serialized settings payload
4. **Graceful Migration / Fallback:**
   - On restore: Check magic header. If magic is absent and the file starts with the legacy `# trash-app settings backup`, parse legacy format, restore, and immediately overwrite with the encrypted backup.
5. **Key Redaction / Separation:**
   - Do not dump Ed25519 private keys to unauthenticated exports. Exclude private keys unless a dedicated "Export Identity" command with user confirmation is used.

---

### Task 4: Upgrade PMKID Injection (Dynamic RSN/WPA Parsing)

#### Problem
In `src/pmkid.cpp`:
- `RSN_IE[]` (Tag 48) is hardcoded to standard WPA2-Personal (CCMP pairwise, PSK AKM).
- In `pmkSendAssoc()`, this exact byte array is injected into the 802.11 Association Request frame.
- **Failures:**
  - WPA3-SAE / WPA2 Transition Mode APs reject association if AKM or cipher requirements are violated.
  - Older WPA1/TKIP APs reject CCMP RSN requests with status codes 17, 18, 40, or 42, never returning EAPOL Message 1 (PMKID).

#### Refactoring Plan
1. **Parse Beacon / Probe Response in `onPacket()`:**
   When a beacon or probe response for `targetBssid_` arrives:
   - Inspect Tagged Parameters following the fixed 12-byte Management frame header.
   - Look for **Tag 48 (RSN / 0x30)** and **Tag 221 (Vendor Specific WPA1 / 0xDD with OUI `00:50:F2:01`)**.
   - Store the target AP's advertised pairwise cipher list and AKM list in a struct:
     ```cpp
     struct ApSecurityInfo {
         bool hasRsn = false;
         bool hasWpa1 = false;
         bool supportsCcmp = false;
         bool supportsTkip = false;
         bool supportsPsk = false;
         bool supportsSae = false;
         uint8_t rawRsnIe[64];
         uint8_t rawRsnLen = 0;
     };
     ```
2. **Dynamic Association Request Generation in `pmkSendAssoc()`:**
   - If the AP advertised an RSN IE: Construct the Association Request echoing back a valid WPA2-PSK AKM (`00:0F:AC:02`) and matching pairwise cipher (prefer CCMP `00:0F:AC:04`, fallback to TKIP `00:0F:AC:02`).
   - If the AP is WPA3 Transition Mode: Send WPA2-PSK CCMP while maintaining appropriate RSN capability bits.
   - If the AP only supports WPA1/TKIP: Inject the WPA Vendor IE (`00:50:F2:01`) instead of Tag 48.
3. **Adaptive Retries:**
   If no EAPOL Message 1 is received after 3 attempts, cycle the cipher suite selector (e.g., attempt CCMP -> attempt TKIP).

---

## Verification & Build Checklist

1. **Compilation:**
   Run `pio run -e tlora_pager` and ensure:
   - Zero compilation errors.
   - Clean linking of all app modules.
   - Flash and RAM footprints remain within board partition limits.
2. **App Transition Stability:**
   Verify switching between `WARDRIVE`, `SUBGHZ`, and `MC CHAT` resets and restores SX1262 radio functionality without requiring a device reboot.
3. **Settings Backup Test:**
   Inspect `/loot/settings.bak` generated on the SD card to confirm that sensitive fields are no longer plaintext hex strings.
4. **PMKID Test:**
   Confirm Association frames generated on test APs (WPA2, Transition, and TKIP) trigger EAPOL 1/4 frame capture into `.pcap`.

---

## Instructions for Claude

- Read all referenced files (`src/main.cpp`, `src/pmkid.cpp`, `src/settings_backup.cpp`, `src/meshcore_node.cpp`, `src/meshsniff.cpp`, `src/app.h`).
- Implement the changes cleanly following the project's existing coding style (concise C++17, defensive embedded checks, minimal dynamic allocation).
- Commit your changes with clear, modular Git commits for each task.

