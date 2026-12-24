"""Build the original Imperial Data Complex arena from its authored room plan."""
import argparse
from dataclasses import dataclass
from pathlib import Path

LEVEL = "COOPDC"
TEXTURES = ("IF3.BM", "IPSEC1.BM", "IPSQAR2.BM", "IPSQUAR1.BM", "IPSEC3.BM")
X = (-158, -112, -72, -32, 32, 72, 112, 158)
TIER_ALIAS = {"Engineering": "Eng", "Data": "Data", "Command": "Cmd"}


@dataclass(frozen=True)
class Room:
    name: str
    x0: int
    z0: int
    x1: int
    z1: int
    floor: int
    ceiling: int
    ambient: int
    surface: int
    wall: int
    door: bool = False

    @property
    def vertices(self):
        return [(self.x0, self.z0), (self.x0, self.z1), (self.x1, self.z1), (self.x1, self.z0)]

    @property
    def center(self):
        return (self.x0 + self.x1) // 2, self.floor, (self.z0 + self.z1) // 2


def arena():
    rooms = []
    lifts = []
    doors = []
    addresses = set()

    def add(name, col, z0, z1, floor, ceiling, light, surface, wall, door=False):
        # Native INF address lookup stores and compares the first 16 characters.
        if len(name) > 16 or name.casefold() in addresses:
            raise ValueError(f"Invalid or duplicate native sector address {name!r}")
        addresses.add(name.casefold())
        rooms.append(Room(name, X[col], z0, X[col + 1], z1, floor, ceiling, light, surface, wall, door))
        return name

    tiers = [
        ("Engineering", -132, -64, 16, 15, 0, 1),
        ("Data", -30, 30, 0, 23, 2, 4),
        ("Command", 64, 132, -16, 21, 1, 4),
    ]
    for tag, near, far, floor, light, tile, wall in tiers:
        for col in range(7):
            given = {0: "Rebel_Base", 3: "Neutral_Plans", 6: "Imperial_Base"}.get(col) if tag == "Data" else None
            name = given or f"{tag}_{col}"
            add(name, col, near, far, floor, floor - (22 if col == 3 else 15),
                light + (3 if col in (0, 3, 6) else 0), tile, wall)

    # Two side lift shafts and two stair routes across each change in level.
    for before, after, start, end, bottom in (
        ("Engineering", "Data", -64, -30, 16), ("Data", "Command", 30, 64, 0)
    ):
        for col in (1, 5):
            name = add(f"Lift_{TIER_ALIAS[before]}_{col}", col, start, end, bottom, bottom - 33, 20, 3, 1)
            lifts.append((name, f"{before}_{col}", f"{after}_{col}"))
        for col in (2, 4):
            width = end - start
            for step in range(8):
                z0, z1 = start + step * width // 8, start + (step + 1) * width // 8
                floor = bottom - (step + 1) * 2
                add(f"Stair_{TIER_ALIAS[before]}_{col}_{step}", col, z0, z1, floor, floor - 17, 19, 3, 4)

    # Parallel rear galleries with narrow, switch-operated security thresholds.
    for tag, outside, floor, light, inward in (
        ("Engineering", -176, 16, 12, -132), ("Command", 176, -16, 25, 132)
    ):
        direction = 1 if outside > inward else -1
        threshold = inward + direction * 8
        for col in range(1, 6):
            # The two end shutters can be closed while the middle bypass stays open.
            short0, short1 = sorted((threshold, inward))
            long0, long1 = sorted((outside, threshold))
            is_door = col in (1, 5)
            name = add(f"{TIER_ALIAS[tag]}_Gate_{col}", col, short0, short1, floor, floor if is_door else floor - 16,
                       light + 4, 3, 4, is_door)
            gallery = add(f"{TIER_ALIAS[tag]}_Gallery_{col}", col, long0, long1, floor, floor - 17, light, 0, 1)
            if is_door:
                doors.append((name, f"{tag}_{col}", gallery))
    return rooms, lifts, doors


def geometry(rooms):
    edges = {}
    for index, room in enumerate(rooms):
        for wall, left in enumerate(room.vertices):
            right = room.vertices[(wall + 1) % 4]
            assert (left, right) not in edges
            edges[left, right] = index, wall

    lines = ["LEV 2.1", f"LEVELNAME {LEVEL}", "PALETTE SECBASE.PAL", "MUSIC AVENGE.GMD",
             "PARALLAX 1024 1024", f"TEXTURES {len(TEXTURES)}",
             *[f"TEXTURE: {texture}" for texture in TEXTURES], f"NUMSECTORS {len(rooms)}"]
    for index, room in enumerate(rooms):
        lines.extend((f"SECTOR {index}", f"NAME {room.name}", f"AMBIENT {room.ambient}",
                      f"FLOOR TEXTURE {room.surface} 0 0 0", f"FLOOR ALTITUDE {room.floor}",
                      "CEILING TEXTURE 3 0 0 0", f"CEILING ALTITUDE {room.ceiling}",
                      "SECOND ALTITUDE 0", "FLAGS 0 0 0",
                      "LAYER 0", "VERTICES 4"))
        lines.extend(f"X: {x} Z: {z}" for x, z in room.vertices)
        lines.append("WALLS 4")
        for wall, left in enumerate(room.vertices):
            next_wall = (wall + 1) % 4
            right = room.vertices[next_wall]
            adjoin, mirror = edges.get((right, left), (-1, -1))
            middle = room.wall if adjoin < 0 else -1
            lines.append(f"WALL LEFT: {wall} RIGHT: {next_wall} MID: {middle} 0 0 0 TOP: {room.wall} 0 0 0 "
                         f"BOT: {room.wall} 0 0 0 SIGN: -1 0 0 ADJOIN: {adjoin} MIRROR: {mirror} "
                         f"WALK: {adjoin} FLAGS: 0 0 0 LIGHT: 0")
    return lines, edges


