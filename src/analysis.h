#pragma once

// Type, map and score helpers for telemetry.cpp.

enum Category { CAT_ARMY, CAT_ECONOMY, CAT_TECHNOLOGY, CAT_DEFENSE, CAT_COUNT };
const char *const CATEGORY_NAMES[] = {"army", "economy", "technology", "defense"};
const char *const LANDS[] = {"clear", "road", "water", "rock", "wall", "tiberium",
                             "beach", "rough", "ice", "railroad", "tunnel", "weeds"};
constexpr char LAND_LETTERS[] = "crwkWtbgiRTv";
constexpr int MAP_WIDTH = 512;

struct Kind {
    const char *name;
    size_t list;
    size_t type;
    size_t types;
    int builds;
};
const Kind KINDS[] = {
    {"building", rva::Buildings, BuildingClass_::Class, rva::BuildingTypes, RTTI_BUILDINGTYPE},
    {"infantry", rva::Infantry, InfantryClass_::Class, rva::InfantryTypes, RTTI_INFANTRYTYPE},
    {"unit", rva::Units, UnitClass_::Class, rva::UnitTypes, RTTI_UNITTYPE},
    {"aircraft", rva::Aircraft, AircraftClass_::Class, rva::AircraftTypes, RTTI_AIRCRAFTTYPE},
};

Category type_category(const Kind &kind, Ptr type) {
    if (kind.list == rva::Buildings) {
        if (at<bool>(type, BuildingTypeClass_::IsBaseDefense) || at<bool>(type, BuildingTypeClass_::IsWall)) return CAT_DEFENSE;
        bool economy = at<bool>(type, BuildingTypeClass_::IsRefinery) || at<bool>(type, BuildingTypeClass_::IsConstructionYard) ||
                       at<int>(type, BuildingTypeClass_::Power) > 0 || at<int>(type, TechnoTypeClass_::Capacity) > 0;
        return economy ? CAT_ECONOMY : CAT_TECHNOLOGY;
    }
    if (kind.list != rva::Units) return CAT_ARMY;
    Ptr deploys = at<Ptr>(type, TechnoTypeClass_::DeploysInto);
    bool economy = at<bool>(type, UnitTypeClass_::IsToHarvest) || at<bool>(type, UnitTypeClass_::IsToVeinHarvest) ||
                   (deploys && at<bool>(deploys, BuildingTypeClass_::IsConstructionYard));
    return economy ? CAT_ECONOMY : CAT_ARMY;
}

int tiberium_value(int slot, int amount) {
    List kinds = global_list(rva::Tiberiums);
    return slot < kinds.count && amount > 0 ? amount * at<int>(kinds.items[slot], TiberiumClass_::CreditValue) : 0;
}

int cell_tiberium(Ptr cell) {
    int overlay = at<int>(cell, CellClass_::Overlay);
    if (overlay < 0) return 0;
    int slot = 0;
    for (Ptr kind : global_list(rva::Tiberiums)) {
        int first = at<int>(at<Ptr>(kind, TiberiumClass_::Overlay), OverlayTypeClass_::HeapID);
        int count = at<int>(kind, TiberiumClass_::Variety) + at<int>(kind, TiberiumClass_::RampVariety);
        if (overlay >= first && overlay < first + count)
            return tiberium_value(slot, at<unsigned char>(cell, CellClass_::OverlayData) + 1);
        slot++;
    }
    return 0;
}

