#!/usr/bin/env python3
"""Write offsets.h from Game.exe and its PDB."""
import re
import struct
import subprocess
import sys

FIELDS = {
    "VectorClass<TechnoClass *>": ["Vector"],
    "DynamicVectorClass<TechnoClass *>": ["ActiveCount"],
    "HouseClass": [
        "HeapID", "Class", "IsHuman", "IsPlayerControl", "IsDefeated", "IsObserver",
        "SuperWeapon", "CreditsSpent",
        "Tiberium", "Credits", "Capacity", "Power", "Drain",
        "UnitsKilled", "UnitsLost", "BuildingsKilled", "BuildingsLost", "PointTotal",
        "RemapColorRGB", "Allies", "IniName"],
    "AbstractTypeClass": ["IniName", "GivenName"],
    "ObjectTypeClass": ["MaxStrength"],
    "TechnoTypeClass": ["Cost", "Capacity", "SightRange", "Level", "DeploysInto"],
    "TechnoClass": [
        "ID", "Strength", "IsInLimbo", "IsSelected", "IsActive", "Position",
        "CurrentMission", "Veterancy", "House", "TarCom", "Ammo", "Storage", "Cloak", "Layer"],
    "UnitClass": ["Class"],
    "UnitTypeClass": ["IsToHarvest", "IsToVeinHarvest"],
    "BuildingTypeClass": ["Size", "ToBuild", "Power", "Drain", "IsWall", "IsConstructionYard", "IsRefinery", "IsBaseDefense"],
    "InfantryClass": ["Class"],
    "AircraftClass": ["Class"],
    "BuildingClass": ["Class", "IsRepairing"],
    "FactoryClass": ["Stage", "QueuedObjects", "Object", "House", "IsSuspended"],
    "VeterancyClass": ["Experience"],
    "SuperClass": ["Class", "Control", "IsPresent", "IsReady", "IsSuspended"],
    "SuperWeaponTypeClass": ["RechargeTime"],
    "CDTimerClass<FrameTimerClass>": ["Started", "DelayTime"],
    "TiberiumClass": ["CreditValue", "Overlay", "Variety", "RampVariety"],
    "OverlayTypeClass": ["HeapID"],
    "MapClass": ["PlayRect", "LocalRect", "Array"],
    "CellClass": ["Overlay", "OverlayData", "Land", "Height", "IsMapped", "IsFogMapped"],
    "ScenarioClass": ["ScenarioName", "Description", "Waypoint"],
    "SessionClass": ["Type", "Handle"],
    "WWKeyboardClass": ["Buffer", "Tail"],
    "Tactical": ["TacticalCoord"],
    "EventClass": ["Type", "ID", "Data"],
    "xTargetClass": ["RTTI", "ID"],
    "std::_Deque_val<std::_Deque_simple_types<EventClass> >": ["_Map", "_Mapsize", "_Myoff", "_Mysize"],
}
# Offsets of each order's payload.
EVENT_DATA = {
    "MegaMission": ["Whom", "Mission", "Target", "Destination"],
    "NavCom": ["Whom", "Where"],
    "Target": ["Whom"],
    "Specific": ["Type", "ID"],
    "Place": ["Type", "Where"],
    "Special": ["ID", "Where"],
    "SellCell": ["Where"],
    "General": ["Value"],
}
# Every plain field of these goes into recordings.
RECORDED = ["HouseClass", "BuildingClass", "InfantryClass", "UnitClass", "AircraftClass", "FactoryClass", "SuperClass",
            "BuildingTypeClass", "InfantryTypeClass", "UnitTypeClass", "AircraftTypeClass", "TiberiumClass"]
REFERENCES = {"TarCom", "NavCom"}
# Player addresses must never reach a file.
PRIVATE = {"IPAddress"}
PLAIN = {"bool": "Bool", "char": "I8", "signed char": "I8", "unsigned char": "U8", "short": "I16", "unsigned short": "U16",
         "int": "I32", "unsigned": "U32", "long": "I32", "unsigned long": "U32", "__int64": "I64", "unsigned __int64": "U64",
         "float": "F32", "double": "F64"}
SIZES = {"Bool": 1, "I8": 1, "U8": 1, "I16": 2, "U16": 2, "I32": 4, "U32": 4, "F32": 4, "I64": 8, "U64": 8, "F64": 8}
MAX_ARRAY = 32

