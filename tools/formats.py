"""Generic archive and source-text readers for Jedi-engine authoring formats."""

import argparse
from collections import Counter, defaultdict
from csv import Error as CsvError, reader as csv_reader
from dataclasses import dataclass
from hashlib import sha256
import json
from math import isfinite
from pathlib import Path
import re
from struct import Struct


_GOB_HEADER = Struct("<4sI")
_GOB_COUNT = Struct("<I")
_GOB_ENTRY = Struct("<II13s")
_LFD_ENTRY = Struct("<4s8sI")
_INVALID_NAME = re.compile(r'[<>:"/\\|?*\x00-\x1f]')
_WINDOWS_DEVICE = re.compile(r"(?:CON|PRN|AUX|NUL|CONIN\$|CONOUT\$|COM[1-9¹²³]|LPT[1-9¹²³])", re.I)
_BLOCK_COMMENT = re.compile(r'"[^"\r\n]*"|#[^\r\n]*|//[^\r\n]*|/\*[\s\S]*?(?:\*/|\Z)')
_FIELD = re.compile(r"(?<!\S)([A-Z][A-Z0-9_-]*)\s*:\s*", re.I)
_TOKEN = re.compile(r'"[^"\r\n]*"|\S+')
_NEWLINE = re.compile(r"\r\n|\r|\n")


def _safe_name(name):
    return (
        bool(name)
        and name == name.strip()
        and not name.endswith(".")
        and not _INVALID_NAME.search(name)
        and not _WINDOWS_DEVICE.fullmatch(name.split(".")[0].rstrip())
    )


def _archive_name(value):
    return value.split(b"\0", 1)[0].decode("cp437")


def _read_at(stream, offset, length):
    stream.seek(offset)
    data = stream.read(length)
    if len(data) != length:
        raise ValueError(f"Truncated archive at offset {offset}")
    return data


def _gob_entries(stream, length):
    magic, directory = _GOB_HEADER.unpack(_read_at(stream, 0, _GOB_HEADER.size))
    if magic != b"GOB\n" or not _GOB_HEADER.size <= directory <= length - _GOB_COUNT.size:
        raise ValueError("Invalid GOB header or directory offset")
    count, = _GOB_COUNT.unpack(_read_at(stream, directory, _GOB_COUNT.size))
    directory += _GOB_COUNT.size
    if count > (length - directory) // _GOB_ENTRY.size:
        raise ValueError("GOB directory extends beyond the archive")
    for index in range(count):
        position = directory + index * _GOB_ENTRY.size
        offset, size, name_field = _GOB_ENTRY.unpack(_read_at(stream, position, _GOB_ENTRY.size))
        if not _GOB_HEADER.size <= offset <= directory - _GOB_COUNT.size or size > directory - _GOB_COUNT.size - offset:
            raise ValueError(f"GOB entry {index} extends beyond the payload area")
        yield {"name": _archive_name(name_field), "offset": offset, "size": size}


def _lfd_entries(stream, length):
    first = _read_at(stream, 0, _LFD_ENTRY.size)
    first_type, _, directory_size = _LFD_ENTRY.unpack(first)
    position = 0
    index_count = None
    if first_type == b"RMAP":
        if directory_size % _LFD_ENTRY.size or directory_size > length - _LFD_ENTRY.size:
            raise ValueError("Invalid LFD resource directory size")
        index_count = directory_size // _LFD_ENTRY.size
        position = _LFD_ENTRY.size + directory_size

    index = 0
    while position < length:
        record = _read_at(stream, position, _LFD_ENTRY.size)
        if index_count is not None:
            index_offset = (index + 1) * _LFD_ENTRY.size
            if index >= index_count or record != _read_at(stream, index_offset, _LFD_ENTRY.size):
                raise ValueError(f"LFD resource directory disagrees with record {index}")
        type_field, name_field, size = _LFD_ENTRY.unpack(record)
        offset = position + _LFD_ENTRY.size
        if size > length - offset:
            raise ValueError(f"LFD record {index} extends beyond the archive")
        name = _archive_name(name_field)
        kind = _archive_name(type_field)
        if not name or not kind:
            raise ValueError(f"LFD record {index} has no name or type")
        yield {"name": f"{name}.{kind}", "resource_name": name, "type": kind, "offset": offset, "size": size}
        position = offset + size
        index += 1
    if index_count is not None and index_count != index:
        raise ValueError("LFD directory lists records that are absent")