std::string types_text() {
    Json j;
    j.open('{');
    for (const Kind &kind : KINDS) {
        for (Ptr type : global_list(kind.types)) {
            if (!type) continue;
            char id[26] = {};
            memcpy(id, &at<char>(type, AbstractTypeClass_::IniName), 25);
            auto number = [&](const char *name, size_t offset) { j.key(name).num(at<int>(type, offset)); };
            j.name(id).open('{').key("name").str(&at<char>(type, AbstractTypeClass_::GivenName), 49);
            j.key("kind").str(kind.name).key("category").str(CATEGORY_NAMES[type_category(kind, type)]);
            number("cost", TechnoTypeClass_::Cost);
            number("max_health", ObjectTypeClass_::MaxStrength);
            number("sight", TechnoTypeClass_::SightRange);
            number("tech_level", TechnoTypeClass_::Level);
            if (kind.list == rva::Buildings) {
                number("power", BuildingTypeClass_::Power);
                number("power_drain", BuildingTypeClass_::Drain);
                int size = at<int>(type, BuildingTypeClass_::Size);
                int footprint = size >= 0 && size < int(std::size(FOOTPRINTS)) ? FOOTPRINTS[size] : 11;
                j.key("size").open('[').num(footprint / 10).num(footprint % 10).close(']');
            }
            j.close('}');
        }
    }
    return j.close('}').text;
}

// Unexplored cells stay blank in network games.
std::string map_text(Ptr scenario, int explorer) {
    Ptr map = image() + rva::Map;
    int *play = &at<int>(map, MapClass_::PlayRect), *local = &at<int>(map, MapClass_::LocalRect);
    Ptr *cells = at<Ptr *>(map, MapClass_::Array);
    int length = at<int>(map, MapClass_::Array + sizeof(Ptr));
    int low = play[2] + 2 * local[1], high = low + 2 * (local[3] + 1);
    int left = 2 * local[0] - play[2], right = left + 2 * local[2];
    int x0 = std::max(0, (low + left) / 2), x1 = std::min(MAP_WIDTH - 1, (high + right) / 2 + 8);
    int y0 = std::max(0, (low - right) / 2), y1 = std::min(MAP_WIDTH - 1, (high - left) / 2 + 8);

    Json lands, heights, tiberium;
    long long total = 0;
    lands.open('[');
    heights.open('[');
    tiberium.open('[');
    for (int y = y0; y <= y1; y++) {
        std::string land_row, height_row;
        for (int x = x0; x <= x1; x++) {
            int slot = y * MAP_WIDTH + x;
            Ptr cell = slot < length ? cells[slot] : nullptr;
            int height = cell ? at<char>(cell, CellClass_::Height) : 0;
            bool inside = cell && x + y > low + height && x + y <= high + height && x - y < right && x - y > left;
            if (inside && explorer >= 0) inside = at<uint64_t>(cell, CellClass_::IsMapped) >> explorer & 1;
            int land = inside ? at<int>(cell, CellClass_::Land) : -1;
            land_row += land >= 0 && land < 12 ? LAND_LETTERS[land] : ' ';
            height_row += inside ? char(height < 10 ? '0' + height : 'a' + std::min(height - 10, 25)) : ' ';
            int value = inside ? cell_tiberium(cell) : 0;
            if (value) tiberium.open('[').num(x).num(y).num(value).close(']');
            total += value;
        }
        lands.str(land_row.c_str());
        heights.str(height_row.c_str());
    }

    Json j;
    j.open('{').key("origin").open('[').num(x0).num(y0).close(']');
    j.key("width").num(x1 - x0 + 1).key("height").num(y1 - y0 + 1);
    j.key("legend").open('{');
    for (int i = 0; i < 12; i++) j.name(std::string(1, LAND_LETTERS[i]).c_str()).str(LANDS[i]);
    j.close('}').key("land").raw(lands.close(']').text).key("level").raw(heights.close(']').text);
    j.key("start_locations").open('[');
    short *points = &at<short>(scenario, ScenarioClass_::Waypoint);
    for (int i = 0; i < 8; i++)
        if (points[2 * i] > 0 && points[2 * i + 1] > 0) j.open('[').num(points[2 * i]).num(points[2 * i + 1]).close(']');
    j.close(']').key("tiberium_total").num(total).key("tiberium").raw(tiberium.close(']').text);
    return j.close('}').text;
}
