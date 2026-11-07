"""Render offline map tiles for the Pager from Protomaps' OpenStreetMap vector tiles.

Reads only the needed byte ranges of a Protomaps daily build, draws each tile in the cyberpunk
palette, and writes raw RGB565 files the firmware loads from the SD card:

    <out>/<zoom>/<x>/<y>.raw     (256x256, little-endian RGB565, 131072 bytes)

Copy the whole "tiles" folder to the root of the SD card (/tiles/15/x/y.raw).

Usage:
    python tools/make_tiles.py                       # Denver metro, zoom 12-15 (the firmware's range)
    python tools/make_tiles.py --bbox -0.25,51.44,0.02,51.56 --out tiles   # your own area
    python tools/make_tiles.py --zoom 15             # just the detailed street level
    python tools/make_tiles.py --preview-only        # 3x3 PNG sample, nothing written

Map data (c) OpenStreetMap contributors (ODbL). Basemap tiles by Protomaps.
"""
import argparse
import gzip
import math
import os
import struct
import sys
import time
import urllib.request

from PIL import Image, ImageDraw
from pmtiles.reader import Reader

UA = "wardrive-pager-tile-tool/1.0 (personal wardriving map)"
SS = 2                      # supersampling factor
TILE = 256

# Palette (RGB)
BG = (13, 8, 24)
LAND_GREEN = (15, 30, 46)
WATER = (6, 28, 66)
BUILDING = (30, 19, 56)
ROAD_PATH = (44, 32, 78)
ROAD_MINOR = (60, 40, 104)
ROAD_MEDIUM = (96, 52, 150)
ROAD_MAJOR = (140, 34, 100)
ROAD_HIGHWAY = (0, 220, 240)
HIGHWAY_GLOW = (0, 90, 110)
MAJOR_GLOW = (54, 16, 44)
RAIL = (70, 62, 104)

GREEN_KINDS = {"park", "nature_reserve", "forest", "wood", "grassland", "scrub", "golf_course", "cemetery",
               "garden", "playground", "pitch", "recreation_ground", "village_green", "meadow", "farmland",
               "protected_area", "national_park", "grass", "heath", "wetland"}


# ---------- Mapbox Vector Tile decoding (just what we need) ----------

def _varint(buf, i):
    shift = 0
    out = 0
    while True:
        b = buf[i]
        i += 1
        out |= (b & 0x7F) << shift
        if not b & 0x80:
            return out, i
        shift += 7


def _fields(buf):
    """Yield (field_number, wire_type, value) for one protobuf message."""
    i = 0
    n = len(buf)
    while i < n:
        key, i = _varint(buf, i)
        fn, wt = key >> 3, key & 7
        if wt == 0:
            v, i = _varint(buf, i)
        elif wt == 2:
            ln, i = _varint(buf, i)
            v = buf[i:i + ln]
            i += ln
        elif wt == 1:
            v = buf[i:i + 8]
            i += 8
        elif wt == 5:
            v = buf[i:i + 4]
            i += 4
        else:
            raise ValueError("bad wire type %d" % wt)
        yield fn, wt, v


def _packed(buf):
    i = 0
    out = []
    while i < len(buf):
        v, i = _varint(buf, i)
        out.append(v)
    return out


def _value(buf):
    for fn, wt, v in _fields(buf):
        if fn == 1:
            return v.decode("utf-8", "replace")
        if fn == 2:
            return struct.unpack("<f", v)[0]
        if fn == 3:
            return struct.unpack("<d", v)[0]
        if fn in (4, 5):
            return v
        if fn == 6:
            return (v >> 1) ^ -(v & 1)
        if fn == 7:
            return bool(v)
    return None


def _geometry(cmds, gtype):
    """Return a list of paths; each path is a list of (x, y). Polygons are lists of rings."""
    paths, cur = [], []
    x = y = 0
    i = 0
    while i < len(cmds):
        c = cmds[i]
        i += 1
        cid, count = c & 7, c >> 3
        if cid == 7:                      # ClosePath
            if cur:
                cur.append(cur[0])
                paths.append(cur)
                cur = []
            continue
        for _ in range(count):
            dx, dy = cmds[i], cmds[i + 1]
            i += 2
            x += (dx >> 1) ^ -(dx & 1)
            y += (dy >> 1) ^ -(dy & 1)
            if cid == 1:                  # MoveTo
                if cur and gtype == 2:
                    paths.append(cur)
                cur = [(x, y)]
            else:                         # LineTo
                cur.append((x, y))
    if cur and gtype == 2:
        paths.append(cur)
    return paths