def _range_hash(stream, offset, length, output=None):
    digest = sha256()
    stream.seek(offset)
    remaining = length
    while remaining:
        chunk = stream.read(min(remaining, 1024 * 1024))
        if not chunk:
            raise ValueError(f"Archive changed or ended during read at offset {stream.tell()}")
        digest.update(chunk)
        if output is not None:
            output.write(chunk)
        remaining -= len(chunk)
    return digest.hexdigest()


def inspect_archive_stream(stream, source, *, hash_entries=True):
    """Inspect a seekable stream with a bounded archive as its logical file."""
    path = Path(source)
    length = stream.seek(0, 2)
    magic = _read_at(stream, 0, 4)
    if magic == b"GOB\n" or path.suffix.lower() == ".gob":
        kind = "GOB"
        entries = list(_gob_entries(stream, length))
    elif magic == b"RMAP" or path.suffix.lower() == ".lfd":
        kind = "LFD"
        entries = list(_lfd_entries(stream, length))
    else:
        raise ValueError(f"Unknown archive format for {path.name}")

    names = Counter(entry["name"].casefold() for entry in entries)
    diagnostics = []
    for index, entry in enumerate(entries):
        if hash_entries:
            entry["sha256"] = _range_hash(stream, entry["offset"], entry["size"])
        if not _safe_name(entry["name"]):
            diagnostics.append({"entry": index, "code": "unsafe_name", "name": entry["name"]})
        if names[entry["name"].casefold()] > 1:
            diagnostics.append({"entry": index, "code": "duplicate_name", "name": entry["name"]})
    return {
        "archive": path.name,
        "format": kind,
        "size": length,
        "sha256": _range_hash(stream, 0, length),
        "entries": entries,
        "diagnostics": diagnostics,
    }


def inspect_archive(path):
    """Read metadata and hashes without writing archive payloads."""
    path = Path(path)
    with path.open("rb") as stream:
        return inspect_archive_stream(stream, path)


def extract_archive(path, output_dir):
    """Extract an authorized archive into a fresh directory without overwrites."""
    path = Path(path)
    destination = Path(output_dir)
    with path.open("rb") as stream:
        manifest = inspect_archive_stream(stream, path)
        if manifest["diagnostics"]:
            issue = manifest["diagnostics"][0]
            raise ValueError(f"Archive contains an unsafe or ambiguous name {issue['name']!r}")

        destination.mkdir()
        written = []
        try:
            for entry in manifest["entries"]:
                target = destination / entry["name"]
                with target.open("xb") as output:
                    written.append(target)
                    digest = _range_hash(stream, entry["offset"], entry["size"], output)
                if digest != entry["sha256"]:
                    raise ValueError(f"Archive entry changed during extraction: {entry['name']}")
        except BaseException:
            for target in written:
                target.unlink()
            destination.rmdir()
            raise
    return {**manifest, "extracted": [entry["name"] for entry in manifest["entries"]]}


@dataclass(frozen=True)
class _Line:
    number: int
    raw: str
    text: str

    def reference(self):
        return {"line": self.number, "raw": self.raw}


