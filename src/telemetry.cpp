#include "telemetry.h"

#include <windows.h>
#include <zlib.h>

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <cwctype>
#include <deque>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include "json.h"
#include "offsets.h"

namespace {

constexpr int SNAPSHOT_MS = 200;
constexpr int HISTORY_FRAMES = 75;
constexpr int MAP_FRAMES = 225;
constexpr int INCOME_FRAMES = 900;
constexpr int SOLD_MISSION = 18;
constexpr int BUILDUP_MISSION = 17;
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

#include "analysis.h"
#include "recorder.h"

struct Seen {
    int house;
    const Kind *kind;
    std::string type, name;
    int x, y;
    unsigned pass;
    Ptr type_data;
    int cargo[4] = {};
    bool seen = true;
};

struct Kill {
    int killer;
    bool sold;
};

struct Score {
    long long lost[CAT_COUNT] = {}, killed[CAT_COUNT] = {}, value[CAT_COUNT] = {};
    long long idle[4] = {};
    bool can_build[4] = {}, busy[4] = {};
    std::deque<std::pair<int, long long>> mined;
};

using Counts = std::map<int, std::map<std::string, int>>;

// Main thread only.
struct Tracker {
    std::unordered_map<Ptr, const Kind *> unfinished;
    Counts counts;
    std::map<int, long long> mined;
    std::map<int, Score> scores;
    std::unordered_map<int, Kill> kills;
    int last_map = -1;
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
    std::string head, players, objects, score, types = "{}", map = "{}";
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
    std::string head, players, objects, score, sample, types, map;
    std::vector<std::string> events;
};

int timer_left(Ptr timer, int frame) {
    int started = at<int>(timer, CDTimerClass_::Started);
    int delay = at<int>(timer, CDTimerClass_::DelayTime);
    return std::max(0, started == -1 ? delay : delay - (frame - started));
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

void write_type(Json &j, Ptr type) {
    j.key("type").str(&at<char>(type, AbstractTypeClass_::IniName), 25);
}

void write_names(Json &j, Ptr type) {
    write_type(j, type);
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

// Campaigns call every house "Computer".
const char *house_name(Ptr house, Ptr player, int game) {
    if (game != 0 || house != player) return &at<char>(house, HouseClass_::IniName);
    const char *handle = &at<char>(image() + rva::Session, SessionClass_::Handle);
    return *handle ? handle : "Player";
}

void write_player(Json &j, Ptr house, Ptr player, int frame) {
    unsigned char *rgb = &at<unsigned char>(house, HouseClass_::RemapColorRGB);
    char color[8];
    snprintf(color, sizeof color, "#%02x%02x%02x", rgb[0], rgb[1], rgb[2]);
    auto number = [&](const char *name, size_t offset) { j.key(name).num(at<int>(house, offset)); };

    j.open('{');
    number("id", HouseClass_::HeapID);
    j.key("name").str(house_name(house, player, at<int>(image(), rva::Session + SessionClass_::Type)), 64);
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

long long recent_income(const Score &score) {
    return score.mined.empty() ? 0 : score.mined.back().second - score.mined.front().second;
}

void write_sample(Json &j, Ptr house) {
    j.open('{').key("id").num(at<int>(house, HouseClass_::HeapID));
    j.key("credits").num(credits_total(house));
    j.key("harvested").num(tracker.mined[at<int>(house, HouseClass_::HeapID)]);
    j.key("spent").num(at<int>(house, HouseClass_::CreditsSpent));
    auto &counts = tracker.counts[at<int>(house, HouseClass_::HeapID)];
    j.key("army").num(counts["infantry"] + counts["unit"] + counts["aircraft"]);
    j.key("buildings").num(counts["building"]);
    Score &score = tracker.scores[at<int>(house, HouseClass_::HeapID)];
    j.key("income").num(recent_income(score)).key("army_value").num(score.value[CAT_ARMY]);
    j.close('}');
}

std::string event_text(const char *what, int frame, int id, const Seen &s, int from = -1, int killer = -1) {
    Json j;
    j.open('{').key("event").str(what).key("frame").num(frame).key("object").num(id);
    j.key("house").num(s.house);
    if (from >= 0) j.key("from_house").num(from);
    if (killer >= 0) j.key("by").num(killer);
    j.key("kind").str(s.kind->name).key("type").str(s.type.c_str()).key("name").str(s.name.c_str());
    j.key("cell").open('[').num(s.x).num(s.y).close(']').key("seen").flag(s.seen).close('}');
    return j.text;
}

void write_object(Json &j, Ptr object, Ptr type, Ptr house, const Kind &kind, Seen &seen) {
    int *pos = &at<int>(object, TechnoClass_::Position);
    double experience = at<double>(object, TechnoClass_::Veterancy + VeterancyClass_::Experience);
    Ptr target = at<Ptr>(object, TechnoClass_::TarCom);

    j.open('{').key("id").num(at<int>(object, TechnoClass_::ID)).key("kind").str(kind.name);
    write_type(j, type);
    j.key("house").num(at<int>(house, HouseClass_::HeapID));
    j.key("cell").open('[').num(seen.x).num(seen.y).close(']');
    j.key("position").open('[').num(pos[0]).num(pos[1]).num(pos[2]).close(']');
    j.key("health").num(at<int>(object, TechnoClass_::Strength));
    j.key("mission").str(label(MISSIONS, at<int>(object, TechnoClass_::CurrentMission)));
    j.key("rank").str(experience >= 2 ? "elite" : experience >= 1 ? "veteran" : "rookie");
    j.key("ammo").num(at<int>(object, TechnoClass_::Ammo));
    j.key("seen").flag(seen.seen);
    j.key("selected").flag(at<bool>(object, TechnoClass_::IsSelected));
    if (kind.list == rva::Buildings)
        j.key("repairing").flag(at<bool>(object, BuildingClass_::IsRepairing));
    if (kind.list == rva::Units) track_cargo(j, object, type, seen);
    if (target) j.key("target").num(at<int>(target, TechnoClass_::ID));
    j.close('}');
}

Ptr find_house(int id) {
    for (Ptr house : global_list(rva::Houses))
        if (house && at<int>(house, HouseClass_::HeapID) == id) return house;
    return nullptr;
}

void note_removal(Batch &batch, int id, const Seen &seen, Ptr player, int game, int frame) {
    auto found = tracker.kills.find(id);
    if (found == tracker.kills.end()) {
        batch.events.push_back(event_text("removed", frame, id, seen));
        return;
    }
    Kill kill = found->second;
    tracker.kills.erase(found);
    if (kill.sold) {
        batch.events.push_back(event_text("sold", frame, id, seen));
        return;
    }
    int cost = at<int>(seen.type_data, TechnoTypeClass_::Cost);
    Category category = type_category(*seen.kind, seen.type_data);
    tracker.scores[seen.house].lost[category] += cost;
    Ptr killer = find_house(kill.killer);
    bool friendly = kill.killer == seen.house || (killer && at<uint64_t>(killer, HouseClass_::Allies) >> seen.house & 1);
    if (killer && !friendly) tracker.scores[kill.killer].killed[category] += cost;
    bool known = killer && house_visible(killer, player, game);
    batch.events.push_back(event_text("destroyed", frame, id, seen, -1, known ? kill.killer : -1));
}

// Runs inside the engine's kill function.
void note_kill(Ptr victim, Ptr source, const Kind &kind) {
    bool building = kind.list == rva::Buildings;
    record_kill(victim, source, kind, at<int>(image(), rva::Frame));
    Ptr house = source ? at<Ptr>(source, TechnoClass_::House) : nullptr;
    bool sold = building && !source && at<int>(victim, TechnoClass_::CurrentMission) == SOLD_MISSION;
    tracker.kills.insert_or_assign(at<int>(victim, TechnoClass_::ID), Kill{house ? at<int>(house, HouseClass_::HeapID) : -1, sold});
}

template <size_t Original, int Which> void on_kill(Ptr victim, Ptr source) {
    try {
        note_kill(victim, source, KINDS[Which]);
    } catch (...) {
    }
    reinterpret_cast<void (*)(Ptr, Ptr)>(image() + Original)(victim, source);
}

void update_scores(int frame, int passed) {
    for (Ptr factory : global_list(rva::Factories)) {
        Ptr house = factory ? at<Ptr>(factory, FactoryClass_::House) : nullptr;
        auto found = tracker.unfinished.find(factory ? at<Ptr>(factory, FactoryClass_::Object) : nullptr);
        if (!house || found == tracker.unfinished.end()) continue;
        bool working = !at<bool>(factory, FactoryClass_::IsSuspended) && at<unsigned>(factory, FactoryClass_::Stage) < FACTORY_STEPS;
        if (working) tracker.scores[at<int>(house, HouseClass_::HeapID)].busy[found->second - KINDS] = true;
    }
    for (auto &[house, score] : tracker.scores) {
        for (int i = 0; i < 4; i++)
            if (score.can_build[i] && !score.busy[i]) score.idle[i] += passed;
        score.mined.emplace_back(frame, tracker.mined[house]);
        while (score.mined.size() > 1 && score.mined[1].first <= frame - INCOME_FRAMES) score.mined.pop_front();
    }
}

void write_values(Json &j, const char *name, const long long (&values)[CAT_COUNT]) {
    long long total = 0;
    j.key(name).open('{');
    for (int i = 0; i < CAT_COUNT; i++) {
        j.key(CATEGORY_NAMES[i]).num(values[i]);
        total += values[i];
    }
    j.key("total").num(total).close('}');
}

void write_score(Json &j, int id) {
    const Score &score = tracker.scores[id];
    j.open('{').key("id").num(id).key("income_per_minute").num(recent_income(score));
    write_values(j, "value", score.value);
    write_values(j, "lost", score.lost);
    write_values(j, "killed", score.killed);
    j.key("idle_production_seconds").open('{');
    for (int i = 0; i < 4; i++) j.key(KINDS[i].name).num(score.idle[i] / FRAMES_PER_SECOND);
    j.close('}').close('}');
}

void scan_objects(Batch &batch, Json &j, Ptr player, int game, int frame) {
    unsigned pass = ++tracker.pass;
    tracker.unfinished.clear();
    tracker.counts.clear();
    for (auto &[house, score] : tracker.scores) {
        std::fill_n(score.value, int(CAT_COUNT), 0);
        std::fill_n(score.can_build, 4, false);
        std::fill_n(score.busy, 4, false);
    }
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
                       pos[0] / LEPTONS_PER_CELL, pos[1] / LEPTONS_PER_CELL, pass, type, {}, player_sees(object, type, house, kind, player)};
                found = tracker.objects.emplace(id, std::move(s)).first;
                if (!batch.reset) batch.events.push_back(event_text("created", frame, id, found->second));
            }
            Seen &seen = found->second;
            seen.pass = pass;
            seen.seen = player_sees(object, type, house, kind, player);
            seen.x = pos[0] / LEPTONS_PER_CELL;
            seen.y = pos[1] / LEPTONS_PER_CELL;
            if (seen.house != owner) {
                int from = seen.house;
                seen.house = owner;
                // A capture also reports a kill.
                tracker.kills.erase(id);
                batch.events.push_back(event_text("owner_changed", frame, id, seen, from));
            }
            if (kind.list == rva::Buildings && at<int>(object, TechnoClass_::CurrentMission) != BUILDUP_MISSION)
                for (int i = 0; i < 4; i++)
                    if (at<int>(type, BuildingTypeClass_::ToBuild) == KINDS[i].builds) tracker.scores[owner].can_build[i] = true;
            if (visible) write_object(j, object, type, house, kind, seen);
        }
    }
    j.close(']');

