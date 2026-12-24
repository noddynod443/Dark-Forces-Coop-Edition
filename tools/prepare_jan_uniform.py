"""Generate an optional local Jan uniform mask from the accepted Jan avatar."""
import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import struct
import zlib

from directional_pack import PACK_CELL
from directional_pk3 import read_base

JAN_SHA256 = "7d35391b3c9456c07d7aeb209a6955da128699e753493242cea797b645cf4298"
MAGIC = b"TFEJANM1"
# Inclusive top-left and exclusive bottom-right bounds of the visible tan
# chest/back and lower fabric panels, in approved TFEDIR1 cell order.
# Restrict to unambiguous fabric inside each panel. Keep straps, hands,
# belts, flash, gun, holster, hair and lower-body pixels out of these bounds.
PANELS = (
    ((10,17,23,26), (11,32,22,39)),  # 1 walking S 01
    ((7,17,20,26), (8,32,19,39)),
    ((12,18,19,24), (12,33,19,38)),
    ((8,18,21,29), (11,33,20,38)),
    ((7,17,22,28), (9,33,19,38)),
    ((15,18,23,24), (14,34,22,39)),
    ((9,18,23,26), (11,33,23,40)),
    ((9,17,23,26), (11,32,23,39)),
    ((7,17,19,26), (8,31,19,38)),
    ((8,19,15,25), (10,34,17,39)),
    ((10,18,20,27), (10,32,21,38)),
    ((7,18,21,29), (9,32,19,37)),
    ((6,18,18,28), (7,32,17,36)),   # 13 standing NE 01
    ((13,18,20,25), (12,33,20,38)),
    ((12,18,24,25), (12,33,23,39)),
    ((9,17,23,26), (11,32,22,39)),
    ((8,17,20,26), (9,31,18,39)),
    ((9,19,16,25), (10,33,16,38)),
    ((7,18,21,29), (8,33,19,38)),
    ((12,18,21,25), (13,35,20,39)),
    ((8,17,22,26), (10,32,21,39)),
    ((7,17,20,26), (9,32,19,39)),
    ((9,19,16,25), (10,34,16,38)),
    ((7,18,21,28), (8,32,19,37)),
    ((12,18,19,24), (13,34,19,39)), # 25 walking E 04
    ((9,18,22,26), (10,33,23,39)),
    ((9,17,14,24), (20,17,25,24), (11,35,24,39)),
    ((10,17,23,22), (13,33,23,38)),
    ((16,17,24,23), (17,32,25,37)),
    ((13,17,22,26), (10,32,20,37)),
    ((7,17,22,28), (8,32,21,37)),
    ((6,17,17,27), (8,33,17,37)),
    ((8,18,16,23), (7,34,15,38)),
    ((10,17,23,23), (11,30,24,36)),
    ((15,12,25,19), (10,24,24,28)),
    ((19,12,27,18), (15,23,29,28)),
    ((21,11,30,16), (30,5,37,11)),  # 37 horizontal fall
    ((32,10,39,15), (45,8,52,14)),
    ((9,16,24,25), (11,31,23,38)),
    ((10,17,23,26), (11,31,23,38)),
    ((14,18,22,24), (15,32,21,37)),
    ((7,18,21,28), (7,32,20,37)),
    ((8,18,16,24), (9,33,15,38)),
    ((11,18,24,26), (12,31,23,38)),
    ((10,17,24,26), (11,31,24,38)),
    ((7,17,19,26), (7,31,19,39)),
    ((13,18,23,24), (16,33,22,38)),
    ((7,18,19,28), (8,32,18,38)),
    ((6,18,21,28), (7,33,20,38)),   # 49 firing N 01
    ((8,17,16,26), (7,32,17,37)),
    ((10,17,17,23), (8,32,16,37)),
    ((11,18,23,25), (12,32,23,39)),
    ((11,16,24,24), (13,31,23,37)),
    ((10,16,24,25), (12,31,23,38)),
    ((16,17,24,24), (16,32,22,37)),
    ((8,16,20,26), (8,31,19,36)),
    ((7,17,22,28), (8,31,20,36)),
    ((6,17,20,27), (7,31,17,36)),
    ((12,17,20,24), (12,32,20,37)),
    ((10,17,23,24), (12,30,23,36)),
    ((11,16,24,24), (11,30,24,37)),  # 61 damage S 02
    ((11,16,23,25), (12,31,24,38)),
    ((16,17,26,23), (16,32,24,37)),
    ((13,17,23,26), (12,33,24,38)),
    ((7,17,22,28), (9,32,21,38)),
    ((13,17,22,23), (15,32,23,37)),
    ((11,16,26,24), (12,29,23,36)),
)


