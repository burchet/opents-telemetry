#!/usr/bin/env python3
"""Show live OpenTS telemetry in the terminal."""
import argparse
import http.client
import json
import os
import re
import select
import shutil
import sys
import termios
import threading
import time
import tty
import unicodedata
from contextlib import closing

THEMES = {
    "GDI": {"main": (232, 188, 72), "dim": (128, 104, 48), "line": (92, 80, 48), "back": (14, 13, 9)},
    "Nod": {"main": (236, 72, 56), "dim": (140, 56, 48), "line": (96, 36, 32), "back": (14, 8, 8)},
}
TEXT, GREEN, YELLOW, RED = (206, 204, 192), (88, 200, 88), (236, 196, 64), (232, 72, 56)
PLAYER_COLORS = [(232, 188, 72), (236, 72, 56), (72, 168, 240), (96, 204, 112),
                 (184, 136, 240), (240, 144, 64), (88, 208, 204), (236, 132, 176)]
# Nerd Font glyphs.
ICONS = {"credits": "", "power": "", "building": "", "infantry": "", "unit": "",
         "aircraft": "", "radar": "", "clock": "", "read": "", "event": ""}
SIDEBAR = 40
EVENT_WORDS = {"created": "New", "removed": "Gone", "owner_changed": "Taken over", "defeated": "Defeated"}


class Feed:
    """Reads the API in the background."""

    def __init__(self, host, port):
        self.host, self.port = host, port
        self.state, self.events, self.log = {}, [], []
        self.connected, self.size, self.last_event, self.match = False, 0, 0, None
        self.lock = threading.Lock()

    def run(self):
        while True:
            try:
                self.read_stream()
            except (OSError, http.client.HTTPException, ValueError):
                pass
            self.connected = False
            time.sleep(1)

    def get(self, path):
        link = http.client.HTTPConnection(self.host, self.port, timeout=5)
        link.request("GET", path)
        return link, link.getresponse()

    def read_stream(self):
        link, reply = self.get("/stream?objects=1")
        with closing(link):
            for line in reply:
                if line.startswith(b"data: "):
                    self.accept(json.loads(line[6:]), len(line))
        raise OSError("stream ended")

    def accept(self, state, size):
        fresh = state.get("match") != self.match
        since = 0 if fresh else self.last_event
        link, reply = self.get(f"/events?since={since}")
        with closing(link):
            events = json.load(reply)
        with self.lock:
            if fresh:
                self.match, self.events, self.log = state.get("match"), [], []
            self.log_changes(state)
            self.state, self.size, self.connected = state, size, True
            self.events = (self.events + events)[-200:]
            self.last_event = events[-1]["seq"] if events else since

    def log_changes(self, state):
        """Note each object field that changed."""
        before = {o["id"]: o for o in self.state.get("objects", [])}
        for new in state.get("objects", []):
            old = before.get(new["id"])
            if old is None:
                self.log.append((state["frame"], new, "found", "", new["mission"]))
                continue
            for field in ("health", "mission", "target", "cell", "rank", "house"):
                if old.get(field) != new.get(field):
                    self.log.append((state["frame"], new, field, old.get(field), new.get(field)))
        self.log = self.log[-400:]


def color(rgb, back=False):
    return f"\x1b[{48 if back else 38};2;{rgb[0]};{rgb[1]};{rgb[2]}m"


def cell_width(c):
    return 2 if unicodedata.east_asian_width(c) in "WF" else 1


def clean(text):
    return "".join(c for c in str(text) if c.isprintable())


class Canvas:
    def __init__(self, width, height, back):
        self.width, self.height, self.back = width, height, back
        self.cells = [[(" ", TEXT, back)] * width for _ in range(height)]

    def put(self, x, y, text, fg=TEXT, back=None, limit=None):
        end = min(self.width, x + limit if limit is not None else self.width)
        for c in clean(text):
            wide = cell_width(c)
            if x + wide > end or not 0 <= y < self.height:
                break
            if x >= 0:
                self.cells[y][x] = (c, fg, back or self.back)
                if wide == 2:
                    self.cells[y][x + 1] = ("", fg, back or self.back)
            x += wide
        return x

    def box(self, x, y, w, h, title, theme):
        line = theme["line"]
        self.put(x, y, "╔" + "═" * (w - 2) + "╗", line)
        for row in range(y + 1, y + h - 1):
            self.put(x, row, "║", line)
            self.put(x + w - 1, row, "║", line)
        self.put(x, y + h - 1, "╚" + "═" * (w - 2) + "╝", line)
        self.put(x + 2, y, f" {title} ", theme["main"], limit=w - 4)

    def bar(self, x, y, w, part, fg, theme):
        full = round(max(0, min(1, part)) * w)
        self.put(x, y, "█" * full, fg)
        self.put(x + full, y, "░" * (w - full), theme["line"])

    def text(self):
        out = ["\x1b[H"]
        for y, row in enumerate(self.cells):
            last = None
            for c, fg, back in row:
                if (fg, back) != last:
                    out.append(color(fg) + color(back, True))
                    last = (fg, back)
                out.append(c)
            out.append("\x1b[0m" + ("\r\n" if y < self.height - 1 else ""))
        return "".join(out)


