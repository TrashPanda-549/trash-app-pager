// Keeps an encrypted copy of the Pager's saved settings on the SD card (/loot/settings.bak) so a full reflash,
// which erases the flash memory they live in, doesn't lose them. Covered: display settings, the
// MeshCore identity and channel, the WiGLE/WDGWars keys and the scan mode.
//
// The file is encrypted and authenticated with AES-256-GCM using a key derived from the physical
// ESP32-S3's hardware eFuse MAC address, preventing plaintext credential extraction if the SD card is removed.
#pragma once
#include <Arduino.h>

// Writes the backup. Skips (returns false) when there is nothing to save, so an empty memory never
// overwrites a good backup, or when the SD card isn't usable.
bool settingsBackupNow();

// If every covered setting is missing (a fresh or freshly flashed Pager) and a backup file exists,
// loads it back into flash. Supports both modern encrypted backups and legacy plaintext backups.
// Call after the SD card is mounted and before any setting is read.
bool settingsRestoreIfEmpty();
