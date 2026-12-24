"""Validate and stage an authored multiplayer map from a native TFE editor export."""
import argparse
from collections import Counter
from hashlib import sha256
from io import BytesIO
import json
from math import isfinite
from pathlib import Path
import re
import sys
from zipfile import ZIP_DEFLATED, BadZipFile, ZipFile, ZipInfo

project_parser = Path(__file__).resolve().parents[2] / "02_TOOLS"
if project_parser.is_dir():
    sys.path.insert(0, str(project_parser))
from formats import inspect_archive_stream, parse_gol, parse_inf, parse_lev, parse_o


MODES = {"cooperative", "deathmatch", "team-deathmatch", "capture-the-plans"}
MAX_MAP_ARCHIVE = 64 * 1024 * 1024
MAX_MEMBER = 2 * 1024 * 1024
PARSERS = {"LEV": parse_lev, "O": parse_o, "INF": parse_inf, "GOL": parse_gol}
FACTIONS = {"rebel", "imperial"}
STANDING_CLEARANCE = 6.0


def require(condition, message):
    if not condition:
        raise ValueError(message)


def read_export_gob(stream, filename, names):
    archive = inspect_archive_stream(stream, filename, hash_entries=False)
    require(not archive["diagnostics"], "The editor GOB has an invalid or ambiguous member table")
    members = {}
    for entry in archive["entries"]:
        name = entry["name"].upper()
        if name in names:
            require(entry["size"] <= MAX_MEMBER, f"{name} exceeds the native map size limit")
            stream.seek(entry["offset"])
            members[name] = stream.read(entry["size"])
    return members


def read_native(source, names):
    if source.is_dir():
        members = {}
        for name in sorted(names):
            entry = source / name
            if entry.is_file():
                require(entry.stat().st_size <= MAX_MEMBER, f"{name} exceeds the native map size limit")
                members[name] = entry.read_bytes()
        return members
    if source.suffix.lower() == ".zip":
        with ZipFile(source) as bundle:
            archive = [entry for entry in bundle.infolist() if not entry.is_dir() and entry.filename.lower().endswith(".gob")]
            require(len(archive) == 1 and archive[0].file_size <= MAX_MAP_ARCHIVE,
                    "Select a TFE Project Export ZIP containing one GOB of up to 64 MiB")
            with BytesIO(bundle.read(archive[0])) as stream:
                return read_export_gob(stream, archive[0].filename, names)
    require(source.suffix.lower() == ".gob" and source.stat().st_size <= MAX_MAP_ARCHIVE,
            "Select a native map directory, GOB, or Project Export ZIP")
    with source.open("rb") as stream:
        return read_export_gob(stream, source.name, names)


def inside(x, z, sector):
    crossings = 0
    vertices = sector["vertices"]
    for wall in sector["walls"]:
        a, b = vertices[wall["left"]], vertices[wall["right"]]
        dx, dz = b["x"] - a["x"], b["z"] - a["z"]
        length = dx * dx + dz * dz
        if length:
            along = max(0, min(1, ((x - a["x"]) * dx + (z - a["z"]) * dz) / length))
            if (x - a["x"] - along * dx) ** 2 + (z - a["z"] - along * dz) ** 2 < 2.0 ** 2:
                return False
        if (a["z"] > z) != (b["z"] > z) and x < a["x"] + dx * (z - a["z"]) / dz:
            crossings += 1
    return crossings % 2 == 1


def reachable(start, sectors):
    known, queue = {start}, [start]
    for index in queue:
        for wall in sectors[index]["walls"]:
            peer = wall["adjoin"]
            if 0 <= peer < len(sectors) and peer not in known:
                queue.append(peer)
                known.add(peer)
    return known