class View:
    def __init__(self, feed):
        self.feed, self.focus, self.side, self.paused = feed, None, None, False

    def players(self, state):
        return [p for p in state.get("players", []) if p["side"] not in ("Neutral", "Special")][:8]

    def draw(self, width, height):
        feed = self.feed
        with feed.lock:
            state, events, log = feed.state, list(feed.events), list(feed.log)
        players = self.players(state)
        focus = next((p for p in players if p["id"] == self.focus), None)
        focus = focus or next((p for p in players if p["local"]), players[0] if players else None)
        theme = THEMES[self.side or (focus["side"] if focus and focus["side"] in THEMES else "GDI")]
        canvas = Canvas(width, height, theme["back"])
        if width < 100 or height < 30:
            canvas.put(1, 1, "Make the terminal at least 100 by 30.", theme["main"])
            return canvas.text()

        colors = {p["id"]: PLAYER_COLORS[i] for i, p in enumerate(players)}
        self.draw_header(canvas, state, focus, theme)
        if not focus:
            self.draw_waiting(canvas, state, theme)
            return canvas.text()
        left = width - SIDEBAR
        table = len(players) + 4
        log_height = (height - 2 - table) * 3 // 5
        self.draw_players(canvas, 0, 1, left, table, players, focus, colors, theme)
        self.draw_log(canvas, 0, 1 + table, left, log_height, log, colors, theme)
        top = 1 + table + log_height
        self.draw_events(canvas, 0, top, left, height - 1 - top, events, players, colors, theme)
        self.draw_sidebar(canvas, left, 1, SIDEBAR, height - 2, state, focus, colors, theme)
        canvas.put(1, height - 1, "q quit   tab next player   t theme   space pause", theme["dim"])
        return canvas.text()

    def draw_header(self, canvas, state, focus, theme):
        ink = theme["back"]
        canvas.put(0, 0, " " * canvas.width, ink, theme["main"])
        seconds = state.get("game_seconds", 0)
        title = clean(state.get("title") or state.get("map") or "")
        live = self.feed.connected and state.get("in_game") and state.get("age_ms", 9999) < 1500
        status = "PAUSED VIEW" if self.paused else "LIVE" if live else "IDLE" if self.feed.connected else "OFFLINE"
        text = f" TIBERIAN SUN   {title}   {ICONS['clock']} {seconds // 60}:{seconds % 60:02}   {status}"
        canvas.put(0, 0, text, ink, theme["main"])
        if focus:
            credits = f"{ICONS['credits']} {focus['credits']:,} "
            canvas.put(canvas.width - len(credits), 0, credits, ink, theme["main"])

    def draw_waiting(self, canvas, state, theme):
        y = canvas.height // 2
        if not self.feed.connected:
            text = f"No game found on port {self.feed.port}."
        elif not state.get("supported"):
            text = "This Game.exe build is not supported."
        else:
            text = "Connected. Start a match."
        canvas.put((canvas.width - len(text)) // 2, y, text, theme["main"])

    def draw_players(self, canvas, x, y, w, h, players, focus, colors, theme):
        canvas.box(x, y, w, h, "PLAYERS", theme)
        columns = [("CREDITS", 9), ("MINED", 8), ("POWER", 10), ("BLD", 5), ("INF", 5), ("VEH", 5), ("AIR", 5), ("KILL", 6), ("LOST", 6)]
        name_width = max(8, w - 4 - sum(size for _, size in columns))
        at = x + 2 + name_width
        for name, size in columns:
            canvas.put(at, y + 1, name.rjust(size), theme["dim"], limit=x + w - 1 - at)
            at += size
        for row, p in enumerate(players, y + 2):
            values = [f"{p['credits']:,}", f"{p['credits_harvested']:,}", f"{p['power']}/{p['power_drain']}", p["buildings"],
                      p["infantry"], p["units"], p["aircraft"], p["units_killed"] + p["buildings_killed"], p["units_lost"] + p["buildings_lost"]]
            mark = "▶" if p is focus else " "
            canvas.put(x + 1, row, mark + "■", colors[p["id"]])
            label = f"{p['name']} {p['id'] + 1} {p['side']}" + (" OUT" if p["defeated"] else "")
            canvas.put(x + 4, row, label, theme["main"] if p is focus else TEXT, limit=name_width - 3)
            at = x + 2 + name_width
            for (name, size), value in zip(columns, values):
                low = name == "POWER" and p["power"] < p["power_drain"]
                canvas.put(at, row, str(value).rjust(size), RED if low else TEXT, limit=x + w - 1 - at)
                at += size

    def draw_log(self, canvas, x, y, w, h, log, colors, theme):
        canvas.box(x, y, w, h, f"{ICONS['read']} DATA READ", theme)
        canvas.put(x + 2, y + 1, f"{'FRAME':<8}{'ID':<9}{'OBJECT':<23}{'FIELD':<9}CHANGE", theme["dim"], limit=w - 4)
        for row, (frame, o, field, old, new) in enumerate(log[-(h - 3):], y + 2):
            canvas.put(x + 2, row, f"{frame:<8}{o['id']:<9}", theme["dim"])
            canvas.put(x + 19, row, "■", colors.get(o["house"], theme["dim"]))
            canvas.put(x + 21, row, o["name"], TEXT, limit=20)
            tone = RED if field == "health" and (new or 0) < (old or 0) else GREEN if field == "found" else theme["main"]
            canvas.put(x + 42, row, field, tone, limit=8)
            show = lambda v: ",".join(map(str, v)) if isinstance(v, list) else "none" if v is None else str(v)
            change = show(new) if field == "found" else f"{show(old)} → {show(new)}"
            canvas.put(x + 51, row, change, TEXT, limit=w - 53)

    def draw_events(self, canvas, x, y, w, h, events, players, colors, theme):
        canvas.box(x, y, w, h, f"{ICONS['event']} EVENTS", theme)
        names = {p["id"]: f"{p['name']} {p['id'] + 1}" for p in players}
        for row, e in enumerate(events[-(h - 2):], y + 1):
            seconds = e["frame"] // 15
            canvas.put(x + 2, row, f"{seconds // 60}:{seconds % 60:02}", theme["dim"])
            canvas.put(x + 9, row, "■", colors.get(e["house"], theme["dim"]))
            canvas.put(x + 11, row, names.get(e["house"], "Neutral"), TEXT, limit=18)
            tone = RED if e["event"] in ("removed", "defeated") else GREEN
            canvas.put(x + 30, row, EVENT_WORDS.get(e["event"], e["event"]), tone, limit=13)
            canvas.put(x + 44, row, e.get("name", ""), TEXT, limit=w - 46)

    def draw_sidebar(self, canvas, x, y, w, h, state, focus, colors, theme):
        radar = max(8, min(16, h - 18))
        canvas.box(x, y, w, radar, f"{ICONS['radar']} RADAR", theme)
        self.draw_radar(canvas, x + 1, y + 1, w - 2, radar - 2, state.get("objects", []), colors)
        y, h = y + radar, h - radar

        canvas.box(x, y, w, 4, f"{ICONS['power']} POWER", theme)
        made, used = focus["power"], focus["power_drain"]
        tone = GREEN if made > used * 1.2 else YELLOW if made >= used else RED
        canvas.bar(x + 2, y + 1, w - 4, used / made if made else float(used > 0), tone, theme)
        canvas.put(x + 2, y + 2, f"{used} of {made} used", TEXT)
        y, h = y + 4, h - 4

        build = h - 6
        canvas.box(x, y, w, build, "PRODUCTION", theme)
        row = y + 1
        for item in focus["production"]:
            if row + 1 >= y + build - 1:
                break
            extra = " held" if item["paused"] else f" +{item['queued']}" if item["queued"] else ""
            canvas.put(x + 2, row, f"{ICONS[item['kind']]} {item['name']}{extra}", TEXT, limit=w - 9)
            canvas.put(x + w - 6, row, f"{item['progress']:4.0%}", theme["main"])
            canvas.bar(x + 2, row + 1, w - 4, item["progress"], theme["main"], theme)
            row += 2
        for power in focus["superweapons"]:
            if row >= y + build - 1:
                break
            left = "ready" if power["ready"] else f"{power['frames_left'] // 15}s"
            canvas.put(x + 2, row, power["name"], TEXT, limit=w - 12)
            canvas.put(x + w - 2 - len(left), row, left, GREEN if power["ready"] else theme["dim"])
            row += 1
        if row == y + 1:
            canvas.put(x + 2, row, "Nothing in production.", theme["dim"])
        y += build

        canvas.box(x, y, w, 6, "LINK", theme)
        facts = [("frame", f"{state['frame']:,}"), ("update", f"{state['update']:,}"),
                 ("objects", f"{len(state.get('objects', []))} in {self.feed.size / 1024:.0f} KiB"),
                 ("read time", f"{state['build_us']} µs")]
        for row, (name, value) in enumerate(facts, y + 1):
            canvas.put(x + 2, row, name, theme["dim"])
            canvas.put(x + w - 2 - len(value), row, value, TEXT)

    def draw_radar(self, canvas, x, y, w, h, objects, colors):
        """Plot objects with two dots per cell."""
        points = [(o["cell"][0] - o["cell"][1], (o["cell"][0] + o["cell"][1]) / 2, o["house"]) for o in objects]
        if not points:
            return
        x0, x1 = min(p[0] for p in points), max(p[0] for p in points)
        y0, y1 = min(p[1] for p in points), max(p[1] for p in points)
        scale = min((w - 1) / max(1, x1 - x0), (h * 2 - 1) / max(1, y1 - y0))
        shift_x, shift_y = (w - 1 - (x1 - x0) * scale) / 2, (h * 2 - 1 - (y1 - y0) * scale) / 2
        dots = {}
        for px, py, house in sorted(points, key=lambda p: p[2] in colors):
            dots[int((px - x0) * scale + shift_x), int((py - y0) * scale + shift_y)] = colors.get(house, (84, 84, 80))
        back = (6, 20, 10)
        for row in range(h):
            for column in range(w):
                upper, lower = dots.get((column, row * 2), back), dots.get((column, row * 2 + 1), back)
                canvas.put(x + column, y + row, "▀", upper, lower)

    def press(self, key):
        players = self.players(self.feed.state)
        if key == "\t" and players:
            ids = [p["id"] for p in players]
            current = self.focus if self.focus in ids else next((p["id"] for p in players if p["local"]), ids[0])
            self.focus = ids[(ids.index(current) + 1) % len(ids)]
        elif key == "t":
            self.side = {None: "GDI", "GDI": "Nod", "Nod": None}[self.side]
        elif key == " ":
            self.paused = not self.paused


def run_screen(view):
    saved = termios.tcgetattr(sys.stdin)
    sys.stdout.write("\x1b[?1049h\x1b[?25l")
    frozen = False
    try:
        tty.setcbreak(sys.stdin)
        while True:
            if not frozen:
                size = shutil.get_terminal_size()
                sys.stdout.write("\x1b[?2026h" + view.draw(size.columns, size.lines) + "\x1b[?2026l")
                sys.stdout.flush()
                frozen = view.paused
            if select.select([sys.stdin], [], [], 0.2)[0]:
                for key in os.read(sys.stdin.fileno(), 32).decode(errors="ignore"):
                    if key in "qQ\x03":
                        return
                    view.press(key)
                    frozen = False
    except KeyboardInterrupt:
        pass
    finally:
        termios.tcsetattr(sys.stdin, termios.TCSADRAIN, saved)
        sys.stdout.write("\x1b[?25h\x1b[?1049l")
        sys.stdout.flush()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=int(os.environ.get("OPENTS_TELEMETRY_PORT", 8765)))
    parser.add_argument("--once", metavar="WxH", help="print one frame and exit")
    options = parser.parse_args()
    feed = Feed(options.host, options.port)
    threading.Thread(target=feed.run, daemon=True).start()
    view = View(feed)
    if options.once:
        time.sleep(4)
        width, height = map(int, re.split("x", options.once))
        print(view.draw(width, height))
    else:
        run_screen(view)


if __name__ == "__main__":
    main()
