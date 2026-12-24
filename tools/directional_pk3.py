"""Extend a local TFEDIR1 pack with PNG rotations from an authorized PK3."""

import argparse
from functools import lru_cache
from hashlib import sha256
import json
from pathlib import Path, PurePosixPath
import struct
import sys
from zipfile import BadZipFile, ZipFile
import zlib

MAX_SPRITE_WIDTH = 288

from directional_pack import (MAGIC, MAX_CELLS, MAX_ENTRIES, MAX_PACK_SIZE, MIRROR,
                              NATIVE_VIEWS, PACK_CELL, PACK_ENTRY, PACK_HEADER, Patch,
                              SPRITE_NAME, default_rotation, digest, read_credits,
                              read_mapping, resample, write_artifacts)


def png_pixels(data):
    """Read grayscale, indexed and RGB(A) sprites with optional Doom grAb anchors."""
    if data[:8] != b"\x89PNG\r\n\x1a\n":
        raise ValueError("Expected a PNG sprite")
    chunks = {}
    picture_data = bytearray()
    start = 8
    while start + 12 <= len(data):
        size, name = struct.unpack_from(">I4s", data, start)
        end = start + 8 + size
        if end + 4 > len(data):
            raise ValueError("Truncated sprite PNG chunk")
        piece = data[start + 8:end]
        if zlib.crc32(piece, zlib.crc32(name)) != struct.unpack_from(">I", data, end)[0]:
            raise ValueError("Invalid sprite PNG chunk checksum")
        if name == b"IDAT":
            picture_data.extend(piece)
        elif name in (b"IHDR", b"PLTE", b"tRNS", b"grAb"):
            chunks[name] = piece
        elif name == b"IEND":
            break
        start = end + 4
    width, height, bits, kind, compression, filtering, interlace = struct.unpack(
        ">IIBBBBB", chunks.get(b"IHDR", b""))
    channels = {0: 1, 2: 3, 3: 1, 6: 4}.get(kind)
    if (not channels or not (1 <= width <= 1024 and 1 <= height <= 1024)
            or (bits != 8 and not (kind in (0, 3) and bits in (1, 2, 4)) and not (kind == 6 and bits == 16))
            or compression or filtering or interlace):
        raise ValueError("Unsupported sprite PNG layout")
    row_size = (width * bits * channels + 7) // 8
    filter_step = max(1, bits * channels // 8)
    expected = height * (row_size + 1)
    decoder = zlib.decompressobj()
    raw = decoder.decompress(picture_data, expected + 1)
    if len(raw) != expected or not decoder.eof:
        raise ValueError("Unexpected sprite PNG pixel size")
    palette = chunks.get(b"PLTE", b"")
    alpha = chunks.get(b"tRNS", b"")
    left, top = struct.unpack(">ii", chunks[b"grAb"]) if b"grAb" in chunks else (width // 2, height)
    pixels = bytearray(width * height * 4)
    prev = bytes(row_size)
    for y in range(height):
        offset = y * (row_size + 1)
        mode = raw[offset]
        if mode > 4:
            raise ValueError("Unsupported sprite PNG filter")
        row = bytearray(raw[offset + 1:offset + 1 + row_size])
        if mode:
            for x in range(row_size):
                a = row[x - filter_step] if x >= filter_step else 0
                b = prev[x]
                c = prev[x - filter_step] if x >= filter_step else 0
                if mode == 4:
                    p = a + b - c
                    left_distance, up_distance, corner_distance = abs(p - a), abs(p - b), abs(p - c)
                    prediction = a if left_distance <= min(up_distance, corner_distance) else b if up_distance <= corner_distance else c
                elif mode == 3:
                    prediction = (a + b) // 2
                else:
                    prediction = a if mode == 1 else b
                row[x] = (row[x] + prediction) & 255
        prev = row
        for x in range(width):
            if kind == 3:
                i = row[x * bits // 8] >> (8 - bits - x * bits % 8) & ((1 << bits) - 1)
                color = palette[3 * i:3 * i + 3]
                if len(color) != 3:
                    raise ValueError("Sprite PNG index outside its palette")
                pixel = bytes(color) + bytes((alpha[i] if i < len(alpha) else 255,))
            elif kind == 0:
                maximum = (1 << bits) - 1
                sample = row[x * bits // 8] >> (8 - bits - x * bits % 8) & maximum
                gray = sample * 255 // maximum
                transparent = len(alpha) == 2 and sample == struct.unpack(">H", alpha)[0]
                pixel = bytes((gray, gray, gray, 0 if transparent else 255))
            elif kind == 2:
                color = row[3 * x:3 * x + 3]
                transparent = len(alpha) == 6 and tuple(color) == struct.unpack(">3H", alpha)
                pixel = color + bytes((0 if transparent else 255,))
            elif bits == 16:
                # Retain the high byte of each RGBA channel for the engine's 8-bit textures.
                pixel = row[8 * x:8 * x + 8:2]
            else:
                pixel = row[4 * x:4 * x + 4]
            pos = (x * height + y) * 4
            pixels[pos:pos + 4] = pixel
    return width, height, left, top, bytes(pixels)


class Sprites:
    def __init__(self, archive):
        self.archive = archive
        self.frames = {}
        self.sizes = {}
        for entry in archive.infolist():
            path = PurePosixPath(entry.filename)
            key = path.stem.upper()
            if not entry.filename.casefold().startswith("sprites/") or path.suffix.casefold() != ".png":
                continue
            if match := SPRITE_NAME.fullmatch(key):
                self.sizes[entry.filename] = entry.file_size
                frame, number, other_frame, other_number = match.groups()
                self.frames.setdefault((frame, int(number)), []).append((entry.filename, False))
                if other_frame:
                    self.frames.setdefault((frame[:4] + other_frame, int(other_number)), []).append((entry.filename, True))

    def rotation(self, sprite, angle, directory=""):
        for number in (angle, 0) if angle else (0,):
            candidates = [item for item in self.frames.get((sprite, number), ())
                          if not directory or item[0].startswith(directory)]
            if len(candidates) > 1:
                raise ValueError(f"Ambiguous PK3 sprite {sprite}{number}; specify its directory")
            if candidates:
                return candidates[0]
        return None

    def decode(self, path):
        if self.sizes[path] > 8 * 1024 * 1024:
            raise ValueError(f"PNG exceeds 8 MiB: {path}")
        return png_pixels(self.archive.read(path))


def read_base(path):
    if path.stat().st_size > MAX_PACK_SIZE:
        raise ValueError("Base pack exceeds 16 MiB")
    data = path.read_bytes()
    magic, entries, cells = PACK_HEADER.unpack_from(data)
    if magic != MAGIC or not 0 < entries <= MAX_ENTRIES or not 0 < cells <= MAX_CELLS:
        raise ValueError("Expected a TFEDIR1 base pack")
    offset = PACK_HEADER.size + 768
    packed = {}
    for _ in range(entries):
        record = data[offset:offset + PACK_ENTRY.size]
        name, state, frame, *_ = PACK_ENTRY.unpack(record)
        packed[name.split(b"\0")[0].decode("ascii"), state, frame] = record
        offset += PACK_ENTRY.size
    base_cells = data[offset:]
    for _ in range(cells):
        width, height = struct.unpack_from("<HH", data, offset)
        if not 0 < width <= MAX_SPRITE_WIDTH or not 0 < height <= 256:
            raise ValueError("Invalid TFEDIR1 base cell")
        offset += PACK_CELL.size + width * height
    if offset != len(data):
        raise ValueError("Invalid TFEDIR1 base cell length")
    return data[PACK_HEADER.size:PACK_HEADER.size + 768], packed, cells, base_cells


def compile_pk3(archive, mapping, base, credits):
    provenance, specs, _ = read_mapping(mapping)
    directories = {(entry["actor"].upper(), entry["state"], entry["frame"]): entry.get("directory", "")
                   for entry in json.loads(mapping.read_text(encoding="utf-8-sig"))["entries"]}
    palette, entries, cell_count, base_cells = read_base(base)
    colors = tuple(tuple(palette[i:i + 3]) for i in range(0, 768, 3))

    @lru_cache(maxsize=65536)
    def nearest(rgb):
        r, g, b = rgb
        return min(range(1, 256), key=lambda i:
                   (r - colors[i][0]) ** 2 + (g - colors[i][1]) ** 2 + (b - colors[i][2]) ** 2)

    with ZipFile(archive) as handle:
        sprites = Sprites(handle)
        extra_cells = bytearray()
        refs = {}
        warnings = []
        invalid = set()
        coverage = []
        for key, (sprite, overrides, scale, shift_x, shift_y, reverse) in sorted(specs.items()):
            actor, state, frame = key
            directory = directories[key]
            views = []
            sources = set()
            for view in range(NATIVE_VIEWS):
                chosen = overrides.get(str(view), sprite)
                angle = default_rotation(view, reverse)
                if str(view) in overrides and chosen:
                    chosen, angle = chosen[:-1], int(chosen[-1])
                source = sprites.rotation(chosen, angle, directory) if chosen else None
                if not source:
                    views.append(0)
                    continue
                path, mirrored = source
                config = path, scale, -shift_x if mirrored else shift_x, shift_y
                if config in invalid:
                    views.append(0)
                    continue
                if config not in refs:
                    width, height, left, top, pixels = sprites.decode(path)
                    opacity = bytes(pixels[i] >= 128 for i in range(3, len(pixels), 4))
                    opaque_points = [divmod(i, height) for i, opaque in enumerate(opacity) if opaque]
                    if not opaque_points:
                        raise ValueError(f"Transparent frame: {path}")
                    columns, rows = zip(*opaque_points)
                    x0, x1, y0, y1 = min(columns), max(columns) + 1, min(rows), max(rows) + 1
                    clipped = b"".join(pixels[(x*height+y0)*4:(x*height+y1)*4] for x in range(x0, x1))
                    opacity = bytes(clipped[i] >= 128 for i in range(3, len(clipped), 4))
                    indexed = bytes(nearest(tuple(clipped[i:i + 3])) if opacity[i // 4] else 0
                                    for i in range(0, len(clipped), 4))
                    try:
                        patch = resample(Patch(x1-x0, y1-y0, left-x0, top-y0, indexed, opacity),
                                         *config[1:], max_width=MAX_SPRITE_WIDTH)
                    except ValueError as error:
                        invalid.add(config)
                        warnings.append(f"{path}: {error}")
                        views.append(0)
                        continue
                    cell_count += 1
                    if cell_count > MAX_CELLS:
                        raise ValueError("The resulting pack exceeds 2048 cells")
                    extra_cells.extend(PACK_CELL.pack(patch.width, patch.height, patch.left, patch.top))
                    extra_cells.extend(patch.columns)
                    refs[config] = cell_count
                sources.add(path)
                views.append(refs[config] | (MIRROR if mirrored else 0))
            count = sum(bool(ref) for ref in views)
            if count != NATIVE_VIEWS:
                warnings.append(f"{actor} {state}:{frame} has {count}/32 views")
            if count:
                entries[key] = PACK_ENTRY.pack(actor.encode("ascii"), state, frame, *views)
                coverage.append({"actor": actor, "state": state, "frame": frame, "available_views": count,
                                 "source_paths": sorted(sources), "mirrored_views": sum(bool(ref & MIRROR) for ref in views),
                                 "rotation_zero": any(path.endswith("0.png") for path in sources),
                                 "scale": scale, "shift_x": shift_x, "shift_y": shift_y})
        if not coverage or len(entries) > MAX_ENTRIES:
            raise ValueError("Expected 1–512 mapped frames")
        binary = (PACK_HEADER.pack(MAGIC, len(entries), cell_count) + palette + b"".join(entries.values())
                  + base_cells + extra_cells)
        if len(binary) > MAX_PACK_SIZE:
            raise ValueError("The resulting pack exceeds 16 MiB")
    return binary, {"schema": 1, "format": "TFEDIR1", "provenance": provenance,
                    "inputs": [{"name": item.name, "sha256": digest(item)} for item in (archive, mapping, base)],
                    "credits": [{"name": item.name, "sha256": digest(item), "text": read_credits(item)} for item in credits],
                    "counts": {"actors": len({key[0] for key in entries}), "frames": len(entries), "cells": cell_count},
                    "pk3_frames": coverage, "warnings": warnings, "pack_sha256": sha256(binary).hexdigest()}


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--pk3", type=Path, required=True)
    parser.add_argument("--base-pack", type=Path, required=True)
    parser.add_argument("--mapping", type=Path, required=True)
    parser.add_argument("--credits", type=Path, action="append", default=[])
    parser.add_argument("--output", type=Path, required=True)
    options = parser.parse_args()
    sidecar = options.output.with_suffix(".provenance.json")
    if options.output.suffix.lower() != ".tfedir" or options.output.exists() or sidecar.exists():
        parser.error("Choose a new .tfedir output path")
    try:
        binary, metadata = compile_pk3(options.pk3, options.mapping, options.base_pack, options.credits)
        write_artifacts(options.output, sidecar, binary, metadata)
    except (OSError, ValueError, BadZipFile, struct.error, zlib.error) as exc:
        parser.exit(1, f"{exc}\n")
    print(f"{options.output} — {metadata['counts']}")
    print(sidecar)


if __name__ == "__main__":
    main()
