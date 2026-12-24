"""Compile the reviewed Jan drafts to a separate, private TFEDIR1 avatar pack."""
import argparse
from dataclasses import dataclass
from functools import lru_cache
from hashlib import sha256
import json
from pathlib import Path

from directional_pack import MAGIC, MIRROR, NATIVE_VIEWS, PACK_CELL, PACK_ENTRY, PACK_HEADER, default_rotation, digest, write_artifacts
from directional_pk3 import png_pixels, read_base

ACTOR = b"JANCOOP.WAX"
DIRECTIONS = ("S", "SE", "E", "NE", "N", "NW", "W", "SW")
EXPERIMENTAL_SOURCE = "9b7da4339ad07f3cadb92c07575d5efd77105d3331a71cf9191ffe7069b76c23"


@dataclass(frozen=True)
class Pose:
    animation: str
    direction: str
    frame: int
    mirror: bool = False
    reason: str = ""

    @property
    def file(self):
        return f"sprites/{self.animation}/{self.direction}/{self.animation}_{self.direction}_{self.frame:02d}.png"


def directional_pose(animation, direction, frame):
    if animation == "walking":
        if direction in ("NE", "NW"):
            if frame % 2:
                return Pose(animation, "NW", 1, direction == "NE", "Short rear-diagonal cycle from a correctly facing stride")
            return Pose("standing", direction, 1, reason="Short rear-diagonal cycle, neutral pose between strides")
        if direction == "SE" and frame == 1:
            return Pose(animation, direction, 3, reason="First supplied pose is closer to profile")
    if (animation, direction, frame) == ("firing", "NE", 1):
        return Pose(animation, direction, 3, reason="Rear-right recovery supplies the no-flash aim pose")
    if (animation, direction, frame) == ("firing", "SW", 2):
        return Pose(animation, "SE", 2, True, "Mirrored front-right flash in place of a profile flash")
    if (animation, direction, frame) == ("damage", "NE", 2):
        return Pose(animation, "NW", 2, True, "Mirrored rear-left flinch in place of a profile flinch")
    return Pose(animation, direction, frame)


def corrected_cell(payload, pose, entry, nearest):
    width, height, left, top, rgba = png_pixels(payload)
    if [width, height] != entry["processed_size"] or [left, top] != entry["processed_pivot"]:
        raise ValueError(f"Draft dimensions or pivot does not match its inventory: {pose.file}")
    indexed = bytearray(nearest(tuple(rgba[pos:pos+3])) if rgba[pos+3] >= 128 else 0
                        for pos in range(0, len(rgba), 4))
    correction = []
    if (pose.animation, pose.direction, pose.frame) == ("walking", "SE", 4):
        # The detached three-pixel strip on the left edge belongs to the adjacent tile.
        for y in range(25, 28):
            indexed[y] = 0
        correction.append("Removed three isolated pixels at the left crop boundary")
    if pose.animation == "death":
        if pose.frame in (2, 3):
            cutoff, first_row, end_row = (16, 50, 56) if pose.frame == 2 else (19, 39, 46)
            # These rectangles contain the complete disconnected weapon and no body pixels.
            for x in range(cutoff):
                indexed[x*height + first_row:x*height + end_row] = bytes(end_row - first_row)
            correction.append("Removed the disconnected dropped gun")
        if pose.frame in (4, 5):
            # The old lowest-pixel anchor moves to the arm while the body is horizontal.
            # Place the root under the torso in the lying poses.
            left = 48 if pose.frame == 4 else 55
            correction.append(f"Placed horizontal-pose pivot under torso at x={left}")
    points = [divmod(offset, height) for offset, value in enumerate(indexed) if value]
    if not points:
        raise ValueError(f"Empty Jan pose after classification: {pose.file}")
    xs, ys = zip(*points)
    x0, x1, y0, y1 = min(xs), max(xs) + 1, min(ys), max(ys) + 1
    cells = b"".join(indexed[x*height + y0:x*height + y1] for x in range(x0, x1))
    size = x1 - x0, y1 - y0
    pivot = left - x0, top - y0
    return PACK_CELL.pack(*size, *pivot) + cells, size, pivot, correction


