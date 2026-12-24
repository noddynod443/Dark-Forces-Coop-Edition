"""Compile authorized local Doom sprite rotations into a TFE directional resource pack."""

import argparse
from dataclasses import dataclass
from hashlib import file_digest, sha256
import json
from pathlib import Path
import re
import struct
import sys


MAGIC = b"TFEDIR1\0"
NATIVE_VIEWS = 32
MAX_ENTRIES = 512
MAX_CELLS = 2048
MAX_CELL_DIMENSION = 256
MAX_PACK_SIZE = 16 * 1024 * 1024
FRAME_KEY = r"[A-Z0-9_]{4}[A-Z\[\\\]]"
SPRITE_NAME = re.compile(fr"({FRAME_KEY})([0-8])(?:([A-Z\[\\\]])([1-8]))?")
NATIVE_ACTOR = re.compile(r"[A-Z0-9_-]{1,11}\.WAX")
SPRITE_BOUNDARY = re.compile(r"S(?:S|[0-9]+)?_(START|END)")
PATCH_HEADER = struct.Struct("<hhhh")
PACK_HEADER = struct.Struct("<8sHH")
PACK_ENTRY = struct.Struct("<16sBB32H")
PACK_CELL = struct.Struct("<HHhh")
MIRROR = 0x8000


@dataclass(frozen=True)
class Patch:
    width: int
    height: int
    left: int
    top: int
    columns: bytes
    opaque: bytes


class Wad:
    def __init__(self, path):
        self.path = path
        size = path.stat().st_size
        with path.open("rb") as stream:
            header = stream.read(12)
            if len(header) != 12:
                raise ValueError(f"Truncated WAD header in {path.name}")
            signature, count, directory = struct.unpack("<4sII", header)
            if signature not in (b"IWAD", b"PWAD") or not 12 <= directory <= size or count > (size - directory) // 16:
                raise ValueError(f"Invalid WAD directory in {path.name}")
            if count > 1_000_000:
                raise ValueError(f"WAD directory exceeds one million entries in {path.name}")
            stream.seek(directory)
            table = stream.read(16 * count)
            if len(table) != 16 * count:
                raise ValueError(f"Truncated WAD directory in {path.name}")
        self.entries = []
        for offset, length, raw_name in struct.iter_unpack("<II8s", table):
            if offset > size or length > size - offset or (length and offset < 12):
                raise ValueError(f"Invalid WAD lump in {path.name}")
            label = raw_name.rstrip(b"\0").decode("ascii", errors="replace").upper()
            self.entries.append((label, offset, length))

    def read(self, entry, limit):
        name, offset, length = entry
        if length > limit:
            raise ValueError(f"{name} exceeds the supported lump size")
        with self.path.open("rb") as stream:
            stream.seek(offset)
            data = stream.read(length)
        if len(data) != length:
            raise ValueError(f"Truncated WAD lump {name}")
        return data

    def palette(self):
        entry = next((entry for entry in reversed(self.entries) if entry[0] == "PLAYPAL"), None)
        if not entry:
            raise ValueError(f"{self.path.name} lacks PLAYPAL. Supply a matching --palette-wad")
        data = self.read(entry, 256 * 3 * 64)
        if len(data) < 768 or len(data) % 768:
            raise ValueError("PLAYPAL does not contain complete RGB palettes")
        return data[:768]

    def rotations(self, required):
        marked = any(SPRITE_BOUNDARY.fullmatch(name) for name, _, _ in self.entries)
        depth = 0
        rotations = {}
        for entry in self.entries:
            name = entry[0]
            if boundary := SPRITE_BOUNDARY.fullmatch(name):
                depth = depth + 1 if boundary[1] == "START" else max(0, depth - 1)
                continue
            if (marked and not depth) or not (match := SPRITE_NAME.fullmatch(name)):
                continue
            frame, direction, paired_frame, paired_direction = match.groups()
            if frame in required:
                rotations[frame, int(direction)] = entry, False
            if paired_frame and (paired := frame[:4] + paired_frame) in required:
                rotations[paired, int(paired_direction)] = entry, True
        return rotations


