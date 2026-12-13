#pragma once

// Writes raw engine values to disk, one file per match.

#include "writer.h"

struct Table {
    const char *name;
    const PlainField *fields;
    size_t count;
};
#define TABLE(name, type) {name, type##_Fields, std::size(type##_Fields)}
const Table OBJECT_TABLES[] = {TABLE("building", BuildingClass), TABLE("infantry", InfantryClass),
                               TABLE("unit", UnitClass), TABLE("aircraft", AircraftClass)};
const Table TYPE_TABLES[] = {TABLE("building", BuildingTypeClass), TABLE("infantry", InfantryTypeClass),
                             TABLE("unit", UnitTypeClass), TABLE("aircraft", AircraftTypeClass)};
const Table HOUSE_TABLE = TABLE("house", HouseClass);
const Table FACTORY_TABLE = TABLE("factory", FactoryClass);
const Table SUPER_TABLE = TABLE("super", SuperClass);
const Table TIBERIUM_TABLE = TABLE("tiberium", TiberiumClass);

// Last written values of one object.
struct Written {
    std::vector<uint64_t> values;
    std::string links;
    unsigned pass = 0;
};

struct Recorder {
    bool active = false;
    bool local_game = false;
    int frame = 0;
    std::string camera;
    unsigned pass = 0;
    int last_cells = -1;
    std::map<std::string, std::unordered_map<int, Written>> tables;
    std::vector<uint32_t> cells;
} recorder;

uint64_t read_bits(Ptr base, const PlainField &field) {
    uint64_t bits = 0;
    switch (field.type) {
        case Plain::Bool: case Plain::I8: case Plain::U8: memcpy(&bits, base + field.offset, 1); break;
        case Plain::I16: case Plain::U16: memcpy(&bits, base + field.offset, 2); break;
        case Plain::I32: case Plain::U32: case Plain::F32: memcpy(&bits, base + field.offset, 4); break;
        case Plain::I64: case Plain::U64: case Plain::F64: memcpy(&bits, base + field.offset, 8); break;
        case Plain::Ref:
            if (Ptr target = at<Ptr>(base, field.offset)) bits = uint32_t(at<int>(target, TechnoClass_::ID));
            break;
    }
    return bits;
}

template <class T> std::string float_text(uint64_t bits) {
    T value;
    memcpy(&value, &bits, sizeof value);
    if (!std::isfinite(value)) return "null";
    char text[40];
    return std::string(text, std::to_chars(text, text + sizeof text, value).ptr);
}

std::string value_text(uint64_t bits, Plain type) {
    switch (type) {
        case Plain::I8: return std::to_string(int8_t(bits));
        case Plain::I16: return std::to_string(int16_t(bits));
        case Plain::I32: return std::to_string(int32_t(bits));
        case Plain::I64: return std::to_string(int64_t(bits));
        case Plain::F32: return float_text<float>(bits);
        case Plain::F64: return float_text<double>(bits);
        default: return std::to_string(bits);
    }
}

// Fields start at zero when absent.
void write_changes(Json &j, Ptr base, const Table &table, int id, const std::string &links) {
    Written &old = recorder.tables[table.name][id];
    bool fresh = old.values.empty();
    if (fresh) old.values.resize(table.count);
    old.pass = recorder.pass;
    bool opened = false;
    auto open = [&] {
        if (!opened) j.name(std::to_string(id).c_str()).open('{');
        opened = true;
    };
    if (fresh || links != old.links) {
        open();
        if (!links.empty()) j.raw(links);
        old.links = links;
    }
    for (size_t i = 0; i < table.count; i++) {
        uint64_t bits = read_bits(base, table.fields[i]);
        if (bits == old.values[i]) continue;
        open();
        j.key(table.fields[i].name).raw(value_text(bits, table.fields[i].type));
        old.values[i] = bits;
    }
    if (opened) j.close('}');
}

std::string type_id(Ptr type) {
    const char *text = &at<char>(type, AbstractTypeClass_::IniName);
    return std::string(text, strnlen(text, 25));
}