class _Text:
    def __init__(self, text, source, kind=None, expected_version=None):
        self.source = source
        self.kind = kind
        self.diagnostics = []
        text = text.removeprefix("\ufeff").removesuffix("\x1a")

        def mask_comment(match):
            value = match.group()
            if value.startswith('"'):
                return value
            if value.startswith("/*") and not value.endswith("*/"):
                line = len(_NEWLINE.split(text[:match.start()]))
                raise ValueError(f"{source}:{line}: Unterminated block comment")
            return "".join(char if char in "\r\n" else " " for char in value)

        cleaned = _BLOCK_COMMENT.sub(mask_comment, text)
        self.lines = [
            _Line(number, raw, line.strip())
            for number, (raw, line) in enumerate(zip(_NEWLINE.split(text), _NEWLINE.split(cleaned)), 1)
            if line.strip()
        ]
        self.position = 0
        if kind is None:
            return
        line, version = self.take(kind)
        versions = version.split()
        if len(versions) != 1 or not re.fullmatch(r"[0-9]+\.[0-9]+", versions[0]):
            self.fail(line, f"Expected a {kind} version number")
        self.version = versions[0]
        if self.version != expected_version:
            self.issue(line, "version", f"Expected {kind} {expected_version}, found {self.version}")

    def fail(self, line, message):
        place = line.number if line else "EOF"
        raise ValueError(f"{self.source}:{place}: {message}")

    def issue(self, line, code, message, severity="warning"):
        reference = line.reference() if isinstance(line, _Line) else {k: line[k] for k in ("line", "raw") if k in line}
        self.diagnostics.append({"source": self.source, **reference, "severity": severity, "code": code, "message": message})

    @staticmethod
    def key(label):
        return re.compile(r"\s+".join(label.split()) + r"(?:\s*:\s*|\s+|$)(.*)", re.I)

    def peek(self, label):
        return self.position < len(self.lines) and bool(self.key(label).fullmatch(self.lines[self.position].text))

    def next(self):
        if self.position == len(self.lines):
            return None
        line = self.lines[self.position]
        self.position += 1
        return line

    def take(self, label):
        line = self.next()
        match = self.key(label).fullmatch(line.text) if line else None
        if not match:
            self.fail(line, f"Expected {label}")
        return line, match.group(1)

    def values(self, line, text, *converters):
        tokens = text.split()
        if len(tokens) != len(converters):
            self.fail(line, f"Expected {len(converters)} field values, found {len(tokens)}")
        try:
            values = [convert(token) for convert, token in zip(converters, tokens)]
            if any(isinstance(value, float) and not isfinite(value) for value in values):
                raise ValueError("nonfinite number")
        except (ValueError, OverflowError):
            self.fail(line, f"Invalid field values {text!r}")
        return values

    def count(self, label):
        line, raw_count = self.take(label)
        count, = self.values(line, raw_count, int)
        if count < 0 or count > len(self.lines) - self.position:
            self.fail(line, f"Invalid {label} count {count}")
        return count

    def drain(self):
        while line := self.next():
            self.issue(line, "unknown_record", "Unrecognized source record")


def _named_fields(document, line, text):
    matches = list(_FIELD.finditer(text))
    if not matches or matches[0].start():
        document.fail(line, "Expected named fields")
    fields = {}
    for index, match in enumerate(matches):
        key = match.group(1).lower()
        end = matches[index + 1].start() if index + 1 < len(matches) else len(text)
        if key in fields:
            document.fail(line, f"Duplicate {key.upper()} field")
        fields[key] = text[match.end():end].strip()
    return fields


def _texture(document, line, raw_value, sign=False):
    names = ("index", "offset_x", "offset_y")
    types = (int, float, float)
    if not sign:
        names += ("flags",)
        types += (int,)
    return dict(zip(names, document.values(line, raw_value, *types)))


def _wall(document, wall_id):
    line, text = document.take("WALL")
    fields = _named_fields(document, line, text)
    wall = {"id": wall_id, **line.reference()}
    schema = {
        "left": (int,), "right": (int,), "mid": None, "top": None, "bot": None, "sign": None,
        "adjoin": (int,), "mirror": (int,), "walk": (int,), "flags": (int, int, int), "light": (int,),
    }
    for name, types in schema.items():
        if name not in fields:
            document.fail(line, f"Missing wall field {name.upper()}")
        value = fields.pop(name)
        if types is None:
            wall[name] = _texture(document, line, value, sign=name == "sign")
        else:
            values = document.values(line, value, *types)
            wall[name] = values[0] if len(types) == 1 else values
    if fields:
        wall["unknown_fields"] = fields
        document.issue(line, "unknown_wall_fields", f"Unrecognized wall fields: {', '.join(fields)}")
    return wall


def _vertex(document, vertex_id):
    line = document.next()
    if line is None:
        document.fail(line, "Expected vertex")
    fields = _named_fields(document, line, line.text)
    if not {"x", "z"}.issubset(fields):
        document.fail(line, "Expected vertex coordinates X and Z")
    x, = document.values(line, fields.pop("x"), float)
    z, = document.values(line, fields.pop("z"), float)
    vertex = {"id": vertex_id, "x": x, "z": z, **line.reference()}
    if fields:
        vertex["unknown_fields"] = fields
        document.issue(line, "unknown_vertex_fields", f"Unrecognized vertex fields: {', '.join(fields)}")
    return vertex