def validate(source, metadata):
    require(metadata.get("format") == 1, "Map metadata must use format 1")
    require(re.fullmatch(r"[a-z0-9][a-z0-9-]{1,63}", metadata.get("id", "")), "Invalid stable map id")
    level = metadata.get("level", "")
    require(re.fullmatch(r"[A-Z0-9_-]{1,8}", level), "Use the native level's uppercase ID of up to eight characters")
    for field in ("name", "author", "description"):
        require(isinstance(metadata.get(field), str) and 0 < len(metadata[field].strip()) <= 256,
                f"Supply {field} as text of up to 256 characters")
    modes = metadata.get("modes", [])
    require(isinstance(modes, list) and modes and all(isinstance(mode, str) and mode in MODES for mode in modes)
            and len(set(modes)) == len(modes), "Select one or more distinct supported modes")
    maximum = metadata.get("maximum_players")
    recommended = metadata.get("recommended_players")
    limit = 8 if "cooperative" in modes else 32
    require(type(maximum) is int and type(recommended) is int and 2 <= recommended <= maximum <= limit,
            f"Recommend at least two players and limit capacity to {limit}")

    names = {f"{level}.{suffix}" for suffix in PARSERS}
    members = read_native(source, names)
    require(set(members) == names, "Missing native members: " + ", ".join(sorted(names - members.keys())))
    parsed = {suffix: parser(members[f"{level}.{suffix}"].decode("cp437"), f"{level}.{suffix}")
              for suffix, parser in PARSERS.items()}
    warnings = []
    for value in parsed.values():
        for issue in value["diagnostics"]:
            message = f"{value['source']} line {issue['line']} — {issue['message']}"
            require(issue.get("severity") != "error", message)
            warnings.append(message)

    require(parsed["O"]["level_name"].upper() == level and parsed["LEV"]["metadata"]["levelname"].upper() == level,
            "LEV and O level names must match the native file names")
    sectors = parsed["LEV"]["sectors"]
    by_name = {}
    for sector in sectors:
        name = sector["name"].casefold()
        if name:
            require(name not in by_name, f"Duplicate sector name {sector['name']}")
            by_name[name] = sector

    def named(name):
        require(isinstance(name, str) and name.casefold() in by_name, f"Unknown named sector {name!r}")
        return by_name[name.casefold()]

    spawns = metadata.get("spawns", [])
    require(isinstance(spawns, list) and len(spawns) <= 256, "Supply a list of at most 256 spawn candidates")
    counts = Counter()
    positions, spawn_sectors = set(), []
    for spawn in spawns:
        require(isinstance(spawn, dict), "Each spawn must be a map with sector, x, y, and z")
        sector = named(spawn.get("sector"))
        team = spawn.get("team", "shared")
        require(team in FACTIONS or team == "shared", "Invalid spawn team")
        coords = [spawn.get(axis) for axis in ("x", "y", "z")]
        require(all(type(value) in (int, float) and -32768 <= value < 32768 and isfinite(value) for value in coords),
                "Spawn coordinates must be finite native world coordinates")
        x, y, z = coords
        require(sector["ceiling_altitude"] + STANDING_CLEARANCE <= y <= sector["floor_altitude"] and
                abs(y - sector["floor_altitude"]) <= 2 and inside(x, z, sector) and
                not (sector["flags"][0] & (2 | 128 | 512 | 2048 | 4096)),
                f"Unsafe initial position in sector {sector['name']}")
        position = sector["id"], x, y, z
        require(position not in positions, "Duplicate spawn position")
        positions.add(position)
        spawn_sectors.append(sector["id"])
        counts[team] += 1
    require(len(spawns) >= 2, "Provide at least two safe spawn candidates")
    if len(spawns) < maximum:
        warnings.append(f"{len(spawns)} spawn candidates for capacity {maximum}")
    if "team-deathmatch" in modes and not counts["shared"] and any(not counts[team] for team in FACTIONS):
        raise ValueError("Team Deathmatch needs shared spawns or a spawn for each faction")

    if "cooperative" in modes:
        require(any(obj["player_start"] for obj in parsed["O"]["objects"]), "Co-op requires a native PLAYER object")
        target = named(metadata.get("extraction"))
        require(parsed["GOL"]["goals"] and all(goal["kind"] for goal in parsed["GOL"]["goals"]),
                "Co-op requires valid native GOL objective records")
        if not all(target["id"] in reachable(start, sectors) for start in spawn_sectors):
            warnings.append("An authored spawn has no topological route to the declared extraction")

    if "capture-the-plans" in modes:
        require(all(counts[team] for team in FACTIONS), "Capture the Plans needs explicit spawns for both factions")
        roles = [named(name) for name in ("Rebel_Base", "Imperial_Base", "Neutral_Plans")]
        require(not any(args and args[0].casefold() == "plans" for obj in parsed["O"]["objects"] for args in obj["logic"]),
                "Remove the O plans item. The match authority creates the neutral objective")
        if not all(roles[2]["id"] in reachable(base["id"], sectors) for base in roles[:2]):
            warnings.append("A base has no topological route to the neutral plans sector")

    return members, {"modes": modes, "capacity": maximum, "spawn_counts": dict(counts),
                     "sectors": len(sectors), "objects": len(parsed["O"]["objects"]), "warnings": warnings}


def export(destination, members, metadata, report):
    require(destination.name.endswith(".tfemap.zip"), "Choose a .tfemap.zip output path")
    manifest = {**metadata, "sha256": {name: sha256(data).hexdigest() for name, data in sorted(members.items())}}
    metadata_bytes = (json.dumps(manifest, sort_keys=True, indent=2) + "\n").encode("utf-8")
    with ZipFile(destination, "x", compression=ZIP_DEFLATED) as bundle:
        for name, data in sorted({**members, "multiplayer.json": metadata_bytes}.items()):
            info = ZipInfo(name)
            bundle.writestr(info, data, compress_type=ZIP_DEFLATED)
    report["output"] = str(destination)
    report["sha256"] = sha256(destination.read_bytes()).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("source", type=Path)
    parser.add_argument("metadata", type=Path)
    parser.add_argument("--output", type=Path, help="Write a new manually shareable .tfemap.zip after validation")
    args = parser.parse_args()
    try:
        require(args.metadata.stat().st_size <= 128 * 1024, "Map metadata exceeds 128 KiB")
        metadata = json.loads(args.metadata.read_text(encoding="utf-8"))
        require(isinstance(metadata, dict), "Map metadata must be a JSON object")
        members, report = validate(args.source.resolve(strict=True), metadata)
        if args.output:
            export(args.output.resolve(), members, metadata, report)
        print(json.dumps(report, indent=2))
    except (OSError, BadZipFile, ValueError, TypeError, IndexError, KeyError) as error:
        parser.exit(1, f"{error}\n")


if __name__ == "__main__":
    main()