std::string type_lines() {
    Json j;
    j.open('{').key("t").str("types");
    for (int i = 0; i < 4; i++) {
        j.key(KINDS[i].name).open('{');
        for (Ptr type : global_list(KINDS[i].types)) {
            if (!type) continue;
            j.name(type_id(type).c_str()).open('{').key("name").str(&at<char>(type, AbstractTypeClass_::GivenName), 49);
            if (Ptr deploys = at<Ptr>(type, TechnoTypeClass_::DeploysInto)) j.key("deploys_into").str(type_id(deploys).c_str());
            for (size_t k = 0; k < TYPE_TABLES[i].count; k++)
                if (uint64_t bits = read_bits(type, TYPE_TABLES[i].fields[k]))
                    j.key(TYPE_TABLES[i].fields[k].name).raw(value_text(bits, TYPE_TABLES[i].fields[k].type));
            j.close('}');
        }
        j.close('}');
    }
    j.key("tiberium").open('[');
    for (Ptr kind : global_list(rva::Tiberiums)) {
        j.open('{').key("type").str(type_id(kind).c_str());
        j.key("first_overlay").num(at<int>(at<Ptr>(kind, TiberiumClass_::Overlay), OverlayTypeClass_::HeapID));
        for (size_t k = 0; k < TIBERIUM_TABLE.count; k++)
            j.key(TIBERIUM_TABLE.fields[k].name).raw(value_text(read_bits(kind, TIBERIUM_TABLE.fields[k]), TIBERIUM_TABLE.fields[k].type));
        j.close('}');
    }
    return j.close(']').close('}').text;
}

// Rows are x, y, land, overlay, data.
void record_cells(int frame, int explorer) {
    Ptr map = image() + rva::Map;
    Ptr *cells = at<Ptr *>(map, MapClass_::Array);
    int count = std::min(MAP_WIDTH * MAP_WIDTH, at<int>(map, MapClass_::Array + sizeof(Ptr)));
    uint32_t empty = 0xFFFF;
    recorder.cells.resize(count, empty);
    Json j;
    j.open('{').key("t").str("cells").key("frame").num(frame).key("rows").open('[');
    bool changed = false;
    for (int i = 0; i < count; i++) {
        Ptr cell = cells[i];
        if (!cell || (explorer >= 0 && !(at<uint64_t>(cell, CellClass_::IsMapped) >> explorer & 1))) continue;
        int overlay = at<int>(cell, CellClass_::Overlay), land = at<int>(cell, CellClass_::Land);
        unsigned char data = at<unsigned char>(cell, CellClass_::OverlayData);
        uint32_t packed = overlay < 0 ? empty : uint32_t(overlay & 0xFFFF) | uint32_t(data) << 16 | uint32_t(land & 0xFF) << 24;
        if (packed == recorder.cells[i]) continue;
        recorder.cells[i] = packed;
        changed = true;
        j.open('[').num(i % MAP_WIDTH).num(i / MAP_WIDTH).num(land).num(overlay).num(data).close(']');
    }
    if (changed) file_writer().add_line(j.close(']').close('}').text);
}

long long epoch_ms() {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    return ((long long)now.dwHighDateTime << 32 | now.dwLowDateTime) / 10000 - 11644473600000LL;
}

std::wstring recording_path(const char *map) {
    wchar_t path[MAX_PATH * 2];
    DWORD length = GetModuleFileNameW(nullptr, path, MAX_PATH);
    while (length && path[length - 1] != L'\\') length--;
    std::wstring folder = std::wstring(path, length) + L"Telemetry";
    CreateDirectoryW(folder.c_str(), nullptr);
    SYSTEMTIME t;
    GetSystemTime(&t);
    wchar_t name[64];
    swprintf(name, std::size(name), L"\\%04d%02d%02d-%02d%02d%02d_", t.wYear, t.wMonth, t.wDay, t.wHour, t.wMinute, t.wSecond);
    std::wstring text = folder + name;
    for (const char *c = map; *c && c < map + 40; c++) text += isalnum((unsigned char)*c) ? wchar_t(*c) : L'_';
    return text + L".jsonl.gz";
}

