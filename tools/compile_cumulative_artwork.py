"""Audit the v0.1.35 supplied artwork and compile private TFE directional packs."""

import argparse
from collections import Counter
from functools import lru_cache
from hashlib import file_digest, sha256
import json
from pathlib import Path, PurePosixPath
from struct import error as StructError
from tempfile import TemporaryDirectory
from zipfile import BadZipFile, ZipFile
from zlib import error as ZlibError

from compile_hd_directional_pack import compile_entries
from directional_pack import MAGIC, NATIVE_VIEWS, PACK_CELL, PACK_ENTRY, PACK_HEADER
from directional_pk3 import png_pixels, read_base


ARCHIVE_SHA256 = "7dcf441626ae91c18673319bf1ba19eb8ae9bdb4c94795c0408ba8e1683cd1f1"
CHECKSUMS = "SHA256SUMS.json"
CLASSIC = "01_Classic_Player_Crouch"
SPRITE_GROUPS = (
    CLASSIC, "02_HD_Enemy_Directional_Firing", "03_HD_Imperial_Crouch",
    "04_HD_Kyle_Katarn", "05_HD_Rebel_Fleet_Trooper", "06_HD_Jan_Ors",
)
MASKS = "07_Uniform_Masks/"
VIEWS = {
    "S": [0, 1, 30, 31], "SE": [26, 27, 28, 29], "E": [22, 23, 24, 25],
    "NE": [18, 19, 20, 21], "N": [14, 15, 16, 17], "NW": [10, 11, 12, 13],
    "W": [6, 7, 8, 9], "SW": [2, 3, 4, 5], "SHARED": list(range(NATIVE_VIEWS)),
}
CROUCH = {"crouch_idle": 24, "crouch_crawl": 25, "crouch_aim": 26, "crouch_discharge": 27}
STANDING = {
    "standing": 5, "movement": 0, "standing_aim": 6, "actual_shot": 1,
    "attack_recovery": 28, "damage": 2, "death_a3": 3, "corpse": 4,
}
ENEMY_ATTACK = {
    "STORMFIN.WAX": {
        "attack_aim_candidate": [(1, 0)], "attack_discharge_candidate": [(1, 1)],
        "attack_recovery_candidate": [(28, 0)],
    },
    "OFFCFIN.WAX": {
        "attack_aim_candidate": [(1, 0), (6, 0)], "attack_discharge_candidate": [(1, 1)],
        "attack_recovery_candidate": [(28, 0)],
    },
    "COMMANDO.WAX": {
        "attack_aim_candidate": [(6, 0)], "attack_discharge_candidate": [(1, 0)],
        "attack_recovery_candidate": [(28, 0)],
    },
    "REEYEES.WAX": {
        "throw_windup_candidate": [(1, 0)], "throw_release_candidate": [(1, 1)],
        "throw_recovery_candidate": [],
    },
    "BOSSK.WAX": {
        "attack_aim_candidate": [(1, 0), (1, 1)], "attack_discharge_candidate": [(6, 0)],
        "attack_recovery_candidate": [(6, 1)],
    },
    "PHASE2.WAX": {
        "attack_aim_candidate": [(1, 0), (1, 1), (1, 2)], "attack_discharge_candidate": [],
        "attack_recovery_candidate": [],
    },
    "PHASE3X.WAX": {
        "attack_aim_candidate": [(1, 0), (1, 1)], "attack_discharge_candidate": [],
        "attack_recovery_candidate": [],
    },
}


def disk_hash(path):
    with path.open("rb") as source:
        return file_digest(source, "sha256").hexdigest()


def input_path(path):
    normalized = PurePosixPath(path)
    if (str(normalized) != path or normalized.is_absolute() or ".." in normalized.parts
            or "\\" in path or ":" in path or any(part.endswith((".", " ")) for part in normalized.parts)):
        raise ValueError(f"Unsafe artwork path: {path}")
    return normalized


