#include "telemetry.h"

#include <windows.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <unordered_map>
#include <vector>

#include "json.h"
#include "offsets.h"

namespace {

constexpr int SNAPSHOT_MS = 200;
constexpr int HISTORY_FRAMES = 75;
constexpr size_t MAX_HISTORY = 2000;
constexpr size_t MAX_EVENTS = 5000;
constexpr int FACTORY_STEPS = 54;
constexpr int FRAMES_PER_SECOND = 15;
constexpr int LEPTONS_PER_CELL = 256;

using Ptr = char *;

template <class T> T &at(Ptr base, size_t offset) { return *reinterpret_cast<T *>(base + offset); }

Ptr image() {
    static Ptr base = reinterpret_cast<Ptr>(GetModuleHandleW(nullptr));
    return base;
}

struct List {
    explicit List(Ptr v) : items(at<Ptr *>(v, VectorClass_::Vector)), count(at<int>(v, DynamicVectorClass_::ActiveCount)) {}
    Ptr *begin() const { return items; }
    Ptr *end() const { return items + (items ? count : 0); }
    Ptr *items;
    int count;
};

List global_list(size_t rva) { return List(image() + rva); }

const char *const MISSIONS[] = {
    "sleep", "attack", "move", "qmove", "retreat", "guard", "sticky", "enter", "capture", "harvest",
    "guard_area", "return", "stop", "ambush", "hunt", "unload", "sabotage", "construction",
    "deconstruction", "repair", "rescue", "missile", "harmless", "open", "patrol"};
const char *const GAME_TYPES[] = {"campaign", "modem", "null_modem", "lan", "internet", "skirmish", "wdt"};

template <size_t N> const char *label(const char *const (&names)[N], int i) {
    return i >= 0 && i < int(N) ? names[i] : "none";
}

struct Kind {
    const char *name;
    size_t list;
    size_t type;
};
const Kind KINDS[] = {
    {"building", rva::Buildings, BuildingClass_::Class},
    {"infantry", rva::Infantry, InfantryClass_::Class},
    {"unit", rva::Units, UnitClass_::Class},
    {"aircraft", rva::Aircraft, AircraftClass_::Class},
};

struct Seen {
    int house;
    const Kind *kind;
    std::string type, name;
    int x, y;
    unsigned pass;
    int cargo[4] = {};
};

using Counts = std::map<int, std::map<std::string, int>>;

// Main thread only.
struct Tracker {
    std::unordered_map<Ptr, const Kind *> unfinished;
    Counts counts;
    std::map<int, long long> mined;
    std::unordered_map<int, Seen> objects;
    std::map<int, bool> defeated;
    unsigned pass = 0;
    int last_frame = -1;
    int last_sample = -1;
    ULONGLONG last_tick = 0;
    std::string scenario;
} tracker;

// Guarded by the lock.
struct Shared {
    std::mutex lock;
    std::condition_variable changed;
    std::string head, players, objects;
    std::deque<std::string> history;
    std::deque<std::pair<long, std::string>> events;
    long event_id = 0;
    long update = 0;
    long match = 0;
    ULONGLONG tick = 0;
    int build_us = 0;
} shared;

bool hooked = false;

struct Batch {
    bool reset = false;
    std::string head, players, objects, sample;
    std::vector<std::string> events;
};

int timer_left(Ptr timer, int frame) {
    int started = at<int>(timer, CDTimerClass_::Started);
    int delay = at<int>(timer, CDTimerClass_::DelayTime);
    return std::max(0, started == -1 ? delay : delay - (frame - started));
}

int tiberium_value(int slot, int amount) {
    List kinds = global_list(rva::Tiberiums);
    return slot < kinds.count && amount > 0 ? amount * at<int>(kinds.items[slot], TiberiumClass_::CreditValue) : 0;
}

int credits_total(Ptr house) {
    int total = at<int>(house, HouseClass_::Credits);
    int *stored = &at<int>(house, HouseClass_::Tiberium);
    for (int i = 0; i < 4; i++) total += tiberium_value(i, stored[i]);
    return total;
}

// The engine never fills HarvestedCredits.
void track_cargo(Json &j, Ptr object, Ptr type, Seen &seen) {
    if (!at<bool>(type, UnitTypeClass_::IsToHarvest) || at<bool>(type, UnitTypeClass_::IsToVeinHarvest)) return;
    int *now = &at<int>(object, TechnoClass_::Storage);
    int value = 0;
    for (int i = 0; i < 4; i++) {
        // Cargo falls only while unloading.
        tracker.mined[seen.house] += tiberium_value(i, seen.cargo[i] - now[i]);
        seen.cargo[i] = now[i];
        value += tiberium_value(i, now[i]);
    }
    j.key("cargo_value").num(value);
}

int sum_kills(Ptr house, size_t offset) {
    int total = 0;
    for (int i = 0; i < 20; i++) total += at<int>(house, offset + i * sizeof(int));
    return total;
}

void write_names(Json &j, Ptr type) {
    j.key("type").str(&at<char>(type, AbstractTypeClass_::IniName), 25);
    j.key("name").str(&at<char>(type, AbstractTypeClass_::GivenName), 49);
}

void write_production(Json &j, Ptr house) {
    j.key("production").open('[');
    for (Ptr factory : global_list(rva::Factories)) {
        if (!factory || at<Ptr>(factory, FactoryClass_::House) != house) continue;
        auto found = tracker.unfinished.find(at<Ptr>(factory, FactoryClass_::Object));
        if (found == tracker.unfinished.end()) continue;
        j.open('{').key("kind").str(found->second->name);
        write_names(j, at<Ptr>(found->first, found->second->type));
        j.key("progress").real(double(at<unsigned>(factory, FactoryClass_::Stage)) / FACTORY_STEPS);
        j.key("paused").flag(at<bool>(factory, FactoryClass_::IsSuspended));
        j.key("queued").num(List(factory + FactoryClass_::QueuedObjects).count);
        j.close('}');
    }
    j.close(']');
}

void write_supers(Json &j, Ptr house, int frame) {
    j.key("superweapons").open('[');
    for (Ptr super : List(house + HouseClass_::SuperWeapon)) {
        if (!super || !at<bool>(super, SuperClass_::IsPresent)) continue;
        j.open('{');
        write_names(j, at<Ptr>(super, SuperClass_::Class));
        j.key("ready").flag(at<bool>(super, SuperClass_::IsReady));
        j.key("paused").flag(at<bool>(super, SuperClass_::IsSuspended));
        j.key("frames_left").num(timer_left(super + SuperClass_::Control, frame));
        j.close('}');
    }
    j.close(']');
}

// Networked players see only their side.
bool house_visible(Ptr house, Ptr player, int game) {
    bool local = game == 0 || game == 5;
    return local || house == player || (player && at<bool>(player, HouseClass_::IsObserver));
}

void write_player(Json &j, Ptr house, Ptr player, int frame) {
    unsigned char *rgb = &at<unsigned char>(house, HouseClass_::RemapColorRGB);
    char color[8];
    snprintf(color, sizeof color, "#%02x%02x%02x", rgb[0], rgb[1], rgb[2]);
    auto number = [&](const char *name, size_t offset) { j.key(name).num(at<int>(house, offset)); };

    j.open('{');
    number("id", HouseClass_::HeapID);
    j.key("name").str(&at<char>(house, HouseClass_::IniName), 64);
    j.key("side").str(&at<char>(at<Ptr>(house, HouseClass_::Class), AbstractTypeClass_::IniName), 25);
    j.key("color").str(color);
    j.key("human").flag(at<bool>(house, HouseClass_::IsHuman));
    j.key("local").flag(house == player);
    j.key("observer").flag(at<bool>(house, HouseClass_::IsObserver));
    j.key("defeated").flag(at<bool>(house, HouseClass_::IsDefeated));
    j.key("allies").open('[');
    for (int i = 0; i < 64; i++)
        if (at<uint64_t>(house, HouseClass_::Allies) >> i & 1) j.num(i);
    j.close(']');
    j.key("credits").num(credits_total(house));
    number("credits_spent", HouseClass_::CreditsSpent);
    j.key("credits_harvested").num(tracker.mined[at<int>(house, HouseClass_::HeapID)]);
    number("storage_capacity", HouseClass_::Capacity);
    number("power", HouseClass_::Power);
    number("power_drain", HouseClass_::Drain);
    auto &counts = tracker.counts[at<int>(house, HouseClass_::HeapID)];
    j.key("buildings").num(counts["building"]);
    j.key("infantry").num(counts["infantry"]);
    j.key("units").num(counts["unit"]);
    j.key("aircraft").num(counts["aircraft"]);
    j.key("units_killed").num(sum_kills(house, HouseClass_::UnitsKilled));
    number("units_lost", HouseClass_::UnitsLost);
    j.key("buildings_killed").num(sum_kills(house, HouseClass_::BuildingsKilled));
    number("buildings_lost", HouseClass_::BuildingsLost);
    number("points", HouseClass_::PointTotal);
    write_production(j, house);
    write_supers(j, house, frame);
    j.close('}');
}

void write_sample(Json &j, Ptr house) {
    j.open('{').key("id").num(at<int>(house, HouseClass_::HeapID));
    j.key("credits").num(credits_total(house));
    j.key("harvested").num(tracker.mined[at<int>(house, HouseClass_::HeapID)]);
    j.key("spent").num(at<int>(house, HouseClass_::CreditsSpent));
    auto &counts = tracker.counts[at<int>(house, HouseClass_::HeapID)];
    j.key("army").num(counts["infantry"] + counts["unit"] + counts["aircraft"]);
    j.key("buildings").num(counts["building"]);
    j.close('}');
}

std::string event_text(const char *what, int frame, int id, const Seen &s, int from = -1) {
    Json j;
    j.open('{').key("event").str(what).key("frame").num(frame).key("object").num(id);
    j.key("house").num(s.house);
    if (from >= 0) j.key("from_house").num(from);
    j.key("kind").str(s.kind->name).key("type").str(s.type.c_str()).key("name").str(s.name.c_str());
    j.key("cell").open('[').num(s.x).num(s.y).close(']').close('}');
    return j.text;
}

void write_object(Json &j, Ptr object, Ptr type, Ptr house, const Kind &kind, Seen &seen) {
    int *pos = &at<int>(object, TechnoClass_::Position);
    double experience = at<double>(object, TechnoClass_::Veterancy + VeterancyClass_::Experience);
    Ptr target = at<Ptr>(object, TechnoClass_::TarCom);

    j.open('{').key("id").num(at<int>(object, TechnoClass_::ID)).key("kind").str(kind.name);
    write_names(j, type);
    j.key("house").num(at<int>(house, HouseClass_::HeapID));
    j.key("cell").open('[').num(seen.x).num(seen.y).close(']');
    j.key("position").open('[').num(pos[0]).num(pos[1]).num(pos[2]).close(']');
    j.key("health").num(at<int>(object, TechnoClass_::Strength));
    j.key("max_health").num(at<int>(type, ObjectTypeClass_::MaxStrength));
    j.key("cost").num(at<int>(type, TechnoTypeClass_::Cost));
    j.key("mission").str(label(MISSIONS, at<int>(object, TechnoClass_::CurrentMission)));
    j.key("rank").str(experience >= 2 ? "elite" : experience >= 1 ? "veteran" : "rookie");
    j.key("ammo").num(at<int>(object, TechnoClass_::Ammo));
    j.key("selected").flag(at<bool>(object, TechnoClass_::IsSelected));
    if (kind.list == rva::Buildings)
        j.key("repairing").flag(at<bool>(object, BuildingClass_::IsRepairing));
    if (kind.list == rva::Units) track_cargo(j, object, type, seen);
    if (target) j.key("target").num(at<int>(target, TechnoClass_::ID));
    j.close('}');
}

void scan_objects(Batch &batch, Json &j, Ptr player, int game, int frame) {
    unsigned pass = ++tracker.pass;
    tracker.unfinished.clear();
    tracker.counts.clear();
    j.open('[');
    for (const Kind &kind : KINDS) {
        for (Ptr object : global_list(kind.list)) {
            if (!object || !at<bool>(object, TechnoClass_::IsActive) || at<int>(object, TechnoClass_::Strength) <= 0) continue;
            Ptr house = at<Ptr>(object, TechnoClass_::House);
            Ptr type = at<Ptr>(object, kind.type);
            if (!house || !type) continue;

            int id = at<int>(object, TechnoClass_::ID);
            int owner = at<int>(house, HouseClass_::HeapID);
            bool hidden = at<bool>(object, TechnoClass_::IsInLimbo);
            bool visible = house_visible(house, player, game);
            auto found = tracker.objects.find(id);

            // Passengers stay known while inside.
            if (hidden) {
                if (found != tracker.objects.end()) found->second.pass = pass;
                else tracker.unfinished[object] = &kind;
                continue;
            }

            int *pos = &at<int>(object, TechnoClass_::Position);
            if (found == tracker.objects.end()) {
                if (!visible) continue;
                Seen s{owner, &kind, std::string(&at<char>(type, AbstractTypeClass_::IniName), strnlen(&at<char>(type, AbstractTypeClass_::IniName), 25)),
                       std::string(&at<char>(type, AbstractTypeClass_::GivenName), strnlen(&at<char>(type, AbstractTypeClass_::GivenName), 49)),
                       pos[0] / LEPTONS_PER_CELL, pos[1] / LEPTONS_PER_CELL, pass, {}};
                found = tracker.objects.emplace(id, std::move(s)).first;
                if (!batch.reset) batch.events.push_back(event_text("created", frame, id, found->second));
            }
            Seen &seen = found->second;
            seen.pass = pass;
            seen.x = pos[0] / LEPTONS_PER_CELL;
            seen.y = pos[1] / LEPTONS_PER_CELL;
            if (seen.house != owner) {
                int from = seen.house;
                seen.house = owner;
                batch.events.push_back(event_text("owner_changed", frame, id, seen, from));
            }
            if (visible) write_object(j, object, type, house, kind, seen);
        }
    }
    j.close(']');

    for (auto it = tracker.objects.begin(); it != tracker.objects.end(); ) {
        if (it->second.pass != pass) {
            batch.events.push_back(event_text("removed", frame, it->first, it->second));
            it = tracker.objects.erase(it);
        } else {
            tracker.counts[it->second.house][it->second.kind->name]++;
            ++it;
        }
    }
}

void note_defeat(Batch &batch, Ptr house, int frame) {
    int id = at<int>(house, HouseClass_::HeapID);
    bool now = at<bool>(house, HouseClass_::IsDefeated);
    bool &before = tracker.defeated[id];
    if (now && !before) {
        Json j;
        j.open('{').key("event").str("defeated").key("frame").num(frame).key("house").num(id).close('}');
        batch.events.push_back(j.text);
    }
    before = now;
}

void publish(Batch &batch, int build_us) {
    std::lock_guard guard(shared.lock);
    if (batch.reset) {
        shared.history.clear();
        shared.events.clear();
        shared.match++;
    }
    shared.head = std::move(batch.head);
    shared.players = std::move(batch.players);
    shared.objects = std::move(batch.objects);
    if (!batch.sample.empty()) shared.history.push_back(std::move(batch.sample));
    if (shared.history.size() > MAX_HISTORY) shared.history.pop_front();
    for (std::string &e : batch.events) shared.events.emplace_back(++shared.event_id, std::move(e));
    while (shared.events.size() > MAX_EVENTS) shared.events.pop_front();
    shared.update++;
    shared.tick = GetTickCount64();
    shared.build_us = build_us;
    shared.changed.notify_all();
}

void take_snapshot() {
    ULONGLONG now = GetTickCount64();
    Ptr scenario = at<Ptr>(image(), rva::Scen);
    if (!scenario || now - tracker.last_tick < SNAPSHOT_MS) return;
    tracker.last_tick = now;
    auto begin = std::chrono::steady_clock::now();

    int frame = at<int>(image(), rva::Frame);
    int game = at<int>(image(), rva::Session + SessionClass_::Type);
    Ptr player = at<Ptr>(image(), rva::PlayerPtr);
    const char *map = &at<char>(scenario, ScenarioClass_::ScenarioName);

    Batch batch;
    if (frame < tracker.last_frame || tracker.last_frame < 0 || tracker.scenario != map) {
        batch.reset = true;
        tracker = Tracker{};
        tracker.last_tick = now;
        tracker.scenario = map;
    }
    tracker.last_frame = frame;

    Json head;
    head.key("frame").num(frame).key("game_seconds").num(frame / FRAMES_PER_SECOND);
    head.key("game_type").str(label(GAME_TYPES, game)).key("map").str(map, 260);
    head.key("title").str(&at<char>(scenario, ScenarioClass_::Description), 44);
    batch.head = std::move(head.text);

    Json objects;
    scan_objects(batch, objects, player, game, frame);
    batch.objects = std::move(objects.text);

    bool sampling = tracker.last_sample < 0 || frame - tracker.last_sample >= HISTORY_FRAMES;
    Json players, sample;
    players.open('[');
    sample.open('{').key("frame").num(frame).key("players").open('[');
    for (Ptr house : global_list(rva::Houses)) {
        if (!house || !house_visible(house, player, game)) continue;
        write_player(players, house, player, frame);
        write_sample(sample, house);
        note_defeat(batch, house, frame);
    }
    players.close(']');
    batch.players = std::move(players.text);
    if (sampling) {
        tracker.last_sample = frame;
        batch.sample = std::move(sample.close(']').close('}').text);
    }

    auto took = std::chrono::steady_clock::now() - begin;
    publish(batch, int(std::chrono::duration_cast<std::chrono::microseconds>(took).count()));
}

// Replaces one call in Main_Loop.
void on_frame() {
    try {
        take_snapshot();
    } catch (...) {
    }
    reinterpret_cast<void (*)()>(image() + rva::Sync_Delay)();
}

bool build_matches() {
    Ptr base = image();
    auto *nt = reinterpret_cast<IMAGE_NT_HEADERS64 *>(base + reinterpret_cast<IMAGE_DOS_HEADER *>(base)->e_lfanew);
    if (nt->OptionalHeader.Magic != IMAGE_NT_OPTIONAL_HDR64_MAGIC) return false;
    auto dir = nt->OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_DEBUG];
    auto *entry = reinterpret_cast<IMAGE_DEBUG_DIRECTORY *>(base + dir.VirtualAddress);
    for (size_t i = 0; dir.VirtualAddress && i < dir.Size / sizeof *entry; i++) {
        if (entry[i].Type != IMAGE_DEBUG_TYPE_CODEVIEW || !entry[i].AddressOfRawData) continue;
        Ptr record = base + entry[i].AddressOfRawData;
        if (!memcmp(record, "RSDS", 4) && !memcmp(record + 4, PDB_GUID, 16)) return true;
    }
    return false;
}