def decode_tile(data):
    """Return {layer_name: (extent, [(props, gtype, paths)])}."""
    layers = {}
    for fn, wt, lb in _fields(data):
        if fn != 3:
            continue
        name, extent, keys, vals, feats = "", 4096, [], [], []
        for lfn, lwt, lv in _fields(lb):
            if lfn == 1:
                name = lv.decode()
            elif lfn == 2:
                feats.append(lv)
            elif lfn == 3:
                keys.append(lv.decode())
            elif lfn == 4:
                vals.append(_value(lv))
            elif lfn == 5:
                extent = lv
        out = []
        for fb in feats:
            tags, gtype, geom = [], 0, []
            for ffn, fwt, fv in _fields(fb):
                if ffn == 2:
                    tags = _packed(fv)
                elif ffn == 3:
                    gtype = fv
                elif ffn == 4:
                    geom = _packed(fv)
            props = {}
            for k in range(0, len(tags) - 1, 2):
                props[keys[tags[k]]] = vals[tags[k + 1]]
            if gtype in (2, 3):
                out.append((props, gtype, _geometry(geom, gtype)))
        layers[name] = (extent, out)
    return layers


# ---------- Rendering ----------

def ring_area(r):
    return sum(r[i][0] * r[i + 1][1] - r[i + 1][0] * r[i][1] for i in range(len(r) - 1)) / 2.0


def fill_polys(img, features, extent, color):
    """Fill polygon features (exterior rings add, holes cut) with one color."""
    if not features:
        return
    size = TILE * SS
    k = size / float(extent)
    mask = Image.new("L", (size, size), 0)
    d = ImageDraw.Draw(mask)
    for _props, _gt, rings in features:
        for r in rings:
            if len(r) < 4:
                continue
            pts = [(x * k, y * k) for x, y in r]
            d.polygon(pts, fill=0 if ring_area(r) < 0 else 255)
    img.paste(Image.new("RGB", (size, size), color), (0, 0), mask)


def stroke_lines(img, features, extent, color, width):
    if not features:
        return
    size = TILE * SS
    k = size / float(extent)
    d = ImageDraw.Draw(img)
    for _props, _gt, paths in features:
        for p in paths:
            if len(p) < 2:
                continue
            pts = [(x * k, y * k) for x, y in p]
            d.line(pts, fill=color, width=max(1, int(round(width * SS))), joint="curve")


def road_class(props):
    kind = props.get("kind", "")
    detail = props.get("kind_detail", "")
    if kind == "highway" or detail in ("motorway", "trunk"):
        return "highway"
    if kind == "major_road":
        return "major"
    if kind == "medium_road":
        return "medium"
    if kind == "minor_road":
        return "minor"
    if kind == "rail":
        return "rail"
    return "path"


def render(layers, z=15):
    size = TILE * SS
    img = Image.new("RGB", (size, size), BG)

    def layer(name):
        return layers.get(name, (4096, []))

    ext, feats = layer("natural")
    fill_polys(img, [f for f in feats if f[0].get("kind") in GREEN_KINDS and f[1] == 3], ext, LAND_GREEN)
    ext, feats = layer("landuse")
    fill_polys(img, [f for f in feats if f[0].get("kind") in GREEN_KINDS and f[1] == 3], ext, LAND_GREEN)
    ext, feats = layer("water")
    fill_polys(img, [f for f in feats if f[1] == 3], ext, WATER)
    stroke_lines(img, [f for f in feats if f[1] == 2], ext, WATER, 1.5)
    if z >= 14:   # building footprints are noise when zoomed out
        ext, feats = layer("buildings")
        fill_polys(img, [f for f in feats if f[1] == 3], ext, BUILDING)

    ext, feats = layer("roads")
    by = {}
    for f in feats:
        if f[1] != 2 or f[0].get("is_tunnel"):
            continue
        by.setdefault(road_class(f[0]), []).append(f)
    stroke_lines(img, by.get("rail", []), ext, RAIL, 1)
    stroke_lines(img, by.get("path", []), ext, ROAD_PATH, 1)
    stroke_lines(img, by.get("minor", []), ext, ROAD_MINOR, 1.2)
    stroke_lines(img, by.get("medium", []), ext, ROAD_MEDIUM, 1.8)
    stroke_lines(img, by.get("major", []), ext, MAJOR_GLOW, 5)
    stroke_lines(img, by.get("major", []), ext, ROAD_MAJOR, 2.4)
    stroke_lines(img, by.get("highway", []), ext, HIGHWAY_GLOW, 6)
    stroke_lines(img, by.get("highway", []), ext, ROAD_HIGHWAY, 2.8)

    return img.resize((TILE, TILE), Image.LANCZOS)


def rgb565(img):
    raw = img.convert("RGB").tobytes()
    out = bytearray(TILE * TILE * 2)
    j = 0
    for i in range(0, len(raw), 3):
        v = ((raw[i] & 0xF8) << 8) | ((raw[i + 1] & 0xFC) << 3) | (raw[i + 2] >> 3)
        out[j] = v & 0xFF
        out[j + 1] = v >> 8
        j += 2
    return bytes(out)


# ---------- Tile math and fetching ----------