def decode_patch(data):
    if len(data) < PATCH_HEADER.size:
        raise ValueError("Truncated Doom patch header")
    width, height, left, top = PATCH_HEADER.unpack_from(data)
    table_end = PATCH_HEADER.size + 4 * width
    if not (1 <= width <= 1024 and 1 <= height <= 1024 and table_end <= len(data)):
        raise ValueError("Invalid Doom patch dimensions or column table")
    columns = bytearray(width * height)
    opaque = bytearray(width * height)
    for x, (offset,) in enumerate(struct.iter_unpack("<I", data[PATCH_HEADER.size:table_end])):
        if not table_end <= offset < len(data):
            raise ValueError("Doom patch column is outside the lump")
        previous = -1
        cursor = offset
        while cursor < len(data) and (row := data[cursor]) != 255:
            if cursor + 4 > len(data):
                raise ValueError("Truncated Doom patch post")
            length = data[cursor + 1]
            if row <= previous:
                row += previous
            previous = row
            end = cursor + length + 4
            if row + length > height or end > len(data):
                raise ValueError("Doom patch post is outside its column")
            start = x * height + row
            columns[start:start + length] = data[cursor + 3:end - 1]
            opaque[start:start + length] = b"\1" * length
            cursor = end
        if cursor == len(data):
            raise ValueError("Doom patch column is missing its terminator")
    return Patch(width, height, left, top, bytes(columns), bytes(opaque))