// A call reaches only two gigabytes.
unsigned char *alloc_near(Ptr site) {
    for (Ptr p = site + 0x1000000; p < site + 0x70000000; p += 0x10000) {
        auto want = reinterpret_cast<void *>(reinterpret_cast<uintptr_t>(p) & ~uintptr_t(0xFFFF));
        if (void *got = VirtualAlloc(want, 4096, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE))
            return static_cast<unsigned char *>(got);
    }
    return nullptr;
}

std::string header_text() {
    Json j;
    j.open('{').key("version").num(Telemetry::VERSION).key("supported").flag(hooked);
    j.key("in_game").flag(hooked && shared.update && at<bool>(image(), rva::GameActive));
    j.key("match").num(shared.match).key("update").num(shared.update);
    j.key("age_ms").num(shared.update ? GetTickCount64() - shared.tick : -1);
    j.key("build_us").num(shared.build_us);
    return j.text;
}

template <class Items, class Text> std::string join(const Items &items, Text text) {
    std::string out = "[";
    for (const auto &item : items) {
        std::string part = text(item);
        if (part.empty()) continue;
        if (out.size() > 1) out += ',';
        out += part;
    }
    return out + "]";
}

}  // namespace

bool Telemetry::install_hook() {
    if (!build_matches()) return false;
    Ptr site = image() + rva::HookSite;
    if (at<unsigned char>(site, 0) != 0xE8 || site + 5 + at<int>(site, 1) != image() + rva::Sync_Delay) return false;

    unsigned char *thunk = alloc_near(site);
    if (!thunk) return false;
    // jmp [rip+0], then the address.
    const unsigned char jump[] = {0xFF, 0x25, 0, 0, 0, 0};
    void *target = reinterpret_cast<void *>(&on_frame);
    memcpy(thunk, jump, sizeof jump);
    memcpy(thunk + sizeof jump, &target, sizeof target);

    DWORD old;
    if (!VirtualProtect(thunk, 4096, PAGE_EXECUTE_READ, &old)) return false;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    at<int>(site, 1) = int(reinterpret_cast<Ptr>(thunk) - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return hooked = true;
}

bool Telemetry::hook_ready() { return hooked; }

std::string Telemetry::health_json() {
    std::lock_guard guard(shared.lock);
    return header_text() + "}";
}

std::string Telemetry::state_json(bool with_objects) {
    std::lock_guard guard(shared.lock);
    std::string out = header_text();
    if (shared.update) {
        out += "," + shared.head + ",\"players\":" + shared.players;
        if (with_objects) out += ",\"objects\":" + shared.objects;
    }
    return out + "}";
}

std::string Telemetry::objects_json() {
    std::lock_guard guard(shared.lock);
    return shared.update ? shared.objects : "[]";
}

std::string Telemetry::history_json() {
    std::lock_guard guard(shared.lock);
    return join(shared.history, [](const std::string &s) { return s; });
}

std::string Telemetry::events_json(long since) {
    std::lock_guard guard(shared.lock);
    return join(shared.events, [since](const auto &e) {
        return e.first > since ? "{\"seq\":" + std::to_string(e.first) + "," + e.second.substr(1) : std::string();
    });
}

long Telemetry::wait_update(long seen, int timeout_ms) {
    std::unique_lock guard(shared.lock);
    shared.changed.wait_for(guard, std::chrono::milliseconds(timeout_ms), [seen] { return shared.update != seen; });
    return shared.update;
}
