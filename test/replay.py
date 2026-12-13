#!/usr/bin/env python3
"""Serve the web interface from a recording, without the game."""
import argparse
import collections
import http.server
import json
import pathlib
import re
import sys
import threading
import time
import urllib.parse

ROOT = pathlib.Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))
import report  # noqa: E402

GAME_FPS = 15
FACTORY_STEPS = 54
# Building footprints, indexed by engine size.
FOOTPRINTS = (11, 21, 12, 22, 23, 32, 33, 35, 42, 33, 13, 31, 43, 14, 15, 26, 25, 53, 44, 34, 64, 0)
CATEGORIES = ("army", "economy", "technology", "defense")


class Replay:
    """Turns recorded lines into API answers."""

    def __init__(self, path):
        self.lines = report.replay(path)
        self.summary = report.Summary()
        self.match = None
        self.known, self.kills, self.events, self.history = {}, {}, [], []
        self.defeated, self.mined = set(), collections.defaultdict(collections.deque)
        self.lock = threading.Lock()

    def advance(self, frame):
        """Apply lines up to a frame."""
        with self.lock:
            for self.match, line in self.lines:
                self.summary.step(self.match, line)
                if line["t"] == "kill":
                    self.kills[line["victim"]] = line
                elif line["t"] == "snap":
                    self.track_snapshot()
                    if self.match.frame >= frame:
                        return True
            return False

    def house_name(self, key):
        # Never show the recorded player's handle.
        if key == self.match.header["local_player"]:
            return "burchet"
        return self.match.tables["house"][key]["name"]

    def objects(self):
        for kind in report.KINDS:
            for key, o in self.match.tables[kind].items():
                if o.get("IsActive") and o.get("Strength", 0) > 0:
                    yield key, kind, o

    def cell(self, o):
        leptons = self.match.header["cell_leptons"]
        return [o.get("Position.X", 0) // leptons, o.get("Position.Y", 0) // leptons]

    def add_event(self, what, house, **extra):
        self.events.append({"seq": len(self.events) + 1, "event": what, "frame": self.match.frame, "house": house, **extra})

    def add_object_event(self, what, key, seen, **extra):
        kind, name, house, cell = seen
        self.add_event(what, house, object=key, kind=kind, type=name,
                       name=self.match.types[kind][name]["name"], cell=cell, seen=True, **extra)

    def track_snapshot(self):
        now = {}
        for key, kind, o in self.objects():
            if o.get("IsInLimbo") and key not in self.known:
                continue
            now[key] = (kind, o["type"], o["house"], self.cell(o))
        first = not self.history
        for key, seen in now.items():
            before = self.known.get(key)
            if before is None and not first:
                self.add_object_event("created", key, seen)
            elif before and before[2] != seen[2]:
                self.kills.pop(key, None)
                self.add_object_event("owner_changed", key, seen, from_house=before[2])
        for key in self.known.keys() - now.keys():
            self.note_removal(key, self.known[key])
        self.known = now
        for key, house in self.match.tables["house"].items():
            mined = self.mined[key]
            mined.append((self.match.frame, self.summary.mined[key]))
            while len(mined) > 1 and mined[1][0] <= self.match.frame - 900:
                mined.popleft()
            if house.get("IsDefeated") and key not in self.defeated:
                self.defeated.add(key)
                self.add_event("defeated", key)
        if first or self.match.frame - self.history[-1]["frame"] >= 75:
            players = [self.sample(key) for key in self.match.tables["house"]]
            self.history = (self.history + [{"frame": self.match.frame, "players": players}])[-2000:]

    def note_removal(self, key, seen):
        kill = self.kills.pop(key, None)
        if not kill:
            return self.add_object_event("removed", key, seen)
        missions = self.match.header["missions"]
        if "source" not in kill and missions[kill["mission"]] == report.SOLD_MISSION:
            return self.add_object_event("sold", key, seen)
        by = {"by": kill["source_house"]} if "source_house" in kill else {}
        self.add_object_event("destroyed", key, seen, **by)

    def values(self, key):
        totals = collections.Counter()
        for kind, name, house, _ in self.known.values():
            if house == key:
                totals[self.summary.category(self.match, kind, name)] += self.match.types[kind][name].get("Cost", 0)
        return totals

    def income(self, key):
        mined = self.mined[key]
        return mined[-1][1] - mined[0][1] if mined else 0

    def counts(self, key):
        return collections.Counter(kind for kind, _, house, _ in self.known.values() if house == key)

    def sample(self, key):
        house, counts = self.match.tables["house"][key], self.counts(key)
        return {"id": key, "credits": report.house_credits(self.match, house), "harvested": self.summary.mined[key],
                "spent": house.get("CreditsSpent", 0), "army": counts["infantry"] + counts["unit"] + counts["aircraft"],
                "buildings": counts["building"], "income": self.income(key), "army_value": self.values(key)["army"]}

    def production(self, key):
        found = []
        for factory in self.match.tables["factory"].values():
            made = factory.get("object")
            kind = next((k for k in report.KINDS if made in self.match.tables[k]), None)
            if factory["house"] != key or not kind:
                continue
            name = factory["type"]
            found.append({"kind": kind, "type": name, "name": self.match.types[kind][name]["name"],
                          "progress": factory.get("Stage", 0) / FACTORY_STEPS,
                          "paused": bool(factory.get("IsSuspended")), "queued": len(factory.get("queue", []))})
        return found

    def superweapons(self, key):
        found = []
        for item in self.match.tables["super"].values():
            if item["house"] != key or not item.get("IsPresent"):
                continue
            delay, started = item.get("Control.DelayTime", 0), item.get("Control.Started", 0)
            left = delay if started == -1 else delay - (self.match.frame - started)
            # Recordings lack the display names.
            name = re.sub(r"(?<=[a-z])(?=[A-Z])|(?<=[A-Z])(?=[A-Z][a-z])", " ", item["type"].removesuffix("Special"))
            found.append({"type": item["type"], "name": name, "ready": bool(item.get("IsReady")),
                          "paused": bool(item.get("IsSuspended")), "frames_left": max(0, left)})
        return found

    def player(self, key):
        house, counts = self.match.tables["house"][key], self.counts(key)
        allies, color = house.get("Allies.Bits", 0), "RemapColorRGB."
        kills = lambda name: sum(house.get(f"{name}.{i}", 0) for i in range(20))
        return {"id": key, "name": self.house_name(key), "side": house["side"],
                "color": "#%02x%02x%02x" % tuple(house.get(color + c, 0) for c in ("Red", "Green", "Blue")),
                "human": bool(house.get("IsHuman")), "local": key == self.match.header["local_player"],
                "observer": bool(house.get("IsObserver")), "defeated": bool(house.get("IsDefeated")),
                "allies": [i for i in range(64) if allies >> i & 1],
                "credits": report.house_credits(self.match, house), "credits_spent": house.get("CreditsSpent", 0),
                "credits_harvested": self.summary.mined[key], "storage_capacity": house.get("Capacity", 0),
                "power": house.get("Power", 0), "power_drain": house.get("Drain", 0),
                "buildings": counts["building"], "infantry": counts["infantry"], "units": counts["unit"],
                "aircraft": counts["aircraft"], "units_killed": kills("UnitsKilled"),
                "units_lost": house.get("UnitsLost", 0), "buildings_killed": kills("BuildingsKilled"),
                "buildings_lost": house.get("BuildingsLost", 0), "points": house.get("PointTotal", 0),
                "production": self.production(key), "superweapons": self.superweapons(key)}

    def score(self, key):
        groups = {"value": self.values(key), "lost": self.summary.lost[key], "killed": self.summary.killed[key]}
        row = {name: {**{c: found[c] for c in CATEGORIES}, "total": sum(found.values())} for name, found in groups.items()}
        # Idle production is not rebuilt.
        return {"id": key, "income_per_minute": self.income(key), **row,
                "idle_production_seconds": dict.fromkeys(report.KINDS, 0)}

    def object(self, key, kind, o):
        missions, mission = self.match.header["missions"], o.get("CurrentMission", 0)
        experience = o.get("Veterancy.Experience", 0)
        found = {"id": key, "kind": kind, "type": o["type"], "house": o["house"], "cell": self.cell(o),
                 "position": [o.get(f"Position.{a}", 0) for a in "XYZ"], "health": o["Strength"],
                 "mission": missions[mission] if 0 <= mission < len(missions) else "none",
                 "rank": "elite" if experience >= 2 else "veteran" if experience >= 1 else "rookie",
                 "ammo": o.get("Ammo", 0), "seen": True, "selected": bool(o.get("IsSelected"))}
        if kind == "building":
            found["repairing"] = bool(o.get("IsRepairing"))
        if o.get("TarCom"):
            found["target"] = o["TarCom"]
        return found

    def state(self):
        with self.lock:
            h, frame = self.match.header, self.match.frame
            houses = list(self.match.tables["house"])
            return {"version": h["mod_version"], "supported": True, "in_game": True, "match": 1, "update": frame,
                    "age_ms": 0, "build_us": 0, "recorded_bytes": 0, "frame": frame, "game_seconds": frame // GAME_FPS,
                    "game_type": h["game_type"], "map": h["map"], "title": h["title"],
                    "players": [self.player(k) for k in houses], "score": [self.score(k) for k in houses],
                    "objects": [self.object(*found) for found in self.objects() if not found[2].get("IsInLimbo")]}

    def types(self):
        found = {}
        for kind in report.KINDS:
            for name, t in self.match.types[kind].items():
                row = {"name": t["name"], "kind": kind, "category": self.summary.category(self.match, kind, name),
                       "cost": t.get("Cost", 0), "max_health": t.get("MaxStrength", 0),
                       "sight": t.get("SightRange", 0), "tech_level": t.get("Level", 0)}
                if kind == "building":
                    size = t.get("Size", 0)
                    footprint = FOOTPRINTS[size] if 0 <= size < len(FOOTPRINTS) else 11
                    row.update(power=t.get("Power", 0), power_drain=t.get("Drain", 0), size=divmod(footprint, 10))
                found[name] = row
        return found

    def map(self):
        """Return the first map with current tiberium."""
        with self.lock:
            found = []
            for (x, y), (_, overlay, data) in self.match.cells.items():
                for kind in self.match.types["tiberium"]:
                    first = kind["first_overlay"]
                    if first <= overlay < first + kind.get("Variety", 0) + kind.get("RampVariety", 0):
                        found.append([x, y, (data + 1) * kind["CreditValue"]])
            return {**self.match.map, "tiberium": found, "tiberium_total": sum(v for _, _, v in found)}


def make_handler(replay):
    class Handler(http.server.BaseHTTPRequestHandler):
        def send_body(self, kind, body):
            self.send_response(200)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def send_stream(self):
            self.send_response(200)
            self.send_header("Content-Type", "text/event-stream")
            self.end_headers()
            try:
                while True:
                    self.wfile.write(f"data: {json.dumps(replay.state())}\n\n".encode())
                    self.wfile.flush()
                    time.sleep(0.5)
            except OSError:
                pass

        def do_GET(self):
            url = urllib.parse.urlparse(self.path)
            since = int(urllib.parse.parse_qs(url.query).get("since", ["0"])[0])
            answers = {"/state": replay.state, "/types": replay.types, "/map": replay.map,
                       "/history": lambda: replay.history, "/events": lambda: replay.events[since:][-5000:]}
            if url.path == "/":
                self.send_body("text/html; charset=utf-8", (ROOT / "src/dashboard.html").read_bytes())
            elif url.path == "/stream":
                self.send_stream()
            elif url.path in answers:
                self.send_body("application/json", json.dumps(answers[url.path]()).encode())
            else:
                self.send_error(404)

        def log_message(self, *args):
            pass

    return Handler


def play_on(replay, speed):
    while replay.advance(replay.match.frame + 1):
        time.sleep(1 / speed)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording")
    parser.add_argument("--frame", type=int, default=9000, help="start at this game frame")
    parser.add_argument("--play", type=float, metavar="SPEED", help="keep playing, 1 is normal speed")
    parser.add_argument("--port", type=int, default=8765)
    options = parser.parse_args()
    replay = Replay(options.recording)
    replay.advance(options.frame)
    if not replay.history:
        sys.exit("The recording holds no snapshots.")
    if options.play:
        threading.Thread(target=play_on, args=(replay, options.play * GAME_FPS / 3), daemon=True).start()
    server = http.server.ThreadingHTTPServer(("127.0.0.1", options.port), make_handler(replay))
    print(f"Frame {replay.match.frame} on http://127.0.0.1:{options.port}/", flush=True)
    server.serve_forever()


if __name__ == "__main__":
    main()
