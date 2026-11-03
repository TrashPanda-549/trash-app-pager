"""Check a wardrive CSV against the WiGLE 1.6 layout before uploading to wigle.net or wdgwars.pl.

Usage:  python tools/validate_wigle.py path/to/wardrive-*.csv [more files]
Exit status is 1 if any file has problems.
"""
import csv
import re
import sys
from datetime import datetime

COLUMNS = ["MAC", "SSID", "AuthMode", "FirstSeen", "Channel", "Frequency", "RSSI", "CurrentLatitude",
           "CurrentLongitude", "AltitudeMeters", "AccuracyMeters", "RCOIs", "MfgrId", "Type"]
TYPES = {"WIFI", "BLE", "BT", "GSM", "LTE", "CDMA", "WCDMA", "NR"}
MAC_RE = re.compile(r"^[0-9A-Fa-f]{2}(:[0-9A-Fa-f]{2}){5}$")
MAX_BYTES = 40 * 1024 * 1024   # wdgwars.pl upload limit
MAX_ERRORS = 10


def check(path):
    errors = []
    rows = 0
    size = 0
    with open(path, "r", newline="", encoding="utf-8", errors="replace") as f:
        data = f.read()
    size = len(data.encode("utf-8"))
    if size > MAX_BYTES:
        errors.append("file is %.1f MB; wdgwars.pl rejects files over 40 MB" % (size / 1048576))

    lines = data.splitlines()
    if len(lines) < 2:
        return ["fewer than 2 lines"], 0, size
    if not lines[0].startswith("WigleWifi-1."):
        errors.append("line 1 must start with WigleWifi-1.x (got %r)" % lines[0][:40])
    header = next(csv.reader([lines[1]]))
    if header != COLUMNS:
        errors.append("line 2 columns differ from WiGLE 1.6:\n    got      %s\n    expected %s" % (header, COLUMNS))

    for n, row in enumerate(csv.reader(lines[2:]), start=3):
        if not row:
            continue
        rows += 1
        if len(errors) >= MAX_ERRORS:
            continue
        if len(row) != len(COLUMNS):
            errors.append("line %d: %d fields, expected %d" % (n, len(row), len(COLUMNS)))
            continue
        rec = dict(zip(COLUMNS, row))
        if not MAC_RE.match(rec["MAC"]):
            errors.append("line %d: bad MAC %r" % (n, rec["MAC"]))
        try:
            datetime.strptime(rec["FirstSeen"], "%Y-%m-%d %H:%M:%S")
        except ValueError:
            errors.append("line %d: FirstSeen %r is not YYYY-MM-DD HH:MM:SS" % (n, rec["FirstSeen"]))
        try:
            lat, lon = float(rec["CurrentLatitude"]), float(rec["CurrentLongitude"])
            if not (-90 <= lat <= 90 and -180 <= lon <= 180) or (lat == 0 and lon == 0):
                errors.append("line %d: position %s,%s is out of range or 0,0" % (n, lat, lon))
        except ValueError:
            errors.append("line %d: latitude/longitude are not numbers" % n)
        for col in ("Channel", "Frequency", "RSSI"):
            try:
                int(rec[col])
            except ValueError:
                errors.append("line %d: %s %r is not an integer" % (n, col, rec[col]))
        if rec["Type"] not in TYPES:
            errors.append("line %d: unknown Type %r" % (n, rec["Type"]))
    return errors, rows, size


def main(paths):
    bad = False
    for p in paths:
        errors, rows, size = check(p)
        status = "OK " if not errors else "BAD"
        print("%s %s  (%d rows, %.1f KB)" % (status, p, rows, size / 1024))
        for e in errors[:MAX_ERRORS]:
            print("   -", e)
        bad = bad or bool(errors)
    return 1 if bad else 0


if __name__ == "__main__":
    if len(sys.argv) < 2:
        print(__doc__)
        sys.exit(2)
    sys.exit(main(sys.argv[1:]))