void start_recording(const std::string &head, const std::string &map, const char *map_name, bool restricted, int local) {
    recorder = Recorder{};
    char setting[8] = "";
    GetEnvironmentVariableA("OPENTS_TELEMETRY_RECORD", setting, sizeof setting);
    if (setting[0] == '0') return;
    recorder.active = true;
    recorder.local_game = !restricted;
    file_writer().open_file(recording_path(map_name));

    char guid[33];
    for (int i = 0; i < 16; i++) snprintf(guid + 2 * i, 3, "%02x", PDB_GUID[i]);
    Json j;
    j.open('{').key("t").str("header").key("format").num(1).key("mod_version").num(Telemetry::VERSION);
    j.key("game_build").str(guid).key("started_ms").num(epoch_ms()).raw(head);
    j.key("local_player").num(local).key("own_side_only").flag(restricted);
    j.key("frames_per_second").num(FRAMES_PER_SECOND).key("cell_leptons").num(LEPTONS_PER_CELL);
    j.key("factory_steps").num(FACTORY_STEPS).key("missions").open('[');
    for (const char *mission : MISSIONS) j.str(mission);
    j.close(']').key("left_out").open('[').str("HouseClass.IPAddress").close(']').close('}');
    file_writer().add_line(std::move(j.text));
    file_writer().add_line(type_lines());
    file_writer().add_line("{\"t\":\"map\"," + map.substr(1));
}

void record_kill(Ptr victim, Ptr source, const Kind &kind, int frame) {
    if (!recorder.active) return;
    Ptr owner = at<Ptr>(victim, TechnoClass_::House), killer = source ? at<Ptr>(source, TechnoClass_::House) : nullptr;
    if (!owner || !recorder.tables[kind.name].count(at<int>(victim, TechnoClass_::ID))) return;
    Json j;
    j.open('{').key("t").str("kill").key("frame").num(frame).key("kind").str(kind.name);
    j.key("victim").num(at<int>(victim, TechnoClass_::ID)).key("type").str(type_id(at<Ptr>(victim, kind.type)).c_str());
    j.key("house").num(at<int>(owner, HouseClass_::HeapID));
    j.key("mission").num(at<int>(victim, TechnoClass_::CurrentMission));
    if (source) j.key("source").num(at<int>(source, TechnoClass_::ID));
    // Hide sides the player may not see.
    if (killer && recorder.tables["house"].count(at<int>(killer, HouseClass_::HeapID))) j.key("source_house").num(at<int>(killer, HouseClass_::HeapID));
    int *pos = &at<int>(victim, TechnoClass_::Position);
    j.key("position").open('[').num(pos[0]).num(pos[1]).num(pos[2]).close(']').close('}');
    file_writer().add_line(std::move(j.text));
}

Json start_line(const char *kind, int frame) {
    Json j;
    j.open('{').key("t").str(kind).key("frame").num(frame).key("ms").num(epoch_ms());
    return j;
}

void write_cell(Json &j, const char *name, int x, int y) {
    j.key(name).open('[').num(x).num(y).close(']');
}

// Object ids or cells, else nothing.
void write_target(Json &j, const std::string &name, Ptr target) {
    int kind = at<int>(target, xTargetClass_::RTTI), id = at<int>(target, xTargetClass_::ID);
    if (kind == RTTI_ABSTRACT) j.key(name.c_str()).num(id);
    if (kind == RTTI_CELL) write_cell(j, (name + "_cell").c_str(), id % 1000, id / 1000);
}

void write_packed_cell(Json &j, Ptr cell) {
    short *at_cell = reinterpret_cast<short *>(cell);
    if (at_cell[0] > 0 || at_cell[1] > 0) write_cell(j, "cell", at_cell[0], at_cell[1]);
}

// Names what a sidebar order builds.
void write_product(Json &j, int rtti, int id) {
    const int object[] = {RTTI_BUILDING, RTTI_INFANTRY, RTTI_UNIT, RTTI_AIRCRAFT};
    for (int i = 0; i < 4; i++) {
        if (rtti != object[i] && rtti != KINDS[i].builds) continue;
        j.key("kind").str(KINDS[i].name);
        List types = global_list(KINDS[i].types);
        if (id >= 0 && id < types.count) j.key("type").str(type_id(types.items[id]).c_str());
    }
}