def _sector(document):
    line, value = document.take("SECTOR")
    index, = document.values(line, value, int)
    sector = {"id": index, **line.reference(), "field_sources": {}}
    schema = {
        "NAME": "name", "AMBIENT": ("ambient", int),
        "FLOOR TEXTURE": "floor_texture", "FLOOR ALTITUDE": ("floor_altitude", float),
        "CEILING TEXTURE": "ceiling_texture", "CEILING ALTITUDE": ("ceiling_altitude", float),
        "SECOND ALTITUDE": ("second_altitude", float), "FLAGS": ("flags", int, int, int), "LAYER": ("layer", int),
    }
    while not document.peek("VERTICES"):
        for label, spec in schema.items():
            if document.peek(label):
                entry, raw_value = document.take(label)
                name = spec if isinstance(spec, str) else spec[0]
                if name in sector:
                    document.fail(entry, f"Duplicate sector field {label}")
                if label == "NAME":
                    sector[name] = raw_value.strip('"')
                elif isinstance(spec, str):
                    sector[name] = _texture(document, entry, raw_value)
                else:
                    values = document.values(entry, raw_value, *spec[1:])
                    sector[name] = values[0] if len(values) == 1 else values
                sector["field_sources"][name] = entry.reference()
                break
        else:
            entry = document.next()
            if entry is None or document.key("SECTOR").fullmatch(entry.text):
                document.fail(entry, "Expected VERTICES in sector")
            document.issue(entry, "unknown_sector_field", "Unrecognized sector field")
    for label, spec in schema.items():
        name = spec if isinstance(spec, str) else spec[0]
        if name not in sector:
            document.fail(line, f"Missing sector field {label}")
    sector["vertices"] = [_vertex(document, index) for index in range(document.count("VERTICES"))]
    sector["walls"] = [_wall(document, index) for index in range(document.count("WALLS"))]
    sector["sky"] = bool(sector["flags"][0] & 1)
    sector["pit"] = bool(sector["flags"][0] & 128)
    sector["damage_flags"] = sector["flags"][0] & (2048 | 4096)
    return sector


def _sector_graph(document, sectors, textures):
    by_id = {}
    for sector in sectors:
        if sector["id"] in by_id:
            document.fail(_Line(sector["line"], sector["raw"], ""), f"Duplicate sector ID {sector['id']}")
        by_id[sector["id"]] = sector

    def check_texture(record, texture):
        if not -1 <= texture["index"] < len(textures):
            document.issue(record, "texture_index", f"Invalid texture index {texture['index']}", "error")

    edges = []
    for sector in sectors:
        imbalance = Counter()
        if sector["floor_altitude"] < sector["ceiling_altitude"]:
            document.issue(sector, "inverted_heights", "Floor is above ceiling in source Y coordinates", "error")
        check_texture(sector["field_sources"]["floor_texture"], sector["floor_texture"])
        check_texture(sector["field_sources"]["ceiling_texture"], sector["ceiling_texture"])
        for wall in sector["walls"]:
            left, right = wall["left"], wall["right"]
            if not (0 <= left < len(sector["vertices"]) and 0 <= right < len(sector["vertices"])):
                document.issue(wall, "wall_vertex", "Wall references a missing vertex", "error")
            else:
                imbalance[left] += 1
                imbalance[right] -= 1
                start = sector["vertices"][left]
                end = sector["vertices"][right]
                if (start["x"], start["z"]) == (end["x"], end["z"]):
                    document.issue(wall, "zero_length_wall", "Wall endpoints occupy the same coordinates", "error")
            for slot in ("mid", "top", "bot", "sign"):
                check_texture(wall, wall[slot])
            adjoin, mirror, walk = wall["adjoin"], wall["mirror"], wall["walk"]
            if walk != -1 and walk not in by_id:
                document.issue(wall, "walk_reference", f"Walk references missing sector {walk}")
            if adjoin == -1 and mirror == -1:
                continue
            target = by_id.get(adjoin)
            if target is None or not 0 <= mirror < len(target["walls"]):
                document.issue(wall, "adjoin_reference", "Adjoin or mirror reference is invalid", "error")
                continue
            reciprocal = target["walls"][mirror]
            is_reciprocal = reciprocal["adjoin"] == sector["id"] and reciprocal["mirror"] == wall["id"]
            edges.append({"sector": sector["id"], "wall": wall["id"], "target_sector": adjoin, "target_wall": mirror,
                          "walk": walk, "reciprocal": is_reciprocal})
            if not is_reciprocal:
                document.issue(wall, "nonreciprocal_adjoin", f"Sector {adjoin} wall {mirror} does not point back")
        if any(imbalance.values()):
            document.issue(sector, "open_boundary", "Wall ordering has unmatched endpoints", "error")
    return {"nodes": [{"sector": sector["id"], "name": sector["name"]} for sector in sectors], "edges": edges}


