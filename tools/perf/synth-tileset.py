#!/usr/bin/env python3
"""Write a synthetic tileset the size of a large real one (e.g. UltiCa), for timing
tileset loads (tools/perf/STARTUP.md, background tileset preparation).

Usage: synth-tileset.py <output dir> [atlases] [sprites per atlas]
Sprites are 32x32: a transparent background with a soft-edged colored blob and some
noise, so the PNGs compress roughly like sprite art.  Atlases are 512 px wide.
"""
import json
import os
import sys

import numpy as np
from PIL import Image

out = sys.argv[1]
atlases = int(sys.argv[2]) if len(sys.argv) > 2 else 12
per_atlas = int(sys.argv[3]) if len(sys.argv) > 3 else 2048
size = 32
cols = 512 // size
rng = np.random.default_rng(1)
os.makedirs(out, exist_ok=True)
yy, xx = np.mgrid[0:size, 0:size]
tiles = []
n = 0
for a in range(atlases):
    rows = (per_atlas + cols - 1) // cols
    img = np.zeros((rows * size, cols * size, 4), dtype=np.uint8)
    for i in range(per_atlas):
        cy, cx = rng.uniform(8, 24, 2)
        ry, rx = rng.uniform(4, 14, 2)
        inside = ((yy - cy) / ry) ** 2 + ((xx - cx) / rx) ** 2 <= 1.0
        sprite = np.zeros((size, size, 4), dtype=np.uint8)
        base = rng.integers(0, 256, 3)
        noise = rng.integers(-24, 24, (size, size, 3))
        sprite[..., :3] = np.clip(base + noise, 0, 255)
        sprite[..., 3] = np.where(inside, 255, 0)
        sprite[..., :3] *= inside[..., None]
        r, c = divmod(i, cols)
        img[r * size:(r + 1) * size, c * size:(c + 1) * size] = sprite
    name = f"atlas_{a}.png"
    Image.fromarray(img, "RGBA").save(os.path.join(out, name), optimize=False)
    tiles.append({
        "file": name,
        "tiles": [{"id": f"synth_{n + i}", "fg": n + i, "rotates": False} for i in range(per_atlas)],
    })
    n += per_atlas
tiles[0]["tiles"].append({"id": ["unknown", "unknown_terrain"], "fg": 0})
with open(os.path.join(out, "tile_config.json"), "w") as f:
    json.dump({"tile_info": [{"width": size, "height": size}], "tiles-new": tiles}, f)
with open(os.path.join(out, "tileset.txt"), "w") as f:
    f.write("NAME: SynthLarge\nVIEW: SynthLarge\nJSON: tile_config.json\nTILESET: atlas_0.png\n")
print(f"{atlases} atlases, {n} sprites, {atlases * 512 * ((per_atlas + cols - 1) // cols) * size} px")