def resample(patch, scale, shift_x, shift_y, *, max_width=MAX_CELL_DIMENSION):
    width = max(1, round(patch.width * scale))
    height = max(1, round(patch.height * scale))
    left = round(patch.left * scale) - shift_x
    top = round(patch.top * scale) + shift_y
    if width > max_width or height > MAX_CELL_DIMENSION or abs(left) > 1024 or abs(top) > 1024:
        raise ValueError("Scaled patch dimensions or anchor exceed the renderer limits")
    if width == patch.width and height == patch.height:
        return Patch(width, height, left, top, patch.columns, patch.opaque)
    rows = [min(patch.height - 1, (2 * y + 1) * patch.height // (2 * height)) for y in range(height)]
    pixels = bytearray()
    opacity = bytearray()
    for x in range(width):
        column = min(patch.width - 1, (2 * x + 1) * patch.width // (2 * width)) * patch.height
        pixels.extend(patch.columns[column + y] for y in rows)
        opacity.extend(patch.opaque[column + y] for y in rows)
    return Patch(width, height, left, top, bytes(pixels), bytes(opacity))


def default_rotation(view, reverse):
    # TFE uses 31 - angle bucket. Front is the wrap between views 31 and 0.
    # Center a Doom rotation on each corresponding four-bucket sector.
    rotation = ((31 - view + 2) // 4) % 8
    # Doom's numbered rotations wind around the actor in the opposite direction.
    return ((rotation if reverse else -rotation) % 8) + 1


def read_mapping(path):
    data = json.loads(path.read_text(encoding="utf-8-sig"))
    if not isinstance(data, dict) or type(data.get("schema")) is not int or data["schema"] != 1:
        raise ValueError("Mapping must declare schema 1")
    provenance = data.get("provenance")
    if not isinstance(provenance, dict) or not all(
        isinstance(provenance.get(name), str) and provenance[name].strip() for name in ("title", "creator", "license")
    ):
        raise ValueError("Mapping provenance needs nonempty title, creator and license strings")
    entries = data.get("entries")
    if not isinstance(entries, list) or not 1 <= len(entries) <= MAX_ENTRIES:
        raise ValueError("Mapping requires 1 to 512 entries")
    normalized = {}
    required = set()
    for item in entries:
        if not isinstance(item, dict):
            raise ValueError("Every mapping entry must be an object")
        actor = str(item.get("actor", "")).upper()
        state, frame = item.get("state"), item.get("frame")
        if not NATIVE_ACTOR.fullmatch(actor) or any(type(index) is not int or not 0 <= index < 32 for index in (state, frame)):
            raise ValueError("Each entry needs a native .WAX actor, state 0 to 31, and frame 0 to 31")
        key = actor, state, frame
        if key in normalized:
            raise ValueError(f"Duplicate mapping for {actor} state {state} frame {frame}")
        scale = item.get("scale", 1)
        shift_x, shift_y = item.get("shift_x", 0), item.get("shift_y", 0)
        reverse = item.get("reverse", False)
        sprite = item.get("sprite")
        views = item.get("views", {})
        if type(scale) not in (int, float) or not 0.1 <= scale <= 4 or type(reverse) is not bool:
            raise ValueError(f"{actor}: scale must be 0.1 to 4 and reverse must be a boolean")
        if any(type(shift) is not int or not -128 <= shift <= 128 for shift in (shift_x, shift_y)):
            raise ValueError(f"{actor}: shifts must be integer output pixels in -128 to 128")
        if sprite is not None and (not isinstance(sprite, str) or not re.fullmatch(FRAME_KEY, sprite)):
            raise ValueError(f"{actor}: sprite must be a four-character prefix followed by a Doom frame letter")
        if not isinstance(views, dict) or (sprite is None and not views):
            raise ValueError(f"{actor}: give a sprite set, explicit views, or both")
        if sprite is not None:
            required.add(sprite)
        for view, rotation in views.items():
            if view not in {str(i) for i in range(NATIVE_VIEWS)}:
                raise ValueError(f"{actor}: native view keys must be 0 to 31")
            if rotation is not None:
                if not isinstance(rotation, str) or not re.fullmatch(fr"{FRAME_KEY}[0-8]", rotation):
                    raise ValueError(f"{actor}: native view values must be sprite rotation names or null")
                required.add(rotation[:-1])
        normalized[key] = (sprite, views, scale, shift_x, shift_y, reverse)
    return provenance, normalized, required


def opaque_zero_index(palette, cells):
    used = set()
    for cell in cells:
        used.update(index for index, opaque in zip(cell.columns, cell.opaque) if opaque)
    if 0 not in used:
        return palette, 0, None
    rgb = palette[:3]
    matching = next((index for index in range(1, 256) if palette[3 * index:3 * index + 3] == rgb), None)
    if matching is not None:
        return palette, matching, None
    free = next((index for index in range(1, 256) if index not in used), None)
    if free is not None:
        return palette[:3 * free] + rgb + palette[3 * free + 3:], free, None
    nearest = min(range(1, 256), key=lambda index: sum(
        (first - second) ** 2 for first, second in zip(rgb, palette[3 * index:3 * index + 3])
    ))
    return palette, nearest, "All palette indices are occupied. Opaque index zero was mapped to its nearest color."


def digest(path):
    with path.open("rb") as stream:
        return file_digest(stream, "sha256").hexdigest()


def build_pack(wad_path, palette_path, mapping_path, credits):
    provenance, entries, required = read_mapping(mapping_path)
    wad = Wad(wad_path)
    palette = (Wad(palette_path) if palette_path is not None else wad).palette()
    rotations = wad.rotations(required)
    patches = {}
    cells = []
    cell_bytes = 0
    cell_ids = {}
    invalid = set()
    warnings = []
    encoded = bytearray()
    coverage = []
    for (actor, state, frame), (sprite, overrides, scale, shift_x, shift_y, reverse) in sorted(entries.items()):
        native = []
        sources = set()
        for view in range(NATIVE_VIEWS):
            if str(view) in overrides:
                chosen = overrides[str(view)]
                source = rotations.get((chosen[:-1], int(chosen[-1]))) if chosen else None
            elif sprite:
                source = rotations.get((sprite, default_rotation(view, reverse)), rotations.get((sprite, 0)))
            else:
                source = None
            if source is None:
                native.append(0)
                continue
            entry, mirrored = source
            # Moving a displayed mirrored image right must move its pre-flip anchor in the opposite direction.
            config = entry, scale, -shift_x if mirrored else shift_x, shift_y
            if config not in patches and config not in invalid:
                try:
                    cell = resample(decode_patch(wad.read(entry, 8 * 1024 * 1024)), *config[1:])
                    if not any(cell.opaque):
                        raise ValueError("Doom patch has no visible pixels after scaling")
                except ValueError as error:
                    invalid.add(config)
                    warnings.append(f"{entry[0]}: {error}")
                else:
                    if cell not in cell_ids:
                        cell_bytes += PACK_CELL.size + len(cell.columns)
                        if len(cells) == MAX_CELLS or cell_bytes + PACK_HEADER.size + 768 + PACK_ENTRY.size * len(entries) > MAX_PACK_SIZE:
                            raise ValueError("The resulting pack exceeds 2048 distinct cells or 16 MiB")
                        cells.append(cell)
                        cell_ids[cell] = len(cells)
                    patches[config] = cell_ids[cell]
            if config in invalid:
                native.append(0)
                continue
            native.append(patches[config] | (MIRROR if mirrored else 0))
            sources.add(entry[0])
        mapped = sum(bool(value) for value in native)
        if mapped < NATIVE_VIEWS:
            warnings.append(f"{actor} state {state} frame {frame}: original art in {NATIVE_VIEWS - mapped} views")
        if mapped:
            encoded.extend(PACK_ENTRY.pack(actor.encode("ascii"), state, frame, *native))
            coverage.append({"actor": actor, "state": state, "frame": frame, "available_views": mapped,
                             "mirrored_views": sum(bool(value & MIRROR) for value in native),
                             "source_lumps": sorted(sources), "view_refs": native})
    if not coverage:
        raise ValueError("No mapped sprite frames were found in the WAD")
    palette, replacement, warning = opaque_zero_index(palette, cells)
    if warning:
        warnings.append(warning)
    binary = bytearray(PACK_HEADER.pack(MAGIC, len(coverage), len(cells)) + palette + encoded)
    for patch in cells:
        binary.extend(PACK_CELL.pack(patch.width, patch.height, patch.left, patch.top))
        binary.extend(bytes((index or replacement) if opaque else 0 for index, opaque in zip(patch.columns, patch.opaque)))
    input_paths = [wad_path, mapping_path, *([palette_path] if palette_path is not None else [])]
    metadata = {
        "schema": 1, "format": MAGIC.rstrip(b"\0").decode("ascii"), "provenance": provenance,
        "inputs": [{"name": path.name, "sha256": digest(path)} for path in input_paths],
        "credits": [{"name": path.name, "sha256": digest(path), "text": read_credits(path)} for path in credits],
        "counts": {"actors": len({entry["actor"] for entry in coverage}),
                   "states": len({(entry["actor"], entry["state"]) for entry in coverage}),
                   "frames": len(coverage), "cells": len(cells), "native_views": NATIVE_VIEWS},
        "frames": coverage, "warnings": warnings,
    }
    return binary, metadata


def read_credits(path):
    if path.stat().st_size > 65536:
        raise ValueError(f"Credits file is above 64 KiB: {path.name}")
    data = path.read_bytes()
    try:
        return data.decode("utf-8-sig")
    except UnicodeDecodeError:
        return data.decode("cp437")


def write_artifacts(output, sidecar, binary, metadata):
    created = []
    try:
        with sidecar.open("x", encoding="utf-8") as provenance:
            created.append(sidecar)
            with output.open("xb") as pack:
                created.append(output)
                pack.write(binary)
            json.dump(metadata, provenance, indent=2)
            provenance.write("\n")
    except BaseException:
        for path in reversed(created):
            try:
                path.unlink()
            except OSError:
                pass
        raise


def prompt_arguments():
    print("Build a local directional pack. Use source artwork you are authorized to adapt.")

    def path(label, optional=False):
        while True:
            value = input(label + ": ").strip().strip('"')
            if value or optional:
                return value

    args = ["--wad", path("Sprite WAD"), "--mapping", path("Mapping JSON")]
    if palette := path("Palette WAD (Enter to use the source WAD)", optional=True):
        args.extend(("--palette-wad", palette))
    while credits := path("Credits or license file (Enter when done)", optional=True):
        args.extend(("--credits", credits))
    args.extend(("--output", path("New output .tfedir path")))
    return args


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--wad", required=True, type=Path, help="Local IWAD/PWAD containing Doom patch sprites")
    parser.add_argument("--mapping", required=True, type=Path, help="Local JSON mapping with provenance")
    parser.add_argument("--palette-wad", type=Path, help="Use this PLAYPAL when the source patch WAD does not have one")
    parser.add_argument("--credits", type=Path, action="append", default=[], help="Preserve a local credits/license text alongside the output")
    parser.add_argument("--output", required=True, type=Path, help="New .tfedir path")
    try:
        args = parser.parse_args(sys.argv[1:] or prompt_arguments())
    except (EOFError, KeyboardInterrupt):
        parser.exit(1, "\nPack generation cancelled.\n")
    if args.output.suffix.lower() != ".tfedir":
        parser.error("--output must end in .tfedir")
    sidecar = args.output.with_suffix(".provenance.json")
    if args.output.exists() or sidecar.exists():
        parser.error("Choose new output and provenance paths")
    try:
        binary, metadata = build_pack(args.wad, args.palette_wad, args.mapping, args.credits)
        metadata["pack_sha256"] = sha256(binary).hexdigest()
        write_artifacts(args.output, sidecar, binary, metadata)
    except (OSError, ValueError, struct.error) as error:
        parser.exit(1, f"{error}\n")
    counts = metadata["counts"]
    print(f"{args.output} - {counts['actors']} actors, {counts['states']} states, {counts['frames']} frames")
    print(sidecar)
    for warning in metadata["warnings"]:
        print(warning, file=sys.stderr)


if __name__ == "__main__":
    main()