def cell_masks(pack):
    if sha256(pack.read_bytes()).hexdigest() != JAN_SHA256:
        raise ValueError("Use the accepted 67-cell Jan pack for these reviewed regions")
    palette, _, count, data = read_base(pack)
    colors = [tuple(palette[i:i + 3]) for i in range(0, len(palette), 3)]
    if count != len(PANELS):
        raise ValueError("Mask review and sprite cell count differ")
    offset = 0
    for cell_id, panels in enumerate(PANELS, 1):
        width, height, _, _ = PACK_CELL.unpack_from(data, offset)
        offset += PACK_CELL.size
        pixels = data[offset:offset + width * height]
        offset += len(pixels)
        mask = bytearray(len(pixels))
        for left, top, right, bottom in panels:
            if not (0 <= left < right <= width and 0 <= top < bottom <= height):
                raise ValueError(f"Panel outside Jan cell {cell_id}")
            for x in range(left, right):
                for y in range(top, bottom):
                    pos = x * height + y
                    red, green, blue = colors[pixels[pos]]
                    # The panel provides spatial identity. Chroma filters
                    # dark hardware and neutral reflections within the panel.
                    if pixels[pos] and red >= 72 and 13 <= red - green <= 112 and 6 <= green - blue <= 60:
                        light = (54 * red + 183 * green + 19 * blue) >> 8
                        mask[pos] = 16 - max(0, min(15, (light - 57 + 4) // 8))
        if not any(mask):
            raise ValueError(f"No tan fabric selected for Jan cell {cell_id}")
        yield width, height, pixels, bytes(mask), colors


def png(path, width, height, data):
    def chunk(tag, body):
        return struct.pack(">I", len(body)) + tag + body + struct.pack(">I", zlib.crc32(tag + body))

    rows = b"".join(b"\0" + data[y * width * 3:(y + 1) * width * 3] for y in range(height))
    path.write_bytes(b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">2I5B", width, height, 8, 2, 0, 0, 0))
                     + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def review_sheet(path, cells):
    scale = 3
    tile_w, tile_h = 216, 76
    cols = 3
    width = cols * tile_w * scale
    height = ((len(cells) + cols - 1) // cols) * tile_h * scale
    output = bytearray(bytes((30, 36, 46)) * (width * height))
    for i, (w, h, pixels, mask, palette) in enumerate(cells):
        start_x = (i % cols) * tile_w * scale
        start_y = (i // cols) * tile_h * scale
        for x in range(w):
            for y in range(h):
                idx = x * h + y
                if not pixels[idx]:
                    continue
                normal = palette[pixels[idx]]
                overlay = (15, 232 - mask[idx] * 13, 239) if mask[idx] else normal
                for panel, color in enumerate((normal, overlay)):
                    for row in range(scale):
                        pos = ((start_y + y * scale + row) * width + start_x + (x + panel * (w + 4)) * scale) * 3
                        output[pos:pos + scale * 3] = bytes(color) * scale
    png(path, width, height, output)


def mask_bytes(cells):
    return MAGIC + bytes.fromhex(JAN_SHA256) + struct.pack("<H", len(PANELS)) + b"".join(cell[3] for cell in cells)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pack", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True, help="Unused path for Jan-Ors.uniform")
    parser.add_argument("--review", type=Path, help="Unused directory for private coverage and overlay review")
    args = parser.parse_args()
    cells = list(cell_masks(args.pack))
    mask = mask_bytes(cells)
    with args.output.open("xb") as out:
        out.write(mask)
    if args.review:
        args.review.mkdir()
        for start in range(0, len(cells), 12):
            review_sheet(args.review / f"cells-{start + 1:02}.png", cells[start:start + 12])
        rows = [{"cell": i, "size": [w, h], "opaque_pixels": sum(bool(v) for v in pixels),
                 "uniform_shades": dict(sorted(Counter(v for v in shade if v).items()))}
                for i, (w, h, pixels, shade, _) in enumerate(cells, 1)]
        (args.review / "mask-audit.json").write_text(json.dumps({"pack_sha256": JAN_SHA256,
            "mask_sha256": sha256(mask).hexdigest(), "cells": rows}, indent=2) + "\n", encoding="utf-8")
    print(sha256(mask).hexdigest())


if __name__ == "__main__":
    main()