// One command the local player gave.
void record_order(Ptr event, int frame) {
    int type = at<unsigned char>(event, EventClass_::Type);
    if (type <= 0 || type >= int(std::size(EVENT_NAMES))) return;
    const std::string name = EVENT_NAMES[type];
    Ptr data = event + EventClass_::Data;
    Json j = start_line("order", frame);
    j.key("event").str(name.c_str()).key("house").num(at<int>(event, EventClass_::ID));
    if (name == "MEGAMISSION" || name == "MEGAMISSION_F") {
        write_target(j, "whom", data + MegaMission_::Whom);
        j.key("mission").str(label(MISSIONS, at<signed char>(data, MegaMission_::Mission)));
        write_target(j, "target", data + MegaMission_::Target);
        write_target(j, "destination", data + MegaMission_::Destination);
    } else if (name == "ARCHIVE") {
        write_target(j, "whom", data + NavCom_::Whom);
        write_target(j, "destination", data + NavCom_::Where);
    } else if (name == "PRODUCE" || name == "SUSPEND" || name == "ABANDON" || name == "ABANDON_COUNT") {
        write_product(j, at<int>(data, Specific_::Type), at<int>(data, Specific_::ID));
    } else if (name == "PLACE") {
        write_product(j, at<int>(data, Place_::Type), -1);
        write_packed_cell(j, data + Place_::Where);
    } else if (name == "SPECIAL_PLACE") {
        j.key("super").num(at<int>(data, Special_::ID));
        write_packed_cell(j, data + Special_::Where);
    } else if (name == "SELLCELL") {
        write_packed_cell(j, data + SellCell_::Where);
    } else if (name == "GAMESPEED" || name == "ALLY") {
        j.key("value").num(at<int>(data, General_::Value));
    } else if (name == "POWERON" || name == "POWEROFF" || name == "IDLE" || name == "SCATTER" ||
               name == "DEPLOY" || name == "PRIMARY" || name == "REPAIR" || name == "SELL") {
        write_target(j, "whom", data + Target_::Whom);
    }
    file_writer().add_line(std::move(j.close('}').text));
}

void record_end(const char *result, int frame) {
    if (!recorder.active) return;
    Json j = start_line("end", frame);
    file_writer().add_line(std::move(j.key("result").str(result).close('}').text));
    file_writer().end_file();
    recorder.active = false;
}

constexpr int KEY_SLOTS = 256;
constexpr int KEY_SHIFT = 0x100, KEY_CTRL = 0x200, KEY_ALT = 0x400, KEY_RELEASE = 0x800;

// Keys and clicks from the game's buffer.
void record_input(int frame) {
    static int read = -1;
    Ptr keyboard = at<Ptr>(image(), rva::Keyboard);
    if (!keyboard) return;
    const unsigned short *buffer = &at<unsigned short>(keyboard, WWKeyboardClass_::Buffer);
    int tail = at<int>(keyboard, WWKeyboardClass_::Tail);
    if (tail < 0 || tail >= KEY_SLOTS) return;
    // Network games carry typed chat.
    if (read < 0 || !recorder.active || !recorder.local_game) read = tail;
    while (read != tail) {
        int value = buffer[read], key = value & 0xFF;
        read = (read + 1) % KEY_SLOTS;
        Json j = start_line("input", frame);
        if (key == VK_LBUTTON || key == VK_RBUTTON || key == VK_MBUTTON) {
            // Two more slots hold the position.
            if ((tail - read + KEY_SLOTS) % KEY_SLOTS < 2) break;
            int x = short(buffer[read]), y = short(buffer[(read + 1) % KEY_SLOTS]);
            read = (read + 2) % KEY_SLOTS;
            j.key("button").str(key == VK_LBUTTON ? "left" : key == VK_RBUTTON ? "right" : "middle");
            write_cell(j, "pixel", x, y);
        } else {
            j.key("key").num(key);
            if (value & KEY_SHIFT) j.key("shift").flag(true);
            if (value & KEY_CTRL) j.key("ctrl").flag(true);
            if (value & KEY_ALT) j.key("alt").flag(true);
        }
        j.key("down").flag(!(value & KEY_RELEASE));
        file_writer().add_line(std::move(j.close('}').text));
    }
}