def deg2tile(lat, lon, z):
    n = 2 ** z
    x = int((lon + 180.0) / 360.0 * n)
    y = int((1.0 - math.asinh(math.tan(math.radians(lat))) / math.pi) / 2.0 * n)
    return x, y


class Source:
    def __init__(self, url):
        self.url = url
        self.cache = {}

    def get_bytes(self, offset, length):
        key = (offset, length)
        if key in self.cache:
            return self.cache[key]
        req = urllib.request.Request(self.url, headers={
            "Range": "bytes=%d-%d" % (offset, offset + length - 1), "User-Agent": UA})
        for attempt in range(4):
            try:
                with urllib.request.urlopen(req, timeout=60) as r:
                    data = r.read()
                break
            except Exception:
                if attempt == 3:
                    raise
                time.sleep(2 * (attempt + 1))
        self.cache[key] = data
        return data


def fetch(reader, z, x, y):
    data = reader.get(z, x, y)
    if not data:
        return None
    try:
        data = gzip.decompress(data)
    except OSError:
        pass
    return decode_tile(data)


def parse_zooms(spec):
    """'15' -> [15]; '12-15' -> [12,13,14,15]; '12,14' -> [12,14]."""
    out = set()
    for part in str(spec).split(","):
        part = part.strip()
        if "-" in part:
            a, b = part.split("-", 1)
            out.update(range(int(a), int(b) + 1))
        elif part:
            out.add(int(part))
    return sorted(out)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--bbox", default="-105.15,39.55,-104.70,39.95", help="west,south,east,north")
    ap.add_argument("--zoom", default="12-15", help="single like 15, or a range like 12-15 (firmware uses 12-15)")
    ap.add_argument("--build", default="20261102", help="Protomaps build date")
    ap.add_argument("--out", default="tiles")
    ap.add_argument("--preview-only", action="store_true")
    args = ap.parse_args()
    zooms = parse_zooms(args.zoom)
    if not zooms:
        print("no zoom levels in --zoom %r" % args.zoom)
        return

    root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
    out_dir = args.out if os.path.isabs(args.out) else os.path.join(root, args.out)
    src = Source("https://build.protomaps.com/%s.pmtiles" % args.build)
    reader = Reader(src.get_bytes)

    if args.preview_only:
        z = max(zooms)
        cx, cy = deg2tile(39.7392, -104.9903, z)
        sheet = Image.new("RGB", (TILE * 3, TILE * 3))
        for dy in range(-1, 2):
            for dx in range(-1, 2):
                layers = fetch(reader, z, cx + dx, cy + dy)
                sheet.paste(render(layers, z) if layers else Image.new("RGB", (TILE, TILE), BG),
                            ((dx + 1) * TILE, (dy + 1) * TILE))
        path = os.path.join(root, "sim", "tiles_preview.png")
        os.makedirs(os.path.dirname(path), exist_ok=True)
        sheet.save(path)
        print("wrote", path, "(zoom %d, tiles around %d %d)" % (z, cx, cy))
        return

    w, s, e, n = [float(v) for v in args.bbox.split(",")]

    plan = []
    grand = 0
    for z in zooms:
        x0, y1 = deg2tile(s, w, z)
        x1, y0 = deg2tile(n, e, z)
        n_tiles = (x1 - x0 + 1) * (y1 - y0 + 1)
        plan.append((z, x0, x1, y0, y1, n_tiles))
        grand += n_tiles
    print("bbox %s, zoom %s: %d tiles, ~%.0f MB on the SD card" %
          (args.bbox, args.zoom, grand, grand * TILE * TILE * 2 / 1048576))

    done = skipped = empty = 0
    t0 = time.time()
    for z, x0, x1, y0, y1, n_tiles in plan:
        print("zoom %d: x %d..%d, y %d..%d = %d tiles" % (z, x0, x1, y0, y1, n_tiles))
        for x in range(x0, x1 + 1):
            for y in range(y0, y1 + 1):
                path = os.path.join(out_dir, str(z), str(x), "%d.raw" % y)
                if os.path.exists(path) and os.path.getsize(path) == TILE * TILE * 2:
                    skipped += 1
                    continue
                layers = fetch(reader, z, x, y)
                img = render(layers, z) if layers else Image.new("RGB", (TILE, TILE), BG)
                if not layers:
                    empty += 1
                os.makedirs(os.path.dirname(path), exist_ok=True)
                with open(path, "wb") as f:
                    f.write(rgb565(img))
                done += 1
                if done % 25 == 0:
                    rate = done / (time.time() - t0)
                    print("  %d/%d tiles (%.1f/s, ~%d min left)" % (done + skipped, grand, rate,
                                                               (grand - done - skipped) / max(rate, 0.01) / 60), flush=True)
    print("done: %d written, %d already present, %d without data" % (done, skipped, empty))


if __name__ == "__main__":
    sys.exit(main())