def verify_archive(archive, source, extract):
    archive_hash = disk_hash(archive)
    if archive_hash != ARCHIVE_SHA256:
        raise ValueError(f"Unexpected cumulative artwork archive SHA-256: {archive_hash}")
    with ZipFile(archive) as package:
        checksums_data = package.read(CHECKSUMS)
        checksums = json.loads(checksums_data)
        items = package.infolist()
        names = {item.filename for item in items}
        if (len(names) != len(items) or len({name.casefold() for name in names}) != len(names)
                or names != {*checksums, CHECKSUMS} or len(checksums) != 1489):
            raise ValueError("Archive member inventory does not match the checksum list")
        for item in items:
            path = input_path(item.filename)
            target = source.joinpath(*path.parts)
            if item.is_dir() or item.file_size > 32 * 1024 * 1024:
                raise ValueError(f"Unexpected archive member size: {path}")
            data = package.read(item)
            if item.filename != CHECKSUMS and sha256(data).hexdigest() != checksums[item.filename]:
                raise ValueError(f"Archive checksum mismatch: {path}")
            if extract:
                target.parent.mkdir(parents=True, exist_ok=True)
                target.write_bytes(data)
            elif not target.resolve().is_relative_to(source) or target.read_bytes() != data:
                raise ValueError(f"Local extracted file differs from the archive: {path}")
    return checksums


def frame_bindings(actor, state, index):
    if state in CROUCH:
        return [(CROUCH[state], index)], None
    if actor == "KYLE.WAX" and state == "death_a3":
        if index >= 6:
            return [], "Alternate fall restarts after the settled f05; retain as reference"
        if index == 5:
            return [(3, 5), (3, 6), (4, 0)], None
    if state == "movement" and actor in ("REBEL.WAX", "JANCOOP.WAX") and index < 3:
        return [(0, index), (0, index + 4)], None
    if state == "damage" and index == 1:
        return [(2, frame) for frame in range(1, 7)], None
    if state in STANDING:
        return [(STANDING[state], index)], None
    if state == "unflashed_aim_recovery":
        return [(6, 0), (28, 0)], None
    if actor == "PHASE3X.WAX" and state == "shoulder_housing_a11_candidate":
        closing = [(12, 2 - index)] if index < 3 else []
        return [(11, index), *closing], None

    bindings = ENEMY_ATTACK[actor][state]
    if bindings:
        return bindings, None
    if actor == "REEYEES.WAX":
        return [], "Native grenade does not have an attack-end animation; A7/A8 are melee"
    return [], "Native attack intervals do not identify an unambiguous shot or recovery across weapons"


def validate_mask(source, frame, checksums, sprite_alpha):
    path = MASKS + frame["path"]
    if path not in checksums:
        return None
    mask_meta = frame.get("uniform_mask", {})
    if mask_meta and (mask_meta["path"] != path or mask_meta["sha256"] != checksums[path]):
        raise ValueError(f"Mask manifest checksum mismatch: {path}")
    width, height, _, _, mask_pixels = png_pixels((source / path).read_bytes())
    if [width, height] != frame["dimensions_px"]:
        raise ValueError(f"Mask canvas does not match art: {path}")
    grays = mask_pixels[::4]
    if (set(grays) - {0, 255} or mask_pixels[1::4] != grays or mask_pixels[2::4] != grays
            or set(mask_pixels[3::4]) != {255}):
        raise ValueError(f"Expected an opaque black-and-white mask: {path}")
    selected = grays.count(255)
    outside = sum(mask == 255 and alpha < 128 for mask, alpha in zip(grays, sprite_alpha))
    return {
        "path": path, "selected_pixels": selected, "outside_sprite": outside,
        "declared_selected_pixels": mask_meta.get("selected_opaque_pixels"),
        "runtime_approved": False,
    }