GLOBALS = ["Houses", "Units", "Infantry", "Buildings", "Aircraft", "Factories", "Tiberiums",
           "BuildingTypes", "InfantryTypes", "UnitTypes", "AircraftTypes", "Map",
           "PlayerPtr", "Scen", "Session", "Frame", "GameActive",
           "OutList", "PlayerWins", "PlayerLoses", "PlayerRestarts", "PlayerAborts", "TacticalMap", "TacticalRect", "Keyboard"]
ENUMS = ["RTTI_BUILDINGTYPE", "RTTI_INFANTRYTYPE", "RTTI_UNITTYPE", "RTTI_AIRCRAFTTYPE", "CLOAKED", "LAYER_UNDERGROUND",
         "RTTI_BUILDING", "RTTI_INFANTRY", "RTTI_UNIT", "RTTI_AIRCRAFT", "RTTI_CELL", "RTTI_ABSTRACT"]
KILL = "?Record_The_Kill@%s@@UEAAXPEAV%s@@Z"
KILL_SLOTS = {
    "Building": ("??_7BuildingClass@@6B@", KILL % ("TechnoClass", "1")),
    "Infantry": ("??_7InfantryClass@@6B@", KILL % ("TechnoClass", "1")),
    "Aircraft": ("??_7AircraftClass@@6BFootClass@@@", KILL % ("TechnoClass", "1")),
    "Unit": ("??_7UnitClass@@6B@", KILL % ("UnitClass", "TechnoClass@")),
}
FUNCTIONS = {"Main_Loop": "?Main_Loop@@YA_NXZ", "Sync_Delay": "?Sync_Delay@@YAXXZ",
             "Queue_AI": "?Queue_AI@@YAXXZ"}


def dump(pdb, *flags):
    command = ["llvm-pdbutil", "dump", *flags, pdb]
    return subprocess.run(command, check=True, capture_output=True).stdout.decode(errors="replace")


