
"""Compile local RGBA directional sprites for the native 2x TFE sprite atlas."""

import argparse
from hashlib import sha256
import json
from pathlib import Path
from struct import error as StructError
from zlib import error as ZlibError

from directional_pack import MAX_CELLS, MAX_ENTRIES, MIRROR, NATIVE_ACTOR, NATIVE_VIEWS, PACK_CELL, PACK_ENTRY, PACK_HEADER

from directional_pk3 import png_pixels


HD_MAGIC = b"TFEDIRH\0"
HD_MAX_BYTES = 32 * 1024 * 1024


def compile_pack(manifest, *, trim_alpha=False):
    entries = json.loads(manifest.read_text(encoding="utf-8-sig"))["entries"]
    return compile_entries(entries, manifest.parent.resolve(), trim_alpha=trim_alpha)


def alpha_crop(width, height, columns):
    """Return even bounds around every pixel retained by the HD renderer."""
    visible = [divmod(i, height) for i, alpha in enumerate(columns[3::4]) if alpha >= 128]
    if not visible:
        raise ValueError("Image is transparent")
    xs, ys = zip(*visible)
    left, right = min(xs), max(xs) + 1
    top, bottom = min(ys), max(ys) + 1
    if (right - left) % 2:
        if right < width:
            right += 1
        else:
            left -= 1
    if (bottom - top) % 2:
        if bottom < height:
            bottom += 1
        else:
            top -= 1
    return left, top, right, bottom


def compile_entries(entries, directory, *, trim_alpha=False):
    if not isinstance(entries, list) or not 0 < len(entries) <= MAX_ENTRIES:
        raise ValueError("Expected between 1 and 512 mapping entries")

    mappings = []
    cells = {}
    key_set = set()
    byte_count = PACK_HEADER.size + len(entries) * PACK_ENTRY.size
    for entry in entries:
        actor, animation, frame = entry["actor"], entry["animation"], entry["frame"]
        if not NATIVE_ACTOR.fullmatch(actor) or any(type(value) is not int or not 0 <= value < 32
                                                   for value in (animation, frame)):
            raise ValueError(f"Invalid mapping {actor!r} {animation!r} {frame!r}")
        key = (actor, animation, frame)
        if key in key_set:
            raise ValueError(f"Duplicate mapping {key}")
        key_set.add(key)
        views = entry["views"]
        if not isinstance(views, list) or len(views) != NATIVE_VIEWS or not any(views):
            raise ValueError(f"{key} needs 32 view entries, with at least one supplied image")

        refs = []
        for view in views:
            if view is None:
                refs.append(0)
                continue
            path = (directory / view["image"]).resolve(strict=True)
            if not path.is_relative_to(directory):
                raise ValueError(f"PNG input must be below the manifest directory: {path}")
            left, top = view["left"], view["top"]
            if any(type(anchor) is not int or abs(anchor) > 2048 for anchor in (left, top)):
                raise ValueError(f"Invalid HD pivot for {path}")
            mirror = view.get("mirror", False)
            if type(mirror) is not bool:
                raise ValueError(f"Invalid mirror flag for {path}")
            cell_key = (path, left, top)
            if cell_key not in cells:
                if len(cells) >= MAX_CELLS:
                    raise ValueError("The HD pack exceeds 2048 cells")
                if path.stat().st_size > 8 * 1024 * 1024:
                    raise ValueError(f"PNG exceeds 8 MiB: {path}")
                width, height, _, _, columns = png_pixels(path.read_bytes())
                if width > 576 or height > 512 or width % 2 or height % 2:
                    raise ValueError(f"Expected an even-sized PNG within 576 by 512 pixels: {path}")
                x0, y0, x1, y1 = alpha_crop(width, height, columns) if trim_alpha else (0, 0, width, height)
                cropped_width, cropped_height = x1 - x0, y1 - y0
                rgba = bytearray(4 * cropped_width * cropped_height)
                opaque = False
                for y in range(y0, y1):
                    for x in range(x0, x1):
                        source = 4 * (x * height + y)
                        target = 4 * ((y - y0) * cropped_width + x - x0)
                        # Native WXX treats partial alpha as emissive.
                        if columns[source + 3] >= 128:
                            rgba[target:target + 3] = columns[source:source + 3]
                            rgba[target + 3] = 255
                            opaque = True
                if not opaque:
                    raise ValueError(f"Image is transparent: {path}")
                cell = PACK_CELL.pack(cropped_width, cropped_height, left - x0, top - y0) + rgba
                byte_count += len(cell)
                if byte_count > HD_MAX_BYTES:
                    raise ValueError("The HD pack exceeds 32 MiB")
                cells[cell_key] = (len(cells) + 1, cell)
            refs.append(cells[cell_key][0] | (MIRROR if mirror else 0))
        mappings.append(PACK_ENTRY.pack(actor.encode("ascii"), animation, frame, *refs))

    return b"".join([PACK_HEADER.pack(HD_MAGIC, len(mappings), len(cells)), *mappings,
                     *(cell for _, cell in cells.values())])


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("manifest", type=Path, help="Local JSON mapping and PNG pivots")
    parser.add_argument("output", type=Path, help="Path to a new HD-Directions.tfedir")
    parser.add_argument("--trim-alpha", action="store_true", help="Trim transparent borders and preserve pivots")
    args = parser.parse_args()
    try:
        payload = compile_pack(args.manifest.resolve(strict=True), trim_alpha=args.trim_alpha)
        with args.output.open("xb") as output:
            output.write(payload)
    except (OSError, KeyError, TypeError, ValueError, StructError, ZlibError) as error:
        parser.exit(1, f"{error}\n")
    print(f"{args.output.resolve()}\nSHA-256 {sha256(payload).hexdigest()}")


if __name__ == "__main__":
    main()