def map_sources(source, checksums):
    frames = {}
    packs = {"classic": {}, "hd": {}}
    withheld = {}
    masks = []
    frame_audit = []
    for manifest in sorted((source / "09_Manifests").glob("*.json")):
        if manifest.relative_to(source).as_posix() not in checksums:
            continue
        document = json.loads(manifest.read_bytes())
        if not isinstance(document, dict) or not isinstance(document.get("frames"), list):
            continue
        actor = document.get("runtime_mapping_key") or document["native_actor"]
        for frame in document["frames"]:
            path = frame["path"]
            group = input_path(path).parts[0]
            if path in frames or group not in SPRITE_GROUPS or checksums.get(path) != frame["sha256"]:
                raise ValueError(f"Untracked or conflicting artwork frame: {path}")
            frames[path] = frame
            native_views = VIEWS[frame["direction"].upper()]
            if native_views != frame["native_views"]:
                raise ValueError(f"Unexpected direction order: {path}")
            width, height, _, _, pixels = png_pixels((source / path).read_bytes())
            if [width, height] != frame["dimensions_px"]:
                raise ValueError(f"PNG canvas changed: {path}")
            pivot = frame.get("pivot_px", frame.get("provisional_pivot_px"))
            left, top = pivot
            if any(type(anchor) is not int or abs(anchor) > 2048 for anchor in (left, top)):
                raise ValueError(f"Invalid ground pivot: {path}")
            alpha = pixels[3::4]
            visible = [divmod(i, height) for i, value in enumerate(alpha) if value >= 128]
            if not visible:
                raise ValueError(f"Source has no opaque pixels: {path}")
            xs, ys = zip(*visible)
            bounds = [min(xs), min(ys), max(xs) + 1, max(ys) + 1]
            frame_audit.append({
                "path": path, "sha256": frame["sha256"], "dimensions": [width, height], "pivot": pivot,
                "opaque_bounds": bounds, "declared_opaque_bounds": frame.get("opaque_bbox_xyxy_exclusive"),
                "opaque_pixels": len(visible), "partial_alpha_pixels": len(alpha) - alpha.count(0) - alpha.count(255),
                "pixels_above_pivot": top - bounds[1],
            })
            if mask := validate_mask(source, frame, checksums, alpha):
                masks.append(mask)
            bindings, reason = frame_bindings(actor, frame["animation_state"], frame["frame_index"])
            if reason:
                withheld[path] = reason
                continue
            entries = packs["classic" if group == CLASSIC else "hd"]
            for animation, number in bindings:
                views = entries.setdefault((actor, animation, number), [None] * NATIVE_VIEWS)
                for view in native_views:
                    if views[view] is not None:
                        raise ValueError(f"Overlapping {actor} A{animation} f{number} view {view}")
                    # Directional PNGs already bake any authored mirror into their pixels.
                    views[view] = {"image": path, "left": left, "top": top}
    expected = {
        path for path in checksums if path.endswith(".png") and input_path(path).parts[0] in SPRITE_GROUPS
    }
    expected_masks = {path for path in checksums if path.startswith(MASKS) and path.endswith(".png")}
    if (frames.keys() != expected or len(frames) != 931 or len(masks) != 383
            or {mask["path"] for mask in masks} != expected_masks):
        raise ValueError("Supplied frames or masks were omitted from the audit")
    qa = json.loads((source / "09_Manifests/final_qa_corrections.json").read_bytes())
    for correction in qa:
        if frames[correction["path"]]["sha256"] != correction["after_sha256"]:
            raise ValueError(f"Superseded (pre-QA) image: {correction['path']}")
    return packs, frames, frame_audit, withheld, masks, qa


def classic_pack(source, entries, base_pack):
    palette, _, _, _ = read_base(base_pack)
    colors = tuple(zip(palette[0::3], palette[1::3], palette[2::3]))

    @lru_cache(maxsize=65536)
    def nearest(rgb):
        r, g, b = rgb
        return min(range(1, 256), key=lambda i:
                   (r - colors[i][0]) ** 2 + (g - colors[i][1]) ** 2 + (b - colors[i][2]) ** 2)

    mappings, cell_ids, cells = [], {}, []
    for entry in entries:
        refs = []
        for view in entry["views"]:
            if view is None:
                refs.append(0)
                continue
            image = view["image"]
            if image not in cell_ids:
                width, height, _, _, rgba = png_pixels((source / image).read_bytes())
                if not (0 < width <= 256 and 0 < height <= 256 and any(alpha >= 128 for alpha in rgba[3::4])):
                    raise ValueError(f"Invalid indexed cell: {image}")
                indexed = bytes(nearest(tuple(rgba[i:i + 3])) if rgba[i + 3] >= 128 else 0
                                for i in range(0, len(rgba), 4))
                cells.append(PACK_CELL.pack(width, height, view["left"], view["top"]) + indexed)
                cell_ids[image] = len(cells)
            refs.append(cell_ids[image])
        mappings.append(PACK_ENTRY.pack(entry["actor"].encode("ascii"), entry["animation"], entry["frame"], *refs))
    return b"".join([PACK_HEADER.pack(MAGIC, len(mappings), len(cells)), palette, *mappings, *cells])


