"""Build a private crouch and weapon overlay from the verified original artwork."""

import argparse
from functools import lru_cache
from hashlib import sha256
import json
from pathlib import Path
import struct
import zlib

from compile_cumulative_artwork import CLASSIC, MASKS, disk_hash, input_path, write_json
from compile_hd_directional_pack import HD_MAGIC, HD_MAX_BYTES, alpha_crop
from directional_pack import MAGIC, MAX_PACK_SIZE, PACK_CELL, PACK_ENTRY, PACK_HEADER
from directional_pk3 import png_pixels


BASE_PACKS = {
    "classic": ("Coop-Avatar-Directions", "59f452e85e3f3cbff93f8e7b38213d8bd946bb224b094f021c2c25ea82ff84bd"),
    "hd": ("HD-Directions", "6701a4aac34866dce401068321cae2bf8811d2fec2c079c8f48c5edb438be833"),
}
V0136_PACKS = {
    "classic": ("Coop-Avatar-Directions", "0bab33207e79bee6126236b90701c14885f2b924c49d88a90eb527641d5da20f"),
    "hd": ("HD-Directions", "5ce02da3a5eee23a9d328bdbe0dc6e38281ee194e081f90a8aa8a8c89586129a"),
}
# Native 2.0 eye height plus 1.0 overhead allows artwork to exceed 2.0.
# At 1.1 WAX scale, 26 Classic pixels or 52 HD pixels occupy 2.86 world units.
# A single 144% scale fits the known 18/36 source envelope without frame-to-frame
# size changes. Leave headroom in the minimum 3.0-unit traversable aperture.
V0137_SCALE_PERCENT = 144
V0137_ENVELOPE = (26, 52)
V0137_PACKS = {
    "classic": ("Coop-Avatar-Directions", "286ef06011635ea568c3ad08a243771e5489d165dec4fedaa2fe8f1c5e7f88fa"),
    "hd": ("HD-Directions", "5753800b09c9848a8b4d9c4b3d6cb09776079dbde95517d2735dc9942ddfd481"),
}
V0138_SCALE = (160, 160)
V0138_OFFICER_SCALE = (166, 178)
V0138_ENVELOPE = (34, 68)
V0138_PACKS = {
    "classic": ("Coop-Avatar-Directions", "2bc5c3af3ff218363d7043fe7da581b9934af6f1a8e34bd71c7a20fc76606e5b"),
    "hd": ("HD-Directions", "dad782a357284aa6bf8f855e5add1906f7b02b9c24e5c4c1dd4bb62e7cbcbaa5"),
}
# Modest proportional gains over v0.1.38. Reserve the smallest change for
# the tallest poses (Stormtrooper and HD Officer), and a little more for
# the lower Jan and Commando silhouettes.
V0139_SCALE = {
    "Kyle_Katarn": (170, 171),
    "Rebel_Fleet_Trooper": (169, 169),
    "Jan_Ors": (172, 172),
    "Imperial_Stormtrooper": (168, 168),
    "Imperial_Officer": (175, 188),
    "Imperial_Commando": (172, 171),
}
V0139_ENVELOPE = (34, 72)
MAPPING_SHA256 = "596a594343c01179913897a4b2e315fd114e672ed1a54f948a651e16a807adf6"
SOURCE_MANIFEST_SHA256 = "85a2835e8e3dfd9646988ce823be53878d9de5b09d581ee83fe1f834a78e20b1"

# The 2x review sheets compare original standing in columns 1/3 with the
# corresponding authored crouch in columns 2/4. The tuples are measured
# strongest frontal scanline widths at that same scale, not canvas dimensions.
# Select a rounded correction from the frontal width ratio and review the
# same result in profile/rear, where some arms are already full size.
PROPORTIONS = {
    # Standing Classic, crouch Classic, standing HD, crouch HD, Classic %, HD %
    "Kyle_Katarn": (58, 46, 67, 46, 125, 132),
    "Rebel_Fleet_Trooper": (48, 40, 60, 39, 115, 131),
    "Jan_Ors": (66, 46, 70, 43, 132, 139),
    "Imperial_Stormtrooper": (62, 36, 61, 35, 149, 151),
    "Imperial_Officer": (62, 50, 63, 31, 119, 152),
    "Imperial_Commando": (60, 40, 60, 37, 139, 145),
}