def parse_lev(text, source="<string>"):
    """Read the LEV 2.1 geometry and directed sector links without unit changes."""
    document = _Text(text, source, "LEV", "2.1")
    metadata = {}
    while not document.peek("TEXTURES"):
        for key in ("LEVELNAME", "PALETTE", "MUSIC", "PARALLAX"):
            if document.peek(key):
                line, value = document.take(key)
                if key.lower() in metadata:
                    document.fail(line, f"Duplicate header field {key}")
                metadata[key.lower()] = document.values(line, value, float, float) if key == "PARALLAX" else value.strip('"')
                break
        else:
            line = document.next()
            if line is None or document.key("NUMSECTORS").fullmatch(line.text):
                document.fail(line, "Expected TEXTURES table")
            document.issue(line, "unknown_header", "Unrecognized LEV header field")

    textures = [document.take("TEXTURE")[1].strip('"') for _ in range(document.count("TEXTURES"))]
    sectors = [_sector(document) for _ in range(document.count("NUMSECTORS"))]
    graph = _sector_graph(document, sectors, textures)
    document.drain()
    return {"format": "LEV", "source": source, "version": document.version, "metadata": metadata,
            "textures": textures, "sectors": sectors, "sector_graph": graph, "diagnostics": document.diagnostics}


def _command(line):
    match = re.fullmatch(r"([^\s:]+)(?:\s*:\s*|\s+|$)(.*)", line.text)
    name, arguments = match.groups() if match else (line.text, "")
    return {"command": name.lower(), "arguments": _TOKEN.findall(arguments), **line.reference()}


def _sequence(document, *, recover_at_item=False):
    document.take("SEQ")
    commands = []
    next_record = "CLASS" if document.kind == "O" else "ITEM"
    while not document.peek("SEQEND"):
        if recover_at_item and (document.peek("ITEM") or document.position == len(document.lines)):
            document.issue(document.lines[document.position - 1], "unterminated_inf_sequence",
                           "Sequence ended without SEQEND", "error")
            return commands
        line = document.next()
        if line is None or document.key(next_record).fullmatch(line.text):
            document.fail(line, "Expected SEQEND")
        commands.append(_command(line))
    document.take("SEQEND")
    return commands


_OBJECT_TABLES = {"3d": "pods", "sprite": "sprs", "frame": "fmes", "sound": "sounds"}
_OBJECT_OPTIONS = {
    "logic", "type", "eye", "boss", "radius", "height", "delay", "interval", "min_dist", "max_dist",
    "max_alive", "num_terminate", "wander_time", "master", "flags", "d_pitch", "d_yaw", "d_roll",
    "vue", "vue_append", "pause", "frame_rate",
}


def parse_o(text, source="<string>"):
    """Read object tables, placements, orientations, difficulty and raw logic."""
    document = _Text(text, source, "O", "1.1")
    _, level_name = document.take("LEVELNAME")
    tables = {}
    for collection, name in (("PODS", "POD"), ("SPRS", "SPR"), ("FMES", "FME"), ("SOUNDS", "SOUND")):
        tables[collection.lower()] = [document.take(name)[1].strip('"') for _ in range(document.count(collection))]

    objects = []
    types = {"data": int, "x": float, "y": float, "z": float, "pch": float, "yaw": float, "rol": float, "diff": int}
    for index in range(document.count("OBJECTS")):
        line = document.next()
        if line is None:
            document.fail(line, "Expected object placement")
        fields = _named_fields(document, line, line.text)
        if not fields.get("class") or not set(types).issubset(fields):
            document.fail(line, "Object placement is missing a required field")
        object_class = fields.pop("class")
        item = {"id": index, "class": object_class, **line.reference()}
        for name, convert in types.items():
            item[name], = document.values(line, fields.pop(name), convert)
        if fields:
            item["unknown_fields"] = fields
            document.issue(line, "unknown_object_fields", f"Unrecognized object fields: {', '.join(fields)}")
        item["sequence"] = _sequence(document) if document.peek("SEQ") else []
        item["logic"] = [command["arguments"] for command in item["sequence"] if command["command"] in ("logic", "type")]
        item["player_start"] = any(args and args[0].strip('"').casefold() == "player" for args in item["logic"])
        item["asset"] = None
        table = _OBJECT_TABLES.get(object_class.casefold())
        if table:
            if 0 <= item["data"] < len(tables[table]):
                item["asset"] = tables[table][item["data"]]
            else:
                document.issue(line, "object_asset", f"Invalid {table} asset index {item['data']}", "error")
        elif object_class.casefold() not in ("spirit", "safe"):
            document.issue(line, "unknown_object_class", f"Unrecognized object class {object_class!r}")
        for command in item["sequence"]:
            if command["command"] not in _OBJECT_OPTIONS:
                document.issue(command, "unknown_object_directive", "Unrecognized object directive")
        objects.append(item)
    document.drain()
    return {"format": "O", "source": source, "version": document.version, "level_name": level_name,
            "tables": tables, "objects": objects, "diagnostics": document.diagnostics}