def write_json(path, value):
    path.write_text(json.dumps(value, indent=2) + "\n", encoding="utf-8", newline="\n")


def compile_artwork(archive, source, base_pack, output, extract):
    checksums = verify_archive(archive, source, extract)
    packs, frames, frame_audit, withheld, masks, qa = map_sources(source, checksums)
    mappings = {
        kind: [{"actor": actor, "animation": animation, "frame": frame, "views": views}
               for (actor, animation, frame), views in sorted(entries.items())]
        for kind, entries in packs.items()
    }
    classic = classic_pack(source, mappings["classic"], base_pack)
    hd = compile_entries(mappings["hd"], source, trim_alpha=True)
    provenance = {
        "author_supplied_archive": archive.name,
        "archive_sha256": ARCHIVE_SHA256,
        "base_classic_pack_sha256": disk_hash(base_pack),
        "credits": "Original Dark Forces by LucasArts. Supplemental artwork supplied for this private review. "
                   "Several source sheets were edited or derived from supplied local sprite references. "
                   "Consult the author-supplied README, manifests and provenance before any sharing.",
        "distribution": "Local private use only. No redistribution permission established for this package.",
    }
    output.mkdir()
    report = {
        **provenance,
        "verified_archive_members": len(checksums),
        "authored_frames_by_directory": dict(sorted(Counter(path.split("/")[0] for path in frames).items())),
        "source_frame_audit": frame_audit,
        "duplicate_source_png_hashes": {key: count for key, count in
                                        Counter(frame["sha256"] for frame in frames.values()).items() if count > 1},
        "withheld_frames": dict(sorted(withheld.items())),
        "verified_final_qa_corrections": [correction["path"] for correction in qa],
        "masks": {
            "count": len(masks),
            "runtime_approved": 0,
            "notice": "Candidate color gates are incomplete and can select equipment or skin.",
            "audited": masks,
        },
        "packs": {},
    }
    for filename, data, kind in (
        ("Coop-Avatar-Directions.tfedir", classic, "classic"), ("HD-Directions.tfedir", hd, "hd"),
    ):
        _, entries, cells = PACK_HEADER.unpack_from(data)
        missing_views = sum(entry["views"].count(None) for entry in mappings[kind])
        stats = {"sha256": sha256(data).hexdigest(), "bytes": len(data), "entries": entries,
                 "cells": cells, "native_fallback_views": missing_views}
        (output / filename).write_bytes(data)
        write_json(output / f"{Path(filename).stem}.provenance.json", {**provenance, **stats})
        report["packs"][filename] = stats
    write_json(output / "artwork-mapping.json", mappings)
    write_json(output / "artwork-verification.json", report)
    print(json.dumps(report["packs"], indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("archive", type=Path, help="The user-supplied cumulative artwork ZIP")
    parser.add_argument("base_pack", type=Path, help="An accepted local Authentic-Directions.tfedir for its palette")
    parser.add_argument("output", type=Path, help="A new directory for privately compiled packs")
    parser.add_argument("--extracted", type=Path, help="Reuse an existing verified extraction")
    args = parser.parse_args()
    try:
        output = args.output.resolve()
        if output.exists():
            raise ValueError(f"Output already exists: {output}")
        archive = args.archive.resolve(strict=True)
        base_pack = args.base_pack.resolve(strict=True)
        if args.extracted:
            source = args.extracted.resolve(strict=True)
            if output.is_relative_to(source):
                raise ValueError("Output must be separate from the extracted artwork")
            compile_artwork(archive, source, base_pack, output, False)
        else:
            with TemporaryDirectory(prefix="artwork-intake-", dir=output.parent) as source:
                compile_artwork(archive, Path(source), base_pack, output, True)
    except (OSError, ValueError, KeyError, TypeError, BadZipFile, StructError, ZlibError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
