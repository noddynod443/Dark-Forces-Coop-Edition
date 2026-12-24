"""Build and document per-cell Classic and HD uniform sidecars."""
import argparse
from collections import Counter
from hashlib import sha256
import json
from pathlib import Path
import struct

from compile_cumulative_artwork import MASKS, input_path
from directional_pack import PACK_HEADER, PACK_ENTRY, PACK_CELL
from directional_pk3 import png_pixels
from revise_cumulative_artwork import (
    MAPPING_SHA256, SOURCE_MANIFEST_SHA256, disk_hash, rgba_png, write_json,
)


MAGIC = b"TFEUNIF1"
CHARACTERS = {"KYLE.WAX", "REBEL.WAX", "JANCOOP.WAX"}
PACKS = (("classic", "Coop-Avatar-Directions"), ("hd", "HD-Directions"))

# Normalized x/y bounds around the folded fabric on each low view. The
# side-on head, forward hands and blaster are outside these panels.
JAN_LOW = {
    "E": ((30, 22, 63, 66),),
    "NE": ((31, 24, 64, 55),),
    "N": ((23, 22, 77, 52),),
    "NW": ((36, 24, 69, 55),),
    "W": ((37, 22, 70, 66),),
    "S": ((22, 26, 42, 61), (58, 26, 78, 61)),
    "SE": ((28, 24, 58, 63),),
    "SW": ((42, 24, 72, 63),),
}