_INF_CLASSES = {"elevator", "trigger", "teleporter"}
_INF_COMMANDS = {
    "class", "stop", "message", "client", "target", "slave", "adjoin", "page", "text", "texture",
    "master", "eventmask", "event_mask", "event", "entitymask", "entity_mask", "speed", "start",
    "center", "angle", "key", "flags",
    "sound", "object_mask", "amb_sound",
}


def parse_inf(text, source="<string>", *, recover=False):
    """Read INF syntax and source locations while leaving commands unevaluated."""
    document = _Text(text, source, "INF", "1.0")
    _, level_name = document.take("LEVELNAME")
    count_line, field = document.take("ITEMS")
    declared, = document.values(count_line, field, int)
    if declared < 0 or (not recover and declared > len(document.lines) - document.position):
        document.fail(count_line, f"Invalid ITEMS count {declared}")
    items = []
    limit = len(document.lines) if recover else declared
    for index in range(limit):
        if recover and not document.peek("ITEM"):
            break
        header, _ = document.take("ITEM")
        fields = _named_fields(document, header, header.text)
        kind = fields.pop("item")
        name = fields.pop("name", "").strip('"')
        number = fields.pop("num", None)
        wall = document.values(header, number, int)[0] if number is not None else None
        item = {"id": index, "kind": kind, "name": name, "wall": wall, **header.reference()}
        if fields:
            item["unknown_fields"] = fields
            document.issue(header, "unknown_inf_header_fields", f"Unrecognized INF item fields: {', '.join(fields)}")
        if kind.casefold() not in ("line", "sector", "level"):
            document.issue(header, "unknown_inf_kind", f"Unrecognized INF item kind {kind!r}")
        item["commands"] = _sequence(document, recover_at_item=recover)
        active_class = None
        for command in item["commands"]:
            name = command["command"]
            if name == "class":
                active_class = [value.casefold() for value in command["arguments"]]
                if not active_class or active_class[0] not in _INF_CLASSES:
                    document.issue(command, "unknown_inf_class", "Unrecognized INF class")
            elif name not in _INF_COMMANDS:
                document.issue(command, "unknown_inf_command", "Unrecognized INF command")
            command["class"] = active_class
        items.append(item)
    if len(items) != declared:
        document.issue(count_line, "inf_item_count_mismatch",
                       f"Declared {declared} items and read {len(items)} records")
    document.drain()
    return {"format": "INF", "source": source, "version": document.version, "level_name": level_name,
            "declared_items": declared, "items": items, "diagnostics": document.diagnostics}


def parse_gol(text, source="<string>"):
    """Read numbered item and trigger goals, retaining unknown records."""
    document = _Text(text, source, "GOL", "1.0")
    goals = []
    goal_ids = set()
    while line := document.next():
        if not document.key("GOAL").fullmatch(line.text):
            document.issue(line, "unknown_goal_record", "Unrecognized goal record")
            continue
        fields = _named_fields(document, line, line.text)
        index, = document.values(line, fields.pop("goal"), int)
        if index < 0 or index in goal_ids:
            document.fail(line, f"Invalid or duplicate goal index {index}")
        goal_ids.add(index)
        kind = None
        reference = None
        recognized = {"item", "trig"} & fields.keys()
        if len(recognized) == 1:
            kind = recognized.pop()
            reference, = document.values(line, fields.pop(kind), int)
        else:
            document.issue(line, "unresolved_goal", "Goal needs exactly one ITEM or TRIG reference")
        goal = {"id": index, "kind": kind, "reference": reference, **line.reference()}
        if fields:
            goal["unknown_fields"] = fields
            document.issue(line, "unknown_goal_fields", f"Unrecognized goal fields: {', '.join(fields)}")
        goals.append(goal)
    return {"format": "GOL", "source": source, "version": document.version, "goals": goals,
            "diagnostics": document.diagnostics}