    for (auto it = tracker.objects.begin(); it != tracker.objects.end(); ) {
        if (it->second.pass != pass) {
            note_removal(batch, it->first, it->second, player, game, frame);
            it = tracker.objects.erase(it);
        } else {
            const Seen &seen = it->second;
            tracker.counts[seen.house][seen.kind->name]++;
            tracker.scores[seen.house].value[type_category(*seen.kind, seen.type_data)] += at<int>(seen.type_data, TechnoTypeClass_::Cost);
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
    shared.score = std::move(batch.score);
    if (!batch.types.empty()) shared.types = std::move(batch.types);
    if (!batch.map.empty()) shared.map = std::move(batch.map);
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
    int passed = batch.reset ? 0 : frame - tracker.last_frame;
    tracker.last_frame = frame;

    Json head;
    head.key("frame").num(frame).key("game_seconds").num(frame / FRAMES_PER_SECOND);
    head.key("game_type").str(label(GAME_TYPES, game)).key("map").str(map, 260);
    head.key("title").str(&at<char>(scenario, ScenarioClass_::Description), 44);
    batch.head = std::move(head.text);

    Json objects;
    scan_objects(batch, objects, player, game, frame);
    batch.objects = std::move(objects.text);
    update_scores(frame, passed);

    bool local = game == 0 || game == 5;
    int explorer = local || !player ? -1 : at<int>(player, HouseClass_::HeapID);
    if (batch.reset) batch.types = types_text();
    if (tracker.last_map < 0 || frame - tracker.last_map >= MAP_FRAMES) {
        tracker.last_map = frame;
        batch.map = map_text(scenario, explorer, player ? at<int>(player, HouseClass_::HeapID) : -1);
    }
    if (batch.reset) start_recording(batch.head, batch.map, map, !local, player ? at<int>(player, HouseClass_::HeapID) : -1);
    record_snapshot(frame, explorer, [&](Ptr house) { return house_visible(house, player, game); },
                    [&](Ptr house) { return house_name(house, player, game); });

    bool sampling = tracker.last_sample < 0 || frame - tracker.last_sample >= HISTORY_FRAMES;
    Json players, sample, scores;
    players.open('[');
    scores.open('[');
    sample.open('{').key("frame").num(frame).key("players").open('[');
    for (Ptr house : global_list(rva::Houses)) {
        if (!house || !house_visible(house, player, game)) continue;
        write_player(players, house, player, frame);
        write_sample(sample, house);
        write_score(scores, at<int>(house, HouseClass_::HeapID));
        note_defeat(batch, house, frame);
    }
    players.close(']');
    batch.players = std::move(players.text);
    batch.score = std::move(scores.close(']').text);
    if (sampling) {
        tracker.last_sample = frame;
        batch.sample = std::move(sample.close(']').close('}').text);
    }

    auto took = std::chrono::steady_clock::now() - begin;
    publish(batch, int(std::chrono::duration_cast<std::chrono::microseconds>(took).count()));
}

// Holds the player's orders until sent.
void note_orders(size_t &recorded) {
    Ptr queue = image() + rva::OutList;
    size_t count = at<size_t>(queue, _Deque_val_::_Mysize), size = at<size_t>(queue, _Deque_val_::_Mapsize);
    Ptr *blocks = at<Ptr *>(queue, _Deque_val_::_Map);
    size_t first = at<size_t>(queue, _Deque_val_::_Myoff);
    int frame = at<int>(image(), rva::Frame);
    for (size_t i = recorded; recorder.active && size && i < count; i++)
        record_order(blocks[(first + i) & (size - 1)], frame);
}

// The engine clears these within the frame.
void note_result() {
    auto set = [](size_t rva) { return at<bool>(image(), rva); };
    const char *result = set(rva::PlayerWins) ? "won" : set(rva::PlayerLoses) ? "lost" :
                         set(rva::PlayerRestarts) ? "restarted" : set(rva::PlayerAborts) ? "quit" : nullptr;
    if (!result || !recorder.active) return;
    // Skirmish flags name the wrong house.
    Ptr player = at<Ptr>(image(), rva::PlayerPtr);
    bool campaign = at<int>(image(), rva::Session + SessionClass_::Type) == 0;
    if (!campaign && player && (set(rva::PlayerWins) || set(rva::PlayerLoses)))
        result = at<bool>(player, HouseClass_::IsDefeated) ? "lost" : "won";
    // Keep the final state too.
    tracker.last_tick = 0;
    take_snapshot();
    record_end(result, at<int>(image(), rva::Frame));
}

// Replaces one call in Main_Loop.
void on_queue() {
    // Network games may send orders later.
    static size_t recorded = 0;
    try {
        note_orders(recorded);
    } catch (...) {
    }
    reinterpret_cast<void (*)()>(image() + rva::Queue_AI)();
    try {
        int game = at<int>(image(), rva::Session + SessionClass_::Type);
        recorded = game == 0 || game == 5 ? 0 : at<size_t>(image() + rva::OutList, _Deque_val_::_Mysize);
        note_result();
    } catch (...) {
    }
}

// Replaces one call in Main_Loop.
void on_frame() {
    try {
        record_input(at<int>(image(), rva::Frame));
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
    j.key("build_us").num(shared.build_us).key("recorded_bytes").num(recorded_bytes);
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

// Points one call at our function.
bool redirect_call(size_t site_rva, size_t original, void *target) {
    Ptr site = image() + site_rva;
    if (at<unsigned char>(site, 0) != 0xE8 || site + 5 + at<int>(site, 1) != image() + original) return false;

    unsigned char *thunk = alloc_near(site);
    if (!thunk) return false;
    // jmp [rip+0], then the address.
    const unsigned char jump[] = {0xFF, 0x25, 0, 0, 0, 0};
    memcpy(thunk, jump, sizeof jump);
    memcpy(thunk + sizeof jump, &target, sizeof target);

    DWORD old;
    if (!VirtualProtect(thunk, 4096, PAGE_EXECUTE_READ, &old)) return false;
    if (!VirtualProtect(site, 5, PAGE_EXECUTE_READWRITE, &old)) return false;
    at<int>(site, 1) = int(reinterpret_cast<Ptr>(thunk) - (site + 5));
    VirtualProtect(site, 5, old, &old);
    FlushInstructionCache(GetCurrentProcess(), site, 5);
    return true;
}

}  // namespace

bool Telemetry::install_hook() {
    if (!build_matches()) return false;
    if (!redirect_call(rva::HookSite, rva::Sync_Delay, reinterpret_cast<void *>(&on_frame))) return false;
    redirect_call(rva::QueueSite, rva::Queue_AI, reinterpret_cast<void *>(&on_queue));
    DWORD old;
    // Swap the engine's kill functions.
    struct Slot { size_t slot, original; void *hook; };
    const Slot slots[] = {
        {rva::BuildingKillSlot, rva::TechnoKill, reinterpret_cast<void *>(&on_kill<rva::TechnoKill, 0>)},
        {rva::InfantryKillSlot, rva::TechnoKill, reinterpret_cast<void *>(&on_kill<rva::TechnoKill, 1>)},
        {rva::AircraftKillSlot, rva::TechnoKill, reinterpret_cast<void *>(&on_kill<rva::TechnoKill, 3>)},
        {rva::UnitKillSlot, rva::UnitKill, reinterpret_cast<void *>(&on_kill<rva::UnitKill, 2>)},
    };
    for (const Slot &s : slots) {
        Ptr place = image() + s.slot;
        if (at<Ptr>(place, 0) != image() + s.original || !VirtualProtect(place, 8, PAGE_READWRITE, &old)) continue;
        at<void *>(place, 0) = s.hook;
        VirtualProtect(place, 8, old, &old);
    }
    return hooked = true;
}

bool Telemetry::hook_ready() { return hooked; }

std::string Telemetry::health_json() {
    std::lock_guard guard(shared.lock);
    return header_text() + "}";
}

std::string Telemetry::state_json(bool players, bool objects, bool score) {
    std::lock_guard guard(shared.lock);
    std::string out = header_text();
    if (shared.update) {
        out += "," + shared.head;
        if (players) out += ",\"players\":" + shared.players;
        if (score) out += ",\"score\":" + shared.score;
        if (objects) out += ",\"objects\":" + shared.objects;
    }
    return out + "}";
}

std::string Telemetry::objects_json() {
    std::lock_guard guard(shared.lock);
    return shared.update ? shared.objects : "[]";
}

std::string Telemetry::types_json() {
    std::lock_guard guard(shared.lock);
    return shared.types;
}

std::string Telemetry::map_json() {
    std::lock_guard guard(shared.lock);
    return shared.map;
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
