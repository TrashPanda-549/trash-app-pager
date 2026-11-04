// Keeps a copy of the Pager's saved settings on the SD card (/loot/settings.bak) so a full reflash,
// which erases the flash memory they live in, doesn't lose them. Covered: display settings, the
// MeshCore identity and channel, the WiGLE/WDGWars keys and the scan mode.
//
// The file holds the API keys and the MeshCore private key in the clear (hex-encoded, not encrypted),
// so treat the card like the keys themselves.
#pragma once
#include <Arduino.h>

// Writes the backup. Skips (returns false) when there is nothing to save, so an empty memory never
// overwrites a good backup, or when the SD card isn't usable.
bool settingsBackupNow();

// If every covered setting is missing (a fresh or freshly flashed Pager) and a backup file exists,
// loads it back into flash. Call after the SD card is mounted and before any setting is read.
bool settingsRestoreIfEmpty();