def parse_campaign(text, source="<string>"):
    """Read an ordered LVL manifest without relying on the named file paths."""
    document = _Text(text, source)
    entries = []
    ids = set()
    for order in range(1, document.count("LEVELS") + 1):
        line = document.next()
        try:
            fields = next(csv_reader([line.text], skipinitialspace=True, strict=True))
        except CsvError:
            document.fail(line, "Malformed level manifest entry")
        if len(fields) < 2:
            document.fail(line, "Expected a level title and identifier")
        title, identifier, *parameters = (value.strip() for value in fields)
        if not title or not re.fullmatch(r"[A-Za-z0-9_-]+", identifier):
            document.fail(line, "Invalid level title or identifier")
        normalized = identifier.casefold()
        if normalized in ids:
            document.fail(line, f"Duplicate level identifier {identifier}")
        ids.add(normalized)
        entries.append({"order": order, "title": title, "mission_id": identifier,
                        "parameters": parameters, **line.reference()})
    document.drain()
    return {"format": "LVL", "source": source, "levels": entries, "diagnostics": document.diagnostics}


def _event_graph(geometry, events, goals):
    sectors = defaultdict(list)
    for sector in geometry["sectors"]:
        if sector["name"]:
            sectors[sector["name"].casefold()].append(sector)
    items = events["items"] if events else []
    goal_records = goals["goals"] if goals else []
    by_trigger = defaultdict(list)
    for goal in goal_records:
        if goal["kind"] == "trig":
            by_trigger[goal["reference"]].append(goal["id"])

    def resolve(label, wall):
        return [sector["id"] for sector in sectors[label.casefold()] if wall is None or 0 <= wall < len(sector["walls"])]

    graph_items = []
    for item in items:
        graph_items.append({"item": item["id"], "name": item["name"], "wall": item["wall"],
                            "sectors": resolve(item["name"], item["wall"])})

    def add_target(edges, item_id, command, token, wall=None):
        token = token.strip('"')
        match = re.fullmatch(r"(.+?)\((-?\d+)\)", token)
        if match:
            token, number = match.groups()
            wall = int(number)
        edge = {"item": item_id, "line": command["line"], "relationship": command["command"], "target": token,
                "wall": wall, "sectors": resolve(token, wall)}
        if token.casefold() == "system":
            edge["system"] = True
        edges.append(edge)

    edges = []
    for item in items:
        for command in item["commands"]:
            name = command["command"]
            args = command["arguments"]
            cls = command["class"] or []
            if name in ("client", "slave", "target") and args:
                add_target(edges, item["id"], command, args[0])
            if name == "adjoin" and len(args) >= 5 and all(re.fullmatch(r"-?\d+", args[i]) for i in (2, 4)):
                add_target(edges, item["id"], command, args[1], int(args[2]))
                add_target(edges, item["id"], command, args[3], int(args[4]))
            if name == "message" and args:
                message = args
                if cls[:1] == ["elevator"] and len(args) >= 2:
                    add_target(edges, item["id"], command, args[1])
                    message = args[2:]
                if len(message) >= 2 and message[0].casefold() == "complete" and re.fullmatch(r"-?\d+", message[1]):
                    trigger = int(message[1])
                    edges.append({"item": item["id"], "line": command["line"], "relationship": "goal_trigger",
                                  "trigger": trigger, "goals": by_trigger[trigger]})
    return {"items": graph_items, "goals": goal_records, "edges": edges}


def _read_source(path):
    path = Path(path)
    raw = path.read_bytes()
    try:
        text = raw.decode("utf-8-sig")
        encoding = "utf-8-sig" if raw.startswith(b"\xef\xbb\xbf") else "utf-8"
    except UnicodeDecodeError:
        text = raw.decode("cp437")
        encoding = "cp437"
    return text, {"name": path.name, "size": len(raw), "sha256": sha256(raw).hexdigest(), "encoding": encoding}