class Types:
    def __init__(self, text):
        self.records = {}
        self.names = {}
        self.enums = {m[1]: int(m[2]) for m in re.finditer(r"LF_ENUMERATE \[(\w+) = (-?\d+)\]", text)}
        current = None
        for line in text.splitlines():
            m = re.match(r"\s+(0x[0-9A-F]+) \| (LF_\w+) \[size = \d+\](?: `(.*)`)?", line)
            if m:
                current = [m[2], m[3], []]
                self.records[m[1]] = current
            elif current:
                current[2].append(line.strip())
        for key, (kind, name, body) in self.records.items():
            if kind in ("LF_CLASS", "LF_STRUCTURE") and "forward ref" not in " ".join(body):
                self.names.setdefault(name, key)

    def field(self, owner, wanted):
        """Return the offset, searching base classes."""
        body = " ".join(self.records[self.names[owner]][2])
        lines = self.records[re.search(r"field list: (0x\w+)", body)[1]][2]
        bases = []
        for i, line in enumerate(lines):
            if line.startswith("- LF_MEMBER"):
                m = re.search(r"name = `(.*?)`.*offset = (\d+)", line)
                if m[1] == wanted:
                    return int(m[2])
            elif line.startswith("- LF_BCLASS"):
                m = re.search(r"type = (0x\w+).*?offset = (\d+)", line + " " + lines[i + 1])
                bases.append((self.records[m[1]][1], int(m[2])))
        for name, offset in bases:
            found = self.field(name, wanted)
            if found is not None:
                return offset + found
        return None

    def size(self, owner):
        return int(re.search(r"sizeof (\d+)", " ".join(self.records[self.names[owner]][2]))[1])

    def enum_names(self, owner):
        """Return an enum's names in value order."""
        body = next(" ".join(r[2]) for r in self.records.values()
                    if r[:2] == ["LF_ENUM", owner] and "forward ref" not in " ".join(r[2]))
        lines = self.records[re.search(r"field list: (0x\w+)", body)[1]][2]
        found = {int(m[2]): m[1] for m in (re.search(r"LF_ENUMERATE \[(\w+) = (\d+)\]", x) for x in lines) if m}
        if sorted(found) != list(range(len(found))):
            sys.exit(f"Enum {owner} has gaps.")
        return [found[i] for i in range(len(found))]

    def resolve(self, key):
        """Follow a forward reference."""
        record = self.records.get(key)
        ahead = record and re.search(r"forward ref \(-> (0x\w+)\)", " ".join(record[2]))
        return self.records.get(ahead[1]) if ahead else record

    def plain_fields(self, record, offset=0, prefix=""):
        """Yield each plain field as name, offset, type, owner."""
        match = re.search(r"field list: (0x\w+)", " ".join(record[2]))
        if not match:
            return
        lines = self.records[match[1]][2]
        for i, line in enumerate(lines):
            if line.startswith("- LF_BCLASS"):
                m = re.search(r"type = (0x\w+).*?offset = (\d+)", line + " " + lines[i + 1])
                yield from self.plain_fields(self.resolve(m[1]), offset + int(m[2]), prefix)
            elif line.startswith("- LF_MEMBER"):
                m = re.search(r"name = `(.*?)`, Type = (0x\w+)(?: \((.*?)\))?, offset = (\d+)", line)
                if m:
                    for field in self.expand(m[2], m[3], offset + int(m[4]), prefix + m[1]):
                        yield (*field[:3], record[1])

    def expand(self, key, plain, offset, name):
        if plain in PLAIN:
            yield name, offset, PLAIN[plain]
            return
        if name in REFERENCES:
            yield name, offset, "Ref"
            return
        record = self.resolve(key)
        body = " ".join(record[2]) if record else ""
        if not record or (record[1] or "").startswith("std::"):
            return
        if record[0] == "LF_ENUM":
            base = re.search(r"underlying type: 0x\w+ \((.*?)\)", body)
            if base and base[1] in PLAIN:
                yield name, offset, PLAIN[base[1]]
        elif record[0] == "LF_ARRAY":
            m = re.search(r"size: (\d+),.*element type: (0x\w+)(?: \((.*?)\))?", body)
            if PLAIN.get(m[3]) in (None, "I8"):
                return
            size = SIZES[PLAIN[m[3]]]
            if int(m[1]) // size <= MAX_ARRAY:
                for i in range(int(m[1]) // size):
                    yield f"{name}.{i}", offset + i * size, PLAIN[m[3]]
        elif record[0] in ("LF_CLASS", "LF_STRUCTURE") and "Vector" not in record[1]:
            yield from self.plain_fields(record, offset, name + ".")


class Image:
    def __init__(self, path):
        self.data = open(path, "rb").read()
        pe = struct.unpack_from("<I", self.data, 0x3C)[0]
        count = struct.unpack_from("<H", self.data, pe + 6)[0]
        table = pe + 24 + struct.unpack_from("<H", self.data, pe + 20)[0]
        self.sections = [struct.unpack_from("<8sIIII", self.data, table + 40 * i) for i in range(count)]
        self.base = struct.unpack_from("<Q", self.data, pe + 48)[0]
        at = self.data.find(b"RSDS")
        self.guid = self.data[at + 4:at + 20]

    def rva(self, section, offset):
        return self.sections[section - 1][2] + offset

    def vtable_slot(self, table, function):
        """Return the one slot holding a function."""
        raw = next(r + table - va for _, size, va, _, r in self.sections if va <= table < va + size)
        found = []
        for i in range(400):
            value = struct.unpack_from("<Q", self.data, raw + 8 * i)[0] - self.base
            if not self.sections[0][2] <= value < self.sections[0][2] + self.sections[0][1]:
                break
            if value == function:
                found.append(table + 8 * i)
        if len(found) != 1:
            sys.exit(f"Expected one kill slot, found {len(found)}.")
        return found[0]

    def call_sites(self, start, size, target):
        _, _, va, _, raw = self.sections[0]
        for rva in range(start, start + size):
            at = raw + rva - va
            if self.data[at] == 0xE8:
                if rva + 5 + struct.unpack_from("<i", self.data, at + 1)[0] == target:
                    yield rva


def main(exe, pdb, out):
    image = Image(exe)
    symbols = dump(pdb, "-summary", "-globals", "-publics")
    types = Types(dump(pdb, "-types"))

    guid = re.search(r"GUID: \{(.*?)\}", symbols)[1]
    parts = guid.split("-")
    packed = struct.pack("<IHH", *(int(p, 16) for p in parts[:3])) + bytes.fromhex("".join(parts[3:]))
    if packed != image.guid:
        sys.exit("Game.exe and Game.pdb do not match.")

    lines = ["// Generated by gen_offsets.py. Do not edit.", "#pragma once", "#include <cstddef>", "",
             "constexpr unsigned char PDB_GUID[16] = {%s};" % ", ".join(str(b) for b in packed), "",
             "namespace rva {"]
    for name in GLOBALS:
        m = re.search(r"S_GDATA32 \[size = \d+\] `%s`\s+type = .*addr = (\d+):(\d+)" % name, symbols)
        if not m:
            sys.exit(f"Global {name} is missing.")
        lines.append(f"constexpr size_t {name} = {image.rva(int(m[1]), int(m[2])):#x};")

    publics = {m[1]: image.rva(int(m[2]), int(m[3])) for m in re.finditer(
        r"S_PUB32 \[size = \d+\] `(.*?)`\s+flags = function, addr = (\d+):(\d+)", symbols)}
    tables = {m[1]: image.rva(int(m[2]), int(m[3])) for m in re.finditer(
        r"S_PUB32 \[size = \d+\] `(\?\?_7.*?)`\s+flags = none, addr = (\d+):(\d+)", symbols)}
    where = {k: publics[v] for k, v in FUNCTIONS.items()}
    following = min(a for a in publics.values() if a > where["Main_Loop"])
    for name, label in (("Sync_Delay", "HookSite"), ("Queue_AI", "QueueSite")):
        sites = list(image.call_sites(where["Main_Loop"], following - where["Main_Loop"], where[name]))
        if len(sites) != 1:
            sys.exit(f"Expected one {name} call, found {len(sites)}.")
        lines += [f"constexpr size_t {name} = {where[name]:#x};",
                  f"constexpr size_t {label} = {sites[0]:#x};"]
    for name, (table, function) in KILL_SLOTS.items():
        lines.append(f"constexpr size_t {name}KillSlot = {image.vtable_slot(tables[table], publics[function]):#x};")
    lines += [f"constexpr size_t TechnoKill = {publics[KILL_SLOTS['Building'][1]]:#x};",
              f"constexpr size_t UnitKill = {publics[KILL_SLOTS['Unit'][1]]:#x};", "}", ""]
    for name in ENUMS:
        value = types.enums.get(name)
        if value is None:
            sys.exit(f"Enum {name} is missing.")
        lines.append(f"constexpr int {name} = {value};")
    # BSIZE_32 means three by two cells.
    sizes = {value: name[6:] for name, value in types.enums.items() if re.fullmatch(r"BSIZE_\d\d(_REF)?", name)}
    if sorted(sizes) != list(range(len(sizes))):
        sys.exit("Building sizes have gaps.")
    lines.append(f"constexpr int FOOTPRINTS[] = {{{', '.join(str(int(sizes[i][:2])) for i in range(len(sizes)))}}};")
    lines.append("")

    for owner, names in FIELDS.items():
        lines.append(f"namespace {re.split('[<]', owner)[0].replace('std::', '')}_ {{")
        for name in names:
            # StageClass is a FactoryClass base.
            offset = types.field(owner, name)
            if offset is None:
                sys.exit(f"Field {owner}::{name} is missing.")
            lines.append(f"constexpr size_t {name} = {offset};")
        lines.append("}")
    for name, names in EVENT_DATA.items():
        owner = f"EventClass::<unnamed-type-Data>::<unnamed-type-{name}>"
        lines.append(f"namespace {name}_ {{")
        for field in names:
            offset = types.field(owner, field)
            if offset is None:
                sys.exit(f"Field {name}::{field} is missing.")
            lines.append(f"constexpr size_t {field} = {offset};")
        lines.append("}")
    # MSVC deques hold one large element per block.
    deque = "std::deque<EventClass,std::allocator<EventClass> >"
    value = "std::_Deque_val<std::_Deque_simple_types<EventClass> >"
    if types.size("EventClass") <= 8 or types.size(deque) != types.size(value):
        sys.exit("The order queue changed its layout.")
    if types.size("xCell") != 4:
        sys.exit("Cells changed their layout.")
    lines.append("constexpr const char *EVENT_NAMES[] = {%s};" % ", ".join(
        f'"{n}"' for n in types.enum_names("EventClass::EventType")))
    lines += ["enum class Plain : unsigned char { Bool, I8, U8, I16, U16, I32, U32, I64, U64, F32, F64, Ref };",
              "struct PlainField { const char *name; unsigned offset; Plain type; };"]
    for owner in RECORDED:
        fields, names = [], set()
        for name, offset, kind, base in types.plain_fields(types.records[types.names[owner]]):
            # Facing repeats Raw with fewer bits.
            if name in PRIVATE or name.endswith(".Facing"):
                continue
            name = f"{base}.{name}" if name in names else name
            if name in names:
                sys.exit(f"Field {owner}::{name} appears twice.")
            names.add(name)
            fields.append((name, offset, kind))
        print(f"{owner}: {len(fields)} recorded fields")
        lines.append(f"constexpr PlainField {owner}_Fields[] = {{")
        lines += [f'    {{"{name}", {offset}, Plain::{kind}}},' for name, offset, kind in fields]
        lines.append("};")
    with open(out, "w") as f:
        f.write("\n".join(lines) + "\n")


if __name__ == "__main__":
    main(*sys.argv[1:])
