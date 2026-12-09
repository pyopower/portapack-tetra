#!/usr/bin/env python3
"""Map tiles for Mayhem's GeoMap (/OSM/z/x/y.bmp, 256x256, 16-bit BMP) drawn from OpenStreetMap data (Geofabrik
shapefiles, ODbL: "(c) OpenStreetMap contributors"), no tile server involved. A simple style for the 240x320 screen:
landuse, water, roads by class, buildings from zoom 15, place names.
Usage: render_tiles.py shp_dir lat0 lat1 lon0 lon1 zmin zmax out_dir"""
import math, os, sys, struct
import numpy as np
import shapefile
from PIL import Image, ImageDraw, ImageFont

SHP, OUT = sys.argv[1], sys.argv[8]
LA0, LA1, LO0, LO1 = map(float, sys.argv[2:6])
ZMIN, ZMAX = int(sys.argv[6]), int(sys.argv[7])
SS = 2   # supersampling (smoother lines)

def wpx(lon, lat, z):   # world pixel at zoom z
    n = 256 * 2 ** z
    s = math.sin(math.radians(max(min(lat, 85.0), -85.0)))
    return (lon + 180.0) / 360.0 * n, (0.5 - math.log((1 + s) / (1 - s)) / (4 * math.pi)) * n

def tile_of(lon, lat, z):
    x, y = wpx(lon, lat, z)
    return int(x // 256), int(y // 256)

def load(name, kind):
    """features: (bbox lon0 lat0 lon1 lat1, parts [[(lon,lat)..]..], record dict)"""
    path = os.path.join(SHP, name)
    if not os.path.exists(path + ".shp"): return []
    r = shapefile.Reader(path)
    fields = [f[0] for f in r.fields[1:]]
    out = []
    for sr in r.iterShapeRecords():
        s = sr.shape
        if not s.points: continue
        pts = s.points
        idx = list(s.parts) + [len(pts)] if len(s.parts) else [0, len(pts)]
        parts = [pts[idx[i]:idx[i + 1]] for i in range(len(idx) - 1)]
        out.append((s.bbox if hasattr(s, "bbox") else (pts[0][0], pts[0][1], pts[0][0], pts[0][1]), parts,
                    dict(zip(fields, sr.record))))
    return out

print("leyendo datos...", flush=True)
landuse = load("gis_osm_landuse_a_free_1", "a")
water_a = load("gis_osm_water_a_free_1", "a")
waterways = load("gis_osm_waterways_free_1", "l")
roads = load("gis_osm_roads_free_1", "l")
rail = load("gis_osm_railways_free_1", "l")
buildings = load("gis_osm_buildings_a_free_1", "a")
places = load("gis_osm_places_free_1", "p")
admin = [f for f in load("gis_osm_adminareas_a_free_1", "a") if str(f[2].get("fclass", "")) in ("national", "country")]
print("carreteras", len(roads), "edificios", len(buildings), "usos", len(landuse), flush=True)

BG = (242, 239, 233)
LANDUSE = {"residential": (224, 221, 216), "commercial": (238, 214, 214), "retail": (238, 214, 214),
           "industrial": (230, 220, 232), "forest": (205, 228, 190), "park": (200, 236, 190), "grass": (224, 240, 206),
           "meadow": (224, 240, 206), "farmland": (238, 240, 213), "scrub": (214, 232, 196), "recreation_ground": (210, 240, 200),
           "cemetery": (200, 222, 200)}
ROADS = [   # fclass: (min zoom, colour, width at zoom 15 (px), casing)
    (("motorway", "motorway_link", "trunk", "trunk_link"), 8, (232, 146, 162), 9, (180, 90, 110)),
    (("primary", "primary_link"), 8, (246, 180, 110), 8, (190, 120, 60)),
    (("secondary", "secondary_link"), 10, (247, 225, 140), 7, (180, 160, 80)),
    (("tertiary", "tertiary_link"), 11, (255, 255, 255), 6, (170, 170, 170)),
    (("residential", "unclassified", "living_street", "pedestrian", "road"), 13, (255, 255, 255), 5, (190, 190, 190)),
    (("service",), 14, (255, 255, 255), 3, (200, 200, 200)),
    (("track", "path", "footway", "cycleway", "steps", "bridleway", "track_grade1", "track_grade2", "track_grade3",
      "track_grade4", "track_grade5"), 14, (170, 120, 80), 1, None),
]
try:
    FONT = {k: ImageFont.truetype("/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf", k) for k in (10, 12, 14)}
except Exception:
    FONT = {k: ImageFont.load_default() for k in (10, 12, 14)}

def save_bmp16(img, path):
    a = np.asarray(img.convert("RGB"), dtype=np.uint16)
    v = ((a[:, :, 0] >> 3) << 10) | ((a[:, :, 1] >> 3) << 5) | (a[:, :, 2] >> 3)
    data = v[::-1].astype("<u2").tobytes()          # bottom-up rows, 512 bytes each (aligned)
    hdr = struct.pack("<2sIHHI", b"BM", 54 + len(data), 0, 0, 54)
    dib = struct.pack("<IiiHHIIiiII", 40, img.size[0], img.size[1], 1, 16, 0, len(data), 2835, 2835, 0, 0)
    with open(path, "wb") as f: f.write(hdr + dib + data)

def render(z, tx, ty):
    S = 256 * SS
    ox, oy = tx * 256, ty * 256
    # tile bounds in lon/lat (with a margin for wide lines and labels)
    n = 2.0 ** z
    lon0 = tx / n * 360 - 180; lon1 = (tx + 1) / n * 360 - 180
    lat1 = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * ty / n))))
    lat0 = math.degrees(math.atan(math.sinh(math.pi * (1 - 2 * (ty + 1) / n))))
    m = (lon1 - lon0) * 0.1
    def hit(bb): return not (bb[2] < lon0 - m or bb[0] > lon1 + m or bb[3] < lat0 - m or bb[1] > lat1 + m)
    def P(part): return [((wpx(lo, la, z)[0] - ox) * SS, (wpx(lo, la, z)[1] - oy) * SS) for lo, la in part]
    img = Image.new("RGB", (S, S), BG)
    d = ImageDraw.Draw(img)
    scale = 2.0 ** (z - 15)                       # line widths relative to zoom 15
    for bb, parts, rec in landuse:
        c = LANDUSE.get(rec.get("fclass"))
        if c and hit(bb):
            for p in parts:
                if len(p) > 2: d.polygon(P(p), fill=c)
    for bb, parts, rec in water_a:
        if hit(bb):
            for p in parts:
                if len(p) > 2: d.polygon(P(p), fill=(170, 211, 223))
    for bb, parts, rec in waterways:
        if hit(bb):
            w = max(1, int((4 if rec.get("fclass") == "river" else 2) * scale * SS))
            if z >= 10 or rec.get("fclass") == "river":
                for p in parts: d.line(P(p), fill=(120, 170, 205), width=w)
    if z >= 15:
        for bb, parts, rec in buildings:
            if hit(bb):
                for p in parts:
                    if len(p) > 2: d.polygon(P(p), fill=(214, 204, 194), outline=(190, 178, 166))
    for bb, parts, rec in rail:
        if z >= 11 and hit(bb):
            for p in parts: d.line(P(p), fill=(120, 120, 120), width=max(1, int(2 * SS * min(1, scale * 2))))
    # roads: casings then fills, minor first
    for layer in ("case", "fill"):
        for classes, zmin, col, w15, case in reversed(ROADS):
            if z < zmin: continue
            w = max(1, int(round(w15 * max(scale, 0.18) * SS)))
            for bb, parts, rec in roads:
                if rec.get("fclass") not in classes or not hit(bb): continue
                for p in parts:
                    q = P(p)
                    if len(q) < 2: continue
                    if layer == "case" and case and w >= 3: d.line(q, fill=case, width=w + 2 * SS, joint="curve")
                    elif layer == "fill": d.line(q, fill=col, width=w, joint="curve")
    for bb, parts, rec in admin:
        if hit(bb):
            for p in parts: d.line(P(p), fill=(160, 100, 170), width=max(1, SS * 2))
    img = img.resize((256, 256), Image.LANCZOS)
    # place names
    d = ImageDraw.Draw(img)
    for bb, parts, rec in places:
        cls = rec.get("fclass")
        if not ((cls in ("city", "town") and z >= 9) or (cls == "village" and z >= 12) or (cls in ("hamlet", "suburb", "neighbourhood") and z >= 14)):
            continue
        lo, la = parts[0][0]
        x, y = wpx(lo, la, z); x -= ox; y -= oy
        if not (-40 < x < 296 and -20 < y < 276): continue
        f = FONT[14 if cls in ("city", "town") else 12 if cls == "village" else 10]
        name = str(rec.get("name") or "")
        if not name: continue
        tw = d.textlength(name, font=f)
        for dx, dy in ((-1, 0), (1, 0), (0, -1), (0, 1)):
            d.text((x - tw / 2 + dx, y - 7 + dy), name, font=f, fill=(255, 255, 255))
        d.text((x - tw / 2, y - 7), name, font=f, fill=(40, 40, 40))
    return img

done = 0
for z in range(ZMIN, ZMAX + 1):
    x0, y1 = tile_of(LO0, LA0, z); x1, y0 = tile_of(LO1, LA1, z)
    for tx in range(x0, x1 + 1):
        for ty in range(y0, y1 + 1):
            dst = os.path.join(OUT, str(z), str(tx), "%d.bmp" % ty)
            os.makedirs(os.path.dirname(dst), exist_ok=True)
            save_bmp16(render(z, tx, ty), dst)
            done += 1
    print("zoom", z, "listo", done, flush=True)