def coordinates(pixels, width, height):
    """Yield visible x/y bounds of top-down RGBA pixels."""
    coords = [(index % width, index // width) for index, a in enumerate(pixels[3::4]) if a >= 128]
    xs, ys = zip(*coords)
    return min(xs), min(ys), max(xs) + 1, max(ys) + 1


def read_columns(path, source=None, expected=None):
    data = path.read_bytes()
    if source is not None and (not path.resolve().is_relative_to(source) or sha256(data).hexdigest() != expected):
        raise ValueError(f"Art source differs from the verified manifest: {path}")
    width, height, _, _, columns = png_pixels(data)
    return width, height, columns


def extract(columns, orig_height, x, y, width, height):
    return b"".join(columns[(px * orig_height + py) * 4:(px * orig_height + py + 1) * 4]
                    for py in range(y, y + height) for px in range(x, x + width))


def component_filter(mask, width, height, minimum):
    """Reject isolated chromatic specks outside the visible material."""
    seeds = {i for i, value in enumerate(mask) if value}
    for seed in tuple(seeds):
        if seed not in seeds:
            continue
        seeds.remove(seed)
        component = [seed]
        for current in component:
            cursor = current % width
            for neighbor in (current - width, current + width, current - 1 if cursor else -1,
                             current + 1 if cursor + 1 < width else -1):
                if neighbor in seeds:
                    seeds.remove(neighbor)
                    component.append(neighbor)
        if len(component) < minimum:
            for index in component:
                mask[index] = 0


def jan_panels(relative):
    state = relative.parts[2]
    view = relative.stem.rsplit("_", 1)[-1]
    if state.startswith("crouch_"):
        return JAN_LOW[view]
    if state in ("death_a3", "corpse"):
        # These four shapes follow the actual falling sequence, where the
        # ground/weapon side and the face move away from the shoulder panel.
        if state == "corpse":
            return ((34, 27, 44, 60),)
        frame = int(relative.stem[1:3])
        if frame in (0, 1):
            return ((28, 26, 69, 50),)
        if frame == 2:
            return ((22, 27, 45, 43), (24, 46, 46, 55))
        if frame == 3:
            return ((33, 28, 43, 60),)
        if frame == 4:
            return ((32, 34, 42, 64),)
        return ((34, 27, 44, 60),)
    # These rear views show an equipment pack over the upper torso.
    # Colour the separate jacket hem beneath it, leaving straps and pockets.
    if view == "N":
        return ((26, 48, 74, 56),)
    if view == "NE":
        return ((20, 46, 69, 55),)
    if view == "NW":
        return ((31, 46, 80, 55),)
    if view == "E":
        return ((29, 24, 57, 51),)
    if view == "W":
        return ((43, 24, 71, 51),)
    if view == "SE":
        return ((27, 23, 68, 43), (23, 44, 69, 54))
    if view == "SW":
        return ((32, 23, 73, 43), (31, 44, 77, 54))
    return ((24, 23, 76, 40), (29, 43, 71, 54))


def prepare_mask(relative, actor, pixels, candidate, width, height, hd):
    mask = bytearray(width * height)
    x0, y0, x1, y1 = coordinates(pixels, width, height)
    panels = jan_panels(relative) if actor == "JANCOOP.WAX" else ()
    for index, (red, green, blue, alpha) in enumerate(struct.iter_unpack("4B", pixels)):
        if alpha < 128:
            continue
        if actor == "JANCOOP.WAX":
            x = (index % width - x0) * 100 // (x1 - x0)
            y = (index // width - y0) * 100 // (y1 - y0)
            if not any(l <= x < r and t <= y < b for l, t, r, b in panels):
                continue
            # Gold/tan fabric without orange flesh, muzzle glow or black
            # equipment. The panel gates exclude head, hair and lower limbs.
            fabric = (red >= 67 and green >= 43 and 9 <= red - green <= 61
                      and 11 <= green - blue <= 105 and green * 100 >= red * 63 and blue * 100 <= green * 82)
        else:
            fabric = (candidate is not None and candidate[4 * index] >= 128
                      and green >= 33 and 100 * green >= 94 * red and 100 * green >= 120 * blue
                      and green - blue >= 9)
        if fabric:
            luma = (54 * red + 183 * green + 19 * blue) >> 8
            mask[index] = 1 if hd else 16 - max(0, min(15, (luma - 57 + 4) // 8))
    component_filter(mask, width, height, 5 if hd else 2)
    return bytes(mask)


def staged_cell(relative, view, kind, dimensions, source, prior, overlay, checked):
    width, height, left, top = dimensions
    new_root = overlay / "corrected_sources"
    old_root = prior / "corrected_sources"
    corrected = next((root for root in (new_root, old_root) if (root / relative).is_file()), None)
    if corrected:
        color_source = corrected / relative
        x = y = 0
    else:
        color_source = source / relative
        x, y = view["left"] - left, view["top"] - top
    ow, oh, columns = read_columns(color_source, source if corrected is None else None, checked[str(relative)])
    if not (0 <= x <= ow - width and 0 <= y <= oh - height):
        raise ValueError(f"Recorded {kind} crop does not match {relative}")
    pixels = extract(columns, oh, x, y, width, height)
    if kind == "hd" and not corrected:
        native = bytearray(len(pixels))
        for offset in range(0, len(pixels), 4):
            if pixels[offset + 3] >= 128:
                native[offset:offset + 4] = pixels[offset:offset + 3] + b"\xff"
        pixels = bytes(native)
    candidate_name = MASKS + str(relative)
    candidate = None
    if candidate_name in checked:
        mask_source = (corrected / candidate_name) if corrected else (source / candidate_name)
        mw, mh, mask_columns = read_columns(mask_source, source if corrected is None else None, checked[candidate_name])
        if (mw, mh) != (ow, oh):
            raise ValueError(f"Mask crop differs from the associated frame: {candidate_name}")
        candidate = extract(mask_columns, oh, x, y, width, height)
    return pixels, candidate


def process(kind, stem, specs, source, prior, overlay, checksums, output):
    pack = (overlay / f"{stem}.tfedir").read_bytes()
    hd = kind == "hd"
    _, entries, cells = PACK_HEADER.unpack_from(pack)
    if entries != len(specs):
        raise ValueError("Map and pack entry counts differ")
    cursor = PACK_HEADER.size + (0 if hd else 768)
    views = {}
    for spec in specs:
        name, animation, frame, *references = PACK_ENTRY.unpack_from(pack, cursor)
        cursor += PACK_ENTRY.size
        actor = name.rstrip(b"\0").decode("ascii")
        if (actor, animation, frame) != (spec["actor"], spec["animation"], spec["frame"]):
            raise ValueError("Pack entries differ from audited mappings")
        for ref, view in zip(references, spec["views"]):
            if ref:
                views.setdefault(ref & 0x7fff, (actor, view))

    pack_digest = sha256(pack).digest()
    body = bytearray(MAGIC + pack_digest + struct.pack("<H", cells))
    records = []
    for cell in range(1, cells + 1):
        dims = PACK_CELL.unpack_from(pack, cursor)
        w, h, _, _ = dims
        cursor += PACK_CELL.size
        step = 4 if hd else 1
        native = pack[cursor:cursor + w * h * step]
        cursor += len(native)
        actor, view = views[cell]
        relative = input_path(view["image"])
        if actor not in CHARACTERS:
            body.append(0)
            continue
        pixels, candidate = staged_cell(relative, view, kind, dims, source, prior, overlay, checksums)
        if hd and native != pixels:
            raise ValueError(f"HD pixels and adjusted source differ for {relative}")
        mask = prepare_mask(relative, actor, pixels, candidate, w, h, hd)
        # TFEDIR1 uses indexed columns, while TFEDIRH and the compiler use rows.
        raw = mask if hd else bytes(mask[y * w + x] for x in range(w) for y in range(h))
        if any(shade and native[i * step + step - 1] == 0 for i, shade in enumerate(raw)):
            raise ValueError(f"Clothing mask escaped the sprite for {relative}")
        count = sum(bool(pixel) for pixel in raw)
        body.append(bool(count))
        if count:
            body.extend(raw)
        records.append({"cell": cell, "actor": actor, "source": str(relative),
                        "pixels": count, "supplied_mask": candidate is not None,
                        "approved": bool(count), "method": "pose fabric panels" if actor == "JANCOOP.WAX" else "refined supplied mask"})
        if count:
            target = output / "review" / relative
            target.parent.mkdir(parents=True, exist_ok=True)
            painted = bytearray(pixels)
            for index, shade in enumerate(mask):
                if shade:
                    painted[index * 4:index * 4 + 3] = b"\xd8\x43\xfa"
            target.write_bytes(rgba_png(w, h, painted))
    if cursor != len(pack):
        raise ValueError(f"Unexpected trailing data in {stem}")
    path = output / f"{stem}.uniform"
    path.write_bytes(body)
    return {"sha256": sha256(body).hexdigest(), "pack_sha256": pack_digest.hex(),
            "coverage": dict(Counter(row["actor"] for row in records if row["approved"])), "cells": records}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    for name in ("source", "baseline", "prior", "overlay", "output"):
        parser.add_argument(name, type=Path)
    args = parser.parse_args()
    source, baseline, prior, overlay = (getattr(args, name).resolve(strict=True) for name in ("source", "baseline", "prior", "overlay"))
    output = args.output.resolve()
    if any(output.is_relative_to(path) for path in (source, baseline, prior, overlay)):
        parser.error("Choose a separate unused output directory")
    if disk_hash(source / "SHA256SUMS.json") != SOURCE_MANIFEST_SHA256 or disk_hash(baseline / "artwork-mapping.json") != MAPPING_SHA256:
        parser.error("Use verified cumulative source and mapping")
    checksums = json.loads((source / "SHA256SUMS.json").read_bytes())
    specs = json.loads((baseline / "artwork-mapping.json").read_bytes())
    output.mkdir()
    result = {kind: process(kind, stem, specs[kind], source, prior, overlay, checksums, output) for kind, stem in PACKS}
    mapped = {row["source"] for group in result.values() for row in group["cells"]}
    unused = sorted(name[len(MASKS):] for name in checksums if name.startswith(MASKS) and name.endswith(".png")
                    and name[len(MASKS):] not in mapped)
    result["supplied_masks_outside_runtime_mapping"] = unused
    write_json(output / "uniform-coverage.json", result)
    print(json.dumps({kind: {k: v for k, v in data.items() if k != "cells"} for kind, data in result.items() if kind in ("classic", "hd")}))


if __name__ == "__main__":
    main()