def parse_mission(lev_path, o_path=None, inf_path=None, gol_path=None, campaign_path=None):
    """Combine related authoring files into a versioned inspection document."""
    sources = {}
    records = {}
    diagnostics = []
    inputs = (("geometry", lev_path, parse_lev), ("objects", o_path, parse_o),
              ("events", inf_path, parse_inf), ("goals", gol_path, parse_gol))
    for name, path, parser in inputs:
        if path is None:
            records[name] = None
            continue
        text, metadata = _read_source(path)
        sources[name] = metadata
        result = parser(text, metadata["name"])
        records[name] = result
        diagnostics.extend(result["diagnostics"])

    geometry = records["geometry"]
    mission_id = geometry["metadata"].get("levelname") or Path(lev_path).stem
    campaign_order = None
    if campaign_path is not None:
        text, metadata = _read_source(campaign_path)
        sources["campaign"] = metadata
        campaign = parse_campaign(text, metadata["name"])
        diagnostics.extend(campaign["diagnostics"])
        entry = next((entry for entry in campaign["levels"] if entry["mission_id"].casefold() == mission_id.casefold()), None)
        if entry is not None:
            campaign_order = entry["order"]
        else:
            diagnostics.append({"source": metadata["name"], "severity": "warning", "code": "mission_id_missing",
                                "message": f"The campaign manifest has no entry for {mission_id!r}"})
    for name in ("objects", "events"):
        if records[name] and records[name]["level_name"].casefold() != mission_id.casefold():
            diagnostics.append({"source": sources[name]["name"], "severity": "warning", "code": "mission_id_mismatch",
                                "message": f"Level name {records[name]['level_name']!r} differs from {mission_id!r}"})
    return {"schema_version": 1, "mission_id": mission_id, "campaign_order": campaign_order, "sources": sources, **records,
            "sector_graph": geometry["sector_graph"],
            "event_graph": _event_graph(geometry, records["events"], records["goals"]), "diagnostics": diagnostics}


def main(argv=None):
    options = argparse.ArgumentParser(description=__doc__)
    output_option = argparse.ArgumentParser(add_help=False)
    output_option.add_argument("--out", type=Path, help="Write JSON to a new file instead of stdout")
    commands = options.add_subparsers(dest="command", required=True)

    inspect = commands.add_parser("inspect", parents=[output_option], help="Report GOB or LFD metadata and hashes")
    inspect.add_argument("archive", type=Path)
    extract = commands.add_parser("extract", parents=[output_option], help="Unpack an authorized archive")
    extract.add_argument("archive", type=Path)
    extract.add_argument("destination", type=Path, help="New directory for the extracted files")

    mission = commands.add_parser("mission", parents=[output_option], help="Inspect related LEV, O, INF and GOL files")
    mission.add_argument("lev", type=Path)
    mission.add_argument("--objects", type=Path, metavar="O")
    mission.add_argument("--events", type=Path, metavar="INF")
    mission.add_argument("--goals", type=Path, metavar="GOL")
    mission.add_argument("--campaign", type=Path, metavar="LVL")
    campaign = commands.add_parser("campaign", parents=[output_option], help="Inspect levels in an LVL manifest")
    campaign.add_argument("lvl", type=Path)

    args = options.parse_args(argv)
    try:
        if args.command == "inspect":
            report = inspect_archive(args.archive)
        elif args.command == "extract":
            if args.out is not None and args.out.exists():
                raise FileExistsError(f"Report already exists: {args.out}")
            report = extract_archive(args.archive, args.destination)
        elif args.command == "mission":
            report = parse_mission(args.lev, args.objects, args.events, args.goals, args.campaign)
        else:
            source, metadata = _read_source(args.lvl)
            report = {**parse_campaign(source, metadata["name"]), "source_file": metadata}

        body = json.dumps(report, indent=2, allow_nan=False)
        if args.out is None:
            print(body)
        else:
            with args.out.open("x", encoding="utf-8", newline="\n") as output:
                output.write(body + "\n")
    except (OSError, ValueError) as error:
        options.exit(2, f"{options.prog}: {error}\n")
    return int(any(issue.get("severity", "error") == "error" for issue in report["diagnostics"]))


if __name__ == "__main__":
    raise SystemExit(main())
