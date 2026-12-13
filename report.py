#!/usr/bin/env python3
"""Rebuild a match from its raw recording and report on it."""
import argparse
import collections
import csv
import gzip
import json
import sys

KINDS = ("building", "infantry", "unit", "aircraft")
TABLES = ("house", *KINDS, "factory", "super")
SOLD_MISSION = "deconstruction"


class Match:
    """Match state, rebuilt line by line."""

    def __init__(self):
        self.header, self.types, self.map = {}, {}, {}
        self.tables = {name: {} for name in TABLES}
        self.cells, self.frame, self.ms = {}, 0, 0

    def apply(self, line):
        kind = line["t"]
        if kind == "header":
            self.header = line
        elif kind == "types":
            self.types = line
        elif kind == "map":
            self.map = line
        elif kind == "cells":
            self.cells.update({(x, y): (land, overlay, data) for x, y, land, overlay, data in line["rows"]})
        elif kind == "snap":
            self.frame, self.ms = line["frame"], line["ms"]
            for name, table in self.tables.items():
                for key in line["gone"].get(name, []):
                    table.pop(key, None)
                for key, changes in line[name].items():
                    table.setdefault(int(key), {}).update(changes)


def read_lines(path):
    """Yield lines, ignoring a cut-off last one."""
    opener = gzip.open if path.endswith(".gz") else open
    with opener(path, "rt", encoding="utf-8") as file:
        try:
            for text in file:
                try:
                    yield json.loads(text)
                except json.JSONDecodeError:
                    if text.endswith("\n"):
                        raise
                    print("The last line is incomplete.", file=sys.stderr)
        except EOFError:
            print("The recording is cut off.", file=sys.stderr)


def replay(path):
    """Yield the match and each line applied."""
    match = Match()
    for line in read_lines(path):
        match.apply(line)
        yield match, line


class Summary:
    """Derived numbers. Change these freely."""

    def __init__(self):
        self.lost, self.killed = collections.defaultdict(collections.Counter), collections.defaultdict(collections.Counter)
        self.mined, self.cargo, self.rows, self.pending = collections.Counter(), {}, [], {}

    def step(self, match, line):
        if line["t"] == "kill":
            self.pending[line["victim"]] = line
        elif line["t"] == "snap":
            self.settle_kills(match)
            self.count_mined(match)
            self.add_rows(match)

    def category(self, match, kind, name):
        t = match.types[kind][name]
        if kind == "building":
            if t.get("IsBaseDefense") or t.get("IsWall"):
                return "defense"
            economy = t.get("IsRefinery") or t.get("IsConstructionYard") or t.get("Power", 0) > 0 or t.get("Capacity", 0) > 0
            return "economy" if economy else "technology"
        base = match.types["building"].get(t.get("deploys_into"), {})
        economy = kind == "unit" and (t.get("IsToHarvest") or t.get("IsToVeinHarvest") or base.get("IsConstructionYard"))
        return "economy" if economy else "army"

    def settle_kills(self, match):
        for victim, kill in list(self.pending.items()):
            left = match.tables[kill["kind"]].get(victim)
            if left and left.get("Strength", 0) > 0:
                # Captured objects stay alive with new owners.
                if left["house"] != kill["house"]:
                    del self.pending[victim]
                continue
            del self.pending[victim]
            sold = kill["kind"] == "building" and "source" not in kill and match.header["missions"][kill["mission"]] == SOLD_MISSION
            if sold:
                continue
            cost = match.types[kill["kind"]][kill["type"]].get("Cost", 0)
            group = self.category(match, kill["kind"], kill["type"])
            self.lost[kill["house"]][group] += cost
            by = kill.get("source_house")
            if by is not None and by != kill["house"] and not match.tables["house"].get(by, {}).get("Allies.Bits", 0) >> kill["house"] & 1:
                self.killed[by][group] += cost

    def count_mined(self, match):
        values = [t["CreditValue"] for t in match.types["tiberium"]]
        for key, unit in match.tables["unit"].items():
            t = match.types["unit"][unit["type"]]
            if not t.get("IsToHarvest") or t.get("IsToVeinHarvest"):
                continue
            now = [unit.get(f"Storage.Values.{i}", 0) for i in range(4)]
            before = self.cargo.get(key, now)
            self.mined[unit["house"]] += sum(max(0, b - n) * v for b, n, v in zip(before, now, values))
            self.cargo[key] = now

    def add_rows(self, match):
        if self.rows and match.frame - self.rows[-1]["frame"] < 75:
            return
        for key, house in match.tables["house"].items():
            army = sum(match.types[kind][o["type"]].get("Cost", 0) for kind in KINDS[1:] for o in match.tables[kind].values()
                       if o["house"] == key and not o.get("IsInLimbo") and self.category(match, kind, o["type"]) == "army")
            self.rows.append({"frame": match.frame, "player": key, "name": house["name"], "side": house["side"],
                              "credits": house_credits(match, house), "spent": house.get("CreditsSpent", 0), "mined": self.mined[key],
                              "power": house.get("Power", 0), "power_drain": house.get("Drain", 0), "army_value": army,
                              "lost": sum(self.lost[key].values()), "killed": sum(self.killed[key].values())})


def house_credits(match, house):
    stored = sum(house.get(f"Tiberium.Values.{i}", 0) * t["CreditValue"] for i, t in enumerate(match.types["tiberium"]))
    return house.get("Credits", 0) + stored


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("recording")
    parser.add_argument("--csv", metavar="FILE", help="write a timeline table")
    options = parser.parse_args()
    summary, match, lines = Summary(), None, collections.Counter()
    for match, line in replay(options.recording):
        lines[line["t"]] += 1
        summary.step(match, line)
    if not summary.rows:
        sys.exit("The recording holds no snapshots.")

    h = match.header
    print(f"{h['title'] or h['map']}, {h['game_type']}, frames {h['frame']} to {match.frame}")
    print("Lines:", ", ".join(f"{count} {name}" for name, count in lines.items()), "\n")
    columns = ("credits", "spent", "mined", "army_value", "lost", "killed")
    print(f"{'PLAYER':<24}" + "".join(f"{c.upper():>12}" for c in columns))
    for row in [r for r in summary.rows if r["frame"] == summary.rows[-1]["frame"]]:
        if row["side"] not in ("Neutral", "Special"):
            print(f"{row['name'] + ' ' + str(row['player'] + 1) + ' ' + row['side']:<24}" + "".join(f"{row[c]:>12,}" for c in columns))
    if options.csv:
        with open(options.csv, "w", newline="") as file:
            writer = csv.DictWriter(file, summary.rows[0])
            writer.writeheader()
            writer.writerows(summary.rows)


if __name__ == "__main__":
    main()