KYLE = "01_Classic_Player_Crouch/Kyle_Katarn"
REBEL = "05_HD_Rebel_Fleet_Trooper/Rebel_Fleet_Trooper"
JAN = "06_HD_Jan_Ors/Jan_Ors"
GRIP_PATCHES = {
    # Donor, donor bounds, destination (x, y), projected width, technique.
    f"{KYLE}/crouch_crawl/f00_SW.png": (
        f"{KYLE}/crouch_crawl/f01_SW.png", (9, 9, 21, 19), (9, 9), 12, "grip and wrist replacement",
    ),
    f"{REBEL}/standing/f00_S.png": (
        f"{REBEL}/movement/f01_S.png", (138, 133, 148, 159), (134, 128), 10, "downward firearm from adjacent pose",
    ),
    f"{JAN}/standing/f00_S.png": (
        f"{JAN}/standing/f00_SE.png", (171, 84, 200, 94), (152, 92), 19, "foreshortened firearm from adjacent view",
    ),
    f"{JAN}/unflashed_aim_recovery/f00_S.png": (
        f"{JAN}/unflashed_aim_recovery/f00_SE.png", (175, 84, 207, 94), (155, 91), 21,
        "foreshortened firearm from adjacent view",
    ),
}
for walk, target in enumerate(((152, 93), (152, 94), (152, 93), (152, 94))):
    GRIP_PATCHES[f"{JAN}/movement/f{walk:02d}_S.png"] = (
        f"{JAN}/movement/f{walk:02d}_E.png", (174, 85, 204, 94), target, 19,
        "foreshortened firearm from adjacent view",
    )


def transfer_grip(width, height, original, donor_width, donor_height, donor, patch, mask):
    _, (x0, y0, x1, y1), (dx, dy), count, technique = patch
    replaced = bytearray(original)
    mask_copy = bytearray(mask) if mask is not None else None
    if not (0 <= x0 < x1 <= donor_width and 0 <= y0 < y1 <= donor_height
            and 0 <= dx <= width - count and 0 <= dy <= height - (y1 - y0)):
        raise ValueError("Grip replacement coordinates outside frame")
    changed = 0
    for y in range(y1 - y0):
        for x in range(count):
            sx = x0 + min(x1 - x0 - 1, ((2 * x + 1) * (x1 - x0)) // (2 * count))
            source = (sx * donor_height + y0 + y) * 4
            target = ((dx + x) * height + dy + y) * 4
            pixel = donor[source:source + 4]
            if technique != "grip and wrist replacement":
                # Import dark neutral firearm pixels only. The brighter original
                # fingers, glove highlights and cloth remain in the target.
                r, g, b, a = pixel
                old_r, old_g, old_b, _ = original[target:target + 4]
                if a < 128 or max(r, g, b) > 153 or max(r, g, b) - min(r, g, b) > 31:
                    continue
                if technique.startswith("downward") and old_r > max(old_g, old_b) + 22:
                    continue
            if replaced[target:target + 4] != pixel:
                changed += 1
                replaced[target:target + 4] = pixel
                if mask_copy is not None:
                    mask_copy[target:target + 3] = b"\0\0\0"
    if not changed:
        raise ValueError("Grip transfer made no changes")
    return bytes(replaced), bytes(mask_copy) if mask_copy is not None else None, changed


def rgba_png(width, height, row_rgba):
    def chunk(tag, payload):
        return struct.pack(">I", len(payload)) + tag + payload + struct.pack(">I", zlib.crc32(tag + payload))

    stride = width * 4
    rows = b"".join(b"\0" + row_rgba[offset:offset + stride] for offset in range(0, len(row_rgba), stride))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(rows)) + chunk(b"IEND", b""))