def mechanisms(rooms, edges, lifts, doors):
    items = []
    by_name = {room.name: room for room in rooms}

    def call(landing, destination, stop):
        room = by_name[landing]
        target = by_name[destination]
        for wall, left in enumerate(room.vertices):
            right = room.vertices[(wall + 1) % 4]
            if (right, left) in edges and rooms[edges[right, left][0]] == target:
                items.append([f"ITEM: LINE NAME: {landing} NUM: {wall}", "SEQ",
                              " CLASS: TRIGGER STANDARD", " EVENT_MASK: 48", " SOUND: SWITCH3.VOC",
                              f" CLIENT: {destination}", f" MESSAGE: GOTO_STOP {stop}", "SEQEND"])
                return
        raise ValueError(f"No shared aperture between {landing} and {destination}")

    for name, low, high in lifts:
        items.append([f"ITEM: SECTOR NAME: {name}", "SEQ", " CLASS: ELEVATOR MOVE_FLOOR",
                      " SPEED: 10", " EVENT_MASK: 0", " STOP: @0 4", " STOP: @16 4",
                      " SOUND: 1 ELEV3-1.VOC", " SOUND: 2 ELEV3-2.VOC", " SOUND: 3 ELEV3-3.VOC", "SEQEND"])
        call(low, name, 0)
        call(high, name, 1)
    for name, inside, outside in doors:
        items.append([f"ITEM: SECTOR NAME: {name}", "SEQ", " CLASS: ELEVATOR MOVE_CEILING",
                      " SPEED: 16", " EVENT_MASK: 0", " STOP: @0 HOLD", " STOP: @15 4", "SEQEND"])
        call(inside, name, 1)
        call(outside, name, 1)
    return ["INF 1.0", f"LEVELNAME {LEVEL}", f"ITEMS {len(items)}", *[line for item in items for line in item]]


def objects(rooms):
    layouts = {room.name: room for room in rooms}
    assets = ["IST-GUNU.FME", "IENERGY.FME", "IPOWER.FME", "IMEDKIT.FME"]
    logic = ["RIFLE", "ITEM ENERGY", "ITEM POWER", "ITEM MEDKIT", "ITEM SHIELD"]
    records = [("SPIRIT", 0, layouts["Rebel_Base"].center, "PLAYER\n EYE: TRUE")]
    for index, names in enumerate((
        ("Data_1", "Data_5", "Engineering_1", "Engineering_5", "Command_1", "Command_5"),
        ("Rebel_Base", "Imperial_Base", "Engineering_2", "Engineering_4", "Command_2", "Command_4"),
        ("Engineering_3", "Command_3"),
        ("Engineering_0", "Engineering_6", "Command_0", "Command_6"),
        ("Data_2", "Data_4", f"{TIER_ALIAS['Engineering']}_Gallery_3", f"{TIER_ALIAS['Command']}_Gallery_3"),
    )):
        for name in names:
            x, y, z = layouts[name].center
            records.append(("SPRITE" if index == 4 else "FRAME", 0 if index == 4 else index,
                            (x, y, z + (10 if name.endswith("_Base") else 0)), logic[index]))
    lines = ["O 1.1", f"LEVELNAME {LEVEL}", "PODS 0", "SPRS 1", "SPR: IARMOR.WAX", f"FMES {len(assets)}",
             *[f"FME: {asset}" for asset in assets], "SOUNDS 0", f"OBJECTS {len(records)}"]
    for category, asset, (x, y, z), action in records:
        lines.extend((f"CLASS: {category} DATA: {asset} X: {x} Y: {y} Z: {z} PCH: 0 YAW: 90 ROL: 0 DIFF: 0",
                      "SEQ", f" LOGIC: {action}", "SEQEND"))
    return lines


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()
    rooms, lifts, doors = arena()
    level, edges = geometry(rooms)
    args.output.mkdir(parents=True)
    maps = {"LEV": level, "INF": mechanisms(rooms, edges, lifts, doors), "O": objects(rooms),
            "GOL": ["GOL 1.0"]}
    for suffix, lines in maps.items():
        (args.output / f"{LEVEL}.{suffix}").write_text("\n".join(lines) + "\n", encoding="ascii")