def build(review, archive, base_pack):
    inventory = review / "sprite-inventory.json"
    parsed = json.loads(inventory.read_text(encoding="utf-8"))
    if digest(archive) != EXPERIMENTAL_SOURCE or parsed["source_sha256"] != EXPERIMENTAL_SOURCE:
        raise ValueError("This mapping expects the supplied Jan review archive")
    if digest(base_pack) != parsed["pack"]["sha256"]:
        raise ValueError("Use the reference pack from the Jan review for matching palette colors")
    records = {entry["file"]: entry for entry in parsed["frames"]}
    if len(records) != 85:
        raise ValueError("Expected the complete 85-pose Jan draft inventory")
    palette, _, _, _ = read_base(base_pack)
    rgb = tuple(tuple(palette[i:i+3]) for i in range(0, len(palette), 3))

    @lru_cache(maxsize=65536)
    def nearest(color):
        return min(range(1, 256), key=lambda i: sum((first-second)**2 for first, second in zip(color, rgb[i])))

    payloads = {}
    ids = {}
    metadata = []
    packed = []
    cells = []
    rotation = [DIRECTIONS[default_rotation(view, reverse=True) - 1] for view in range(NATIVE_VIEWS)]
    # COMMANDO.WAX provides the existing world-space height and animation rate.
    # Only the two existing attacks are selected. Slot 6 never contains baked muzzle light.
    directional = [(0, frame, "walking", frame + 1) for frame in range(4)] + [
        (1, 0, "firing", 2), (5, 0, "standing", 1), (6, 0, "firing", 1),
        (12, 0, "damage", 1), (12, 1, "damage", 2)]
    shared = [(3, frame, "death", source) for frame, source in enumerate((1, 2, 3, 4, 4, 5, 5))]
    shared.append((4, 0, "death", 5))
    for state, frame, animation, index in sorted(directional + shared):
        views = [Pose("death", "S", index)] * NATIVE_VIEWS if animation == "death" else [
            directional_pose(animation, direction, index) for direction in rotation
        ]
        refs = []
        for pose in views:
            if pose.file not in payloads:
                source = (review / "normalized-review" / pose.file).read_bytes()
                cell, size, pivot, correction = corrected_cell(source, pose, records[pose.file], nearest)
                if cell not in ids:
                    cells.append(cell)
                    ids[cell] = len(cells)
                payloads[pose.file] = (ids[cell], {
                    "source": pose.file, "normalized_source_sha256": sha256(source).hexdigest(),
                    "size": size, "pivot": pivot, "corrections": correction})
            cell_id, _ = payloads[pose.file]
            refs.append(cell_id | (MIRROR if pose.mirror else 0))
        packed.append(PACK_ENTRY.pack(ACTOR, state, frame, *refs))
        metadata.append({"state": state, "frame": frame, "shared_all_views": animation == "death",
                         "views": [{"view": view, "direction": rotation[view], "ref": ref,
                                    "mirror": pose.mirror, "reason": pose.reason, **payloads[pose.file][1]}
                                   for view, (pose, ref) in enumerate(zip(views, refs))]})
    data = PACK_HEADER.pack(MAGIC, len(packed), len(cells)) + palette + b"".join(packed + cells)
    details = {
        "schema": 1,
        "format": "TFEDIR1",
        "purpose": "Private experimental Jan avatar for The Force Engine co-op",
        "redistribution": "Use locally. Supplied source terms do not establish redistribution permission.",
        "actor": ACTOR.decode("ascii"),
        "sha256": sha256(data).hexdigest(),
        "source_archive": {"name": archive.name, "sha256": digest(archive)},
        "draft_inventory_sha256": digest(inventory),
        "palette_reference": {"name": base_pack.name, "sha256": digest(base_pack)},
        "directional_frames": len(packed),
        "unique_cells": len(cells),
        "frames": metadata,
    }
    return data, details


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--review", type=Path, required=True, help="Existing v0.1.29 Jan audit directory")
    parser.add_argument("--archive", type=Path, required=True, help="Original private Jan review ZIP")
    parser.add_argument("--base-pack", type=Path, required=True, help="Approved Authentic Directions pack for its palette")
    parser.add_argument("--output", type=Path, required=True, help="New Jan-Ors.tfedir file")
    args = parser.parse_args()
    if args.output.suffix.lower() != ".tfedir":
        parser.error("Give a new .tfedir output path")
    data, provenance = build(args.review, args.archive, args.base_pack)
    write_artifacts(args.output, args.output.with_suffix(".provenance.json"), data, provenance)
    print(f"{args.output} | {provenance['directional_frames']} mapped frames, {provenance['unique_cells']} indexed cells")
    print(provenance["sha256"])


if __name__ == "__main__":
    main()