// Written only when the view moves.
void record_camera(int frame) {
    Ptr tactical = at<Ptr>(image(), rva::TacticalMap);
    if (!recorder.active || !tactical) return;
    int *center = &at<int>(tactical, Tactical_::TacticalCoord);
    int *view = &at<int>(image(), rva::TacticalRect);
    Json body;
    write_cell(body, "center", center[0], center[1]);
    body.key("view").open('[').num(view[0]).num(view[1]).num(view[2]).num(view[3]).close(']');
    if (body.text == recorder.camera) return;
    recorder.camera = body.text;
    Json j = start_line("camera", frame);
    file_writer().add_line(std::move(j.raw(body.text).close('}').text));
}

std::string house_link(Ptr house) { return "\"house\":" + std::to_string(at<int>(house, HouseClass_::HeapID)); }

template <class Visible, class Name> void record_snapshot(int frame, int explorer, Visible visible, Name house_name) {
    if (!recorder.active) return;
    recorder.frame = frame;
    recorder.pass++;
    Json j;
    j.open('{').key("t").str("snap").key("frame").num(frame).key("ms").num(epoch_ms());

    j.key("house").open('{');
    for (Ptr house : global_list(rva::Houses)) {
        if (!house || !visible(house)) continue;
        Json links;
        links.key("name").str(house_name(house), 64);
        links.key("side").str(type_id(at<Ptr>(house, HouseClass_::Class)).c_str());
        write_changes(j, house, HOUSE_TABLE, at<int>(house, HouseClass_::HeapID), links.text);
    }
    j.close('}');

    std::unordered_map<Ptr, const Kind *> known;
    for (int i = 0; i < 4; i++) {
        j.key(KINDS[i].name).open('{');
        for (Ptr object : global_list(KINDS[i].list)) {
            Ptr house = object && at<bool>(object, TechnoClass_::IsActive) ? at<Ptr>(object, TechnoClass_::House) : nullptr;
            Ptr type = house ? at<Ptr>(object, KINDS[i].type) : nullptr;
            if (!type || !visible(house)) continue;
            known[object] = &KINDS[i];
            write_changes(j, object, OBJECT_TABLES[i], at<int>(object, TechnoClass_::ID), "\"type\":\"" + type_id(type) + "\"," + house_link(house));
        }
        j.close('}');
    }

    j.key("factory").open('{');
    for (Ptr factory : global_list(rva::Factories)) {
        Ptr house = factory ? at<Ptr>(factory, FactoryClass_::House) : nullptr;
        if (!house || !visible(house)) continue;
        std::string links = house_link(house);
        Ptr object = at<Ptr>(factory, FactoryClass_::Object);
        if (auto found = known.find(object); found != known.end())
            links += ",\"object\":" + std::to_string(at<int>(object, TechnoClass_::ID)) + ",\"type\":\"" + type_id(at<Ptr>(object, found->second->type)) + "\"";
        else
            links += ",\"object\":0";
        links += ",\"queue\":[";
        bool first = true;
        for (Ptr type : List(factory + FactoryClass_::QueuedObjects)) {
            links += (first ? "\"" : ",\"") + type_id(type) + "\"";
            first = false;
        }
        write_changes(j, factory, FACTORY_TABLE, at<int>(factory, TechnoClass_::ID), links + "]");
    }
    j.close('}');

    j.key("super").open('{');
    for (Ptr house : global_list(rva::Houses)) {
        if (!house || !visible(house)) continue;
        for (Ptr super : List(house + HouseClass_::SuperWeapon))
            if (super) write_changes(j, super, SUPER_TABLE, at<int>(super, TechnoClass_::ID), "\"type\":\"" + type_id(at<Ptr>(super, SuperClass_::Class)) + "\"," + house_link(house));
    }
    j.close('}');

    j.key("gone").open('{');
    for (auto &[name, objects] : recorder.tables) {
        Json ids;
        bool any = false;
        ids.open('[');
        for (auto it = objects.begin(); it != objects.end(); ) {
            if (it->second.pass == recorder.pass) { ++it; continue; }
            ids.num(it->first);
            any = true;
            it = objects.erase(it);
        }
        if (any) j.key(name.c_str()).raw(ids.close(']').text);
    }
    file_writer().add_line(j.close('}').close('}').text);

    record_camera(frame);
    if (recorder.last_cells < 0 || frame - recorder.last_cells >= MAP_FRAMES) {
        recorder.last_cells = frame;
        record_cells(frame, explorer);
    }
}