def scale_ground_pose(width, height, columns, pivot, percent, max_height, even, mask=None):
    # Resize about the authored foot pivot and enforce the overlay's height
    # envelope. The native renderer handles short-ceiling fit separately.
    ox, oy = pivot
    opaque = [divmod(i, height) for i, alpha in enumerate(columns[3::4]) if alpha >= 128]
    xs, ys = zip(*opaque)
    above = oy - min(ys)
    if not 0 < above <= max_height:
        raise ValueError("Grounded sprite is above the supplied crawl envelope")
    percent_y = min(percent, 100 * max_height // above)

    left, top = (min(xs) - ox) * percent // 100, -((above * percent_y + 99) // 100)
    right = ((max(xs) + 1 - ox) * percent + 99) // 100
    bottom = ((max(ys) + 1 - oy) * percent_y + 99) // 100
    cw, ch = right - left, bottom - top
    if even:
        cw += cw % 2
        ch += ch % 2

    output = bytearray(cw * ch * 4)
    new_mask = bytearray((0, 0, 0, 255)) * (cw * ch) if mask else None
    for y in range(ch):
        sy = oy + ((2 * (y + top) + 1) * 50) // percent_y
        for x in range(cw):
            sx = ox + ((2 * (x + left) + 1) * 50) // percent
            if 0 <= sx < width and 0 <= sy < height:
                original, corrected = (sx * height + sy) * 4, (y * cw + x) * 4
                if columns[original + 3] >= 128:
                    output[corrected:corrected + 4] = columns[original:original + 3] + b"\xff"
                    if new_mask is not None:
                        new_mask[corrected:corrected + 3] = mask[original:original + 3]
    return output, cw, ch, -left, -top, percent_y, new_mask


def correction_cells(data, specs, hd, build, grips):
    magic, entries, count = PACK_HEADER.unpack_from(data)
    if magic != (HD_MAGIC if hd else MAGIC) or entries != len(specs):
        raise ValueError("Compiled mappings do not match the baseline bundle")
    start = PACK_HEADER.size + (0 if hd else 768)
    offset = start
    views = {}
    for spec in specs:
        actor, anim, frame, *refs = PACK_ENTRY.unpack_from(data, offset)
        offset += PACK_ENTRY.size
        if (actor.decode("ascii").rstrip("\0"), anim, frame) != (spec["actor"], spec["animation"], spec["frame"]):
            raise ValueError("Unrecognized mapping layout")
        for ref, view in zip(refs, spec["views"]):
            if not ref and view is None:
                continue
            if not 1 <= ref <= count or not view or views.setdefault(ref, view) != view:
                raise ValueError("Mixed or invalid cell reference")
    prefix = data[:offset]
    cells = []
    for ref in range(1, count + 1):
        width, height, _, _ = PACK_CELL.unpack_from(data, offset)
        end = offset + PACK_CELL.size + width * height * (4 if hd else 1)
        view = views[ref]
        path = input_path(view["image"])
        if not path.parts[2].startswith("crouch_") and str(path) not in grips:
            cells.append(data[offset:end])
        else:
            cells.append(build(path, (view["left"], view["top"]), hd))
        offset = end
    output = b"".join([prefix, *cells])
    if offset != len(data) or len(output) > (HD_MAX_BYTES if hd else MAX_PACK_SIZE):
        raise ValueError("Incorrect baseline size or corrected pack exceeds its runtime limit")
    return output


def build_overlay(source, baseline, output, previous_overlay=None, revision=36):
    manifest = source / "SHA256SUMS.json"
    mappings = baseline / "artwork-mapping.json"
    if disk_hash(manifest) != SOURCE_MANIFEST_SHA256 or disk_hash(mappings) != MAPPING_SHA256:
        raise ValueError("Use the audited cumulative source and baseline v0.1.35 mapping")
    checksums = json.loads(manifest.read_bytes())
    specs = json.loads(mappings.read_bytes())
    expected = {36: BASE_PACKS, 37: V0136_PACKS, 38: V0137_PACKS, 39: V0138_PACKS}[revision]
    envelope = {36: (18, 36), 37: V0137_ENVELOPE, 38: V0138_ENVELOPE, 39: V0139_ENVELOPE}[revision]
    grips = {path: patch for path, patch in GRIP_PATCHES.items()
             if not previous_overlay or '/crouch_' in path}
    packs = {kind: ((previous_overlay or baseline) / f"{stem}.tfedir").read_bytes()
             for kind, (stem, _) in expected.items()}
    for kind, (_, hashed) in expected.items():
        if sha256(packs[kind]).hexdigest() != hashed:
            raise ValueError(f"Unexpected input {kind} pack")
    colors = tuple(struct.iter_unpack("3B", packs["classic"][PACK_HEADER.size:PACK_HEADER.size + 768]))

    @lru_cache(maxsize=65536)
    def closest(rgb):
        r, g, b = rgb
        return min(range(1, 256), key=lambda i:
                   (r - colors[i][0]) ** 2 + (g - colors[i][1]) ** 2 + (b - colors[i][2]) ** 2)

    notes = {}

    def checked_png(relative):
        filename = str(relative)
        path = (source / filename).resolve(strict=True)
        if not path.is_relative_to(source) or disk_hash(path) != checksums[filename]:
            raise ValueError(f"Source image changed: {filename}")
        width, height, _, _, rgba = png_pixels(path.read_bytes())
        return width, height, rgba

    def write_review_file(relative, data):
        path = output / "corrected_sources" / relative
        path.parent.mkdir(parents=True, exist_ok=True)
        with path.open("xb") as stream:
            stream.write(data)

    def build(path, pivot, hd):
        filename = str(path)
        width, height, rgba = checked_png(path)
        family = path.parts[1]
        if revision == 39:
            percent = V0139_SCALE[family][hd]
        elif revision == 38:
            percent = (V0138_OFFICER_SCALE if family == "Imperial_Officer" else V0138_SCALE)[hd]
        else:
            percent = V0137_SCALE_PERCENT if revision == 37 else PROPORTIONS[family][-1 if hd else -2]
        mask_filename = MASKS + filename
        mask = None
        if mask_filename in checksums:
            mw, mh, mask = checked_png(mask_filename)
            if (mw, mh) != (width, height):
                raise ValueError(f"Incorrect mask dimensions: {filename}")
        grip = None
        if patch := grips.get(filename):
            dw, dh, donor = checked_png(patch[0])
            rgba, mask, changed = transfer_grip(width, height, rgba, dw, dh, donor, patch, mask)
            grip = {"donor": patch[0], "donor_sha256": checksums[patch[0]], "recipe": patch[1:],
                    "changed_pixels_before_scaling": changed}
        crouch = path.parts[2].startswith("crouch_")
        if crouch:
            max_height = envelope[hd]
            row, w, h, left, top, sy, corrected_mask = scale_ground_pose(
                width, height, rgba, pivot, percent, max_height, hd, mask
            )
            if previous_overlay and sy != percent:
                raise ValueError(f"Actual source exceeds the common isotropic crouch envelope: {filename}")
        else:
            # Reuse the v0.1.35 transparent-only crop for edited HD standing cells.
            x0, y0, x1, y1 = alpha_crop(width, height, rgba)
            w, h = x1 - x0, y1 - y0
            row = b"".join(rgba[(x * height + y) * 4:(x * height + y + 1) * 4]
                           for y in range(y0, y1) for x in range(x0, x1))
            corrected_mask = (b"".join(mask[(x * height + y) * 4:(x * height + y + 1) * 4]
                                       for y in range(y0, y1) for x in range(x0, x1)) if mask is not None else None)
            left, top = pivot[0] - x0, pivot[1] - y0
            percent = sy = 100
        png = rgba_png(w, h, row)
        write_review_file(path, png)
        alpha = [
            min(y for y in range(h) if any(row[(x + y * w) * 4 + 3] for x in range(w))),
            max(y for y in range(h) if any(row[(x + y * w) * 4 + 3] for x in range(w))),
        ]
        notes[filename] = {
            "input_sha256": checksums[filename],
            "correction": "Expand low pose to match standing proportions." if crouch else GRIP_PATCHES[filename][-1],
            "weapon_patch": grip, "scale_percent_xy": [percent, sy], "dimensions": [w, h], "pivot": [left, top],
            "points_above_pivot": top - alpha[0], "pixels_below_pivot": max(0, alpha[1] + 1 - top),
            "output": f"corrected_sources/{path}", "output_sha256": sha256(png).hexdigest(),
        }
        if corrected_mask is not None:
            updated = rgba_png(w, h, corrected_mask)
            write_review_file(mask_filename, updated)
            notes[filename]["mask"] = {"input_sha256": checksums[mask_filename],
                                       "output": f"corrected_sources/{mask_filename}",
                                       "output_sha256": sha256(updated).hexdigest(), "runtime_approved": False}
        if hd:
            native = row
        else:
            # The Classic renderer expects column-major indices with 0 as transparent.
            native = bytes(closest(tuple(row[at:at + 3])) if row[at + 3] >= 128 else 0
                           for x in range(w) for y in range(h) for at in [(y * w + x) * 4])
        return PACK_CELL.pack(w, h, left, top) + native

    output.mkdir()
    results = {}
    for kind, (stem, sha) in expected.items():
        private_pack = correction_cells(packs[kind], specs[kind], kind == "hd", build, grips)
        filename = stem + ".tfedir"
        (output / filename).write_bytes(private_pack)
        sidecar = {
            "baseline_sha256": sha, "output_sha256": sha256(private_pack).hexdigest(), "bytes": len(private_pack),
            "source_manifest_sha256": SOURCE_MANIFEST_SHA256,
            "mapping_sha256": MAPPING_SHA256, "distribution": "Private local artwork",
            "credits": "LucasArts original game and user-supplied supplemental artwork. Keep the original provenance.",
        }
        results[filename] = sidecar
        write_json(output / (stem + ".provenance.json"), sidecar)
    crouch_frames = {path for path in notes if '/crouch_' in path}
    edited_grips = {path for path, record in notes.items() if record['weapon_patch'] is not None}
    if (sum(path.startswith(CLASSIC) for path in crouch_frames) != 240 or len(crouch_frames) != 480
            or edited_grips != grips.keys()):
        raise ValueError("Incorrect crouch or amended grip coverage")
    report = {"measured_widths_in_common_hd_pixels": PROPORTIONS, "packs": results, "frames": dict(sorted(notes.items()))}
    if previous_overlay:
        scale = {"opaque_height_limit_pixels": envelope,
                 "scale_basis": ("Roomy artwork with ground-anchored short-sector fit at draw time" if revision >= 38 else
                                 "3.0 native aperture, 2.0 minimum eye height and 1.0 overhead"),
                 "reference_wax_scale_16_16": 72089}
        if revision == 39:
            scale["percent_by_character"] = V0139_SCALE
        elif revision == 38:
            scale.update(percent=V0138_SCALE, officer_percent=V0138_OFFICER_SCALE)
        else:
            scale["percent"] = V0137_SCALE_PERCENT
        report["pose_scale"] = scale
    write_json(output / "artwork-corrections.json", report)
    print(json.dumps(results, indent=2))


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path, help="Audited v0.1.35 extracted source")
    parser.add_argument("baseline", type=Path, help="Original v0.1.35 compiler output with mapping")
    parser.add_argument("output", type=Path, help="An unused directory for the private overlay")
    previous = parser.add_mutually_exclusive_group()
    previous.add_argument("--v0136-overlay", type=Path, help="Use verified v0.1.36 packs")
    previous.add_argument("--v0137-overlay", type=Path, help="Use verified v0.1.37 packs and produce v0.1.38 scale")
    previous.add_argument("--v0138-overlay", type=Path, help="Use verified v0.1.38 packs and produce v0.1.39 scale")
    args = parser.parse_args()
    try:
        source = args.source.resolve(strict=True)
        baseline = args.baseline.resolve(strict=True)
        output = args.output.resolve()
        supplied = next(((version, path) for version, path in (
            (39, args.v0138_overlay), (38, args.v0137_overlay), (37, args.v0136_overlay)) if path), (36, None))
        revision, previous_input = supplied
        previous_overlay = previous_input.resolve(strict=True) if previous_input else None
        if any(output.is_relative_to(path) for path in (source, baseline, previous_overlay) if path):
            raise ValueError("Use a separate output directory")
        build_overlay(source, baseline, output, previous_overlay, revision=revision)
    except (OSError, ValueError, KeyError, struct.error, zlib.error) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
