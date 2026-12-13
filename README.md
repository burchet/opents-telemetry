# OpenTS telemetry

A drop-in mod that serves live Tiberian Sun game state over HTTP.
It needs the OpenTS v0.2.0 x64 build of `Game.exe`. No game file is changed.

## Use

```
make deps     # install MinGW and LLVM in the arch box
make          # build version.dll and copy it to the game
make run      # start the game through Steam
make tui      # follow the game in a terminal
make serve    # open the web interface
make replay   # serve a recording without the game
make report   # sum up the newest recorded match
make undeploy # remove the mod
make remote   # build for a Windows PC and copy it there
```

On Windows the mod needs no further setup. Wine prefers its own `version.dll`. Set this Steam launch option once:

```
WINEDLLOVERRIDES="version=n,b" %command%
```

Set `OPENTS_TELEMETRY_PORT` to change port 8765.

`make remote` connects over SSH. Put the target in `local.mk`, which git ignores:

```
PC      := user@192.168.1.20
PC_GAME := C:/Program Files (x86)/Steam/steamapps/common/Command & Conquer Tiberian Sun
```

It reads `Game.exe` and `Game.pdb` from that PC, because its build may differ from yours.

## Web interface

Open `http://localhost:8765/` while the game runs, or use `make serve`. Other devices in your home
network open `http://<address of the game PC>:8765/`.

- **Tactical** draws the map with every unit, building, target and tiberium field. Drag to move,
  scroll to zoom, click an object for details. A click on the radar moves the view.
- **Intel** has charts and the full score. **Forces** lists all objects. **Database** lists all types.
  **Debrief** shows casualties, kill value ratio, credits and time like a score screen.
- The sidebar follows one player: credits, power, production, owned objects and superweapons.
  A click on an icon steps through those objects on the map.
- **Voice** reads messages aloud with a voice of your system. It is off at first.

- **Fair play** hides what your side cannot know: enemy credits, production, score and charts, plus
  every enemy object under the shroud, cloaked or underground. Enemy orders and targets stay
  hidden too. The browser remembers the switch. `?fair` in the address turns it on.

Keys: `1` to `8` pick a player, `F` whole map, `H` base, `A` follow fights, `S` sight ranges,
`P` fair play, arrows move, `Esc` clears the selection. `?player=2#intel` opens a player and view
directly.

The page only shows the game, it cannot give orders. Fair play filters the page, not the API: other
programs still read everything in a local game.

The page uses no game artwork, sounds, fonts or logos. Icons and map graphics are drawn for this
project.

## Nightly build

GitHub builds the mod every night against the newest OpenTS release. The `nightly` pre-release holds
`version.dll` and the zip. If your `Game.exe` differs from that release, the mod stays off: build it
yourself then.

## Without the game

`test/replay.py` serves the web interface from a recording, so you can work on the page without the
game. Edits to `src/dashboard.html` show after a reload.

```
python3 test/replay.py FILE --frame 96000   # stop at this moment
python3 test/replay.py FILE --play 4        # play on at four times speed
```

It differs from the mod: it shows every object as seen, so fair play hides no enemy units. Idle
production stays 0, superweapon names come from their ids, and your name reads `burchet`.

## Screenshots

Taken from a replayed skirmish.

![Tactical](docs/screenshots/tactical.png)
![Intel](docs/screenshots/intel.png)
![Forces](docs/screenshots/forces.png)
![Database](docs/screenshots/database.png)
![Debrief](docs/screenshots/debrief.png)

## API

The server is read-only. It answers this computer and private network addresses, never the
internet. There is no password: anyone in your network can watch, also an opponent in a LAN game.
Set `OPENTS_TELEMETRY_LAN=0` to allow only this computer.

| Path | Returns |
| --- | --- |
| `/health` | Mod status |
| `/state` | Match, players, score and all objects |
| `/players` | Match and players |
| `/objects` | Every building, unit, infantry and aircraft on the map |
| `/score` | Income, value owned, lost and killed, idle production |
| `/types` | Name, category, cost, health, building size and more per type. Fixed during a match |
| `/map` | Terrain, height levels, tiberium and start locations. Updated every 225 frames |
| `/events?since=N` | Events after `N`, see below |
| `/history` | Economy and army samples, one per 75 frames |
| `/stream` | Server-sent events, up to five per second |

```
curl -s localhost:8765/players | jq '.players[] | {name, credits, power}'
curl -sN localhost:8765/stream
```

`/state`, `/players`, `/score` and `/stream` take `include` with any of `players`, `objects` and
`score`, for example `/stream?include=players,score`. `/stream` sends players by default.

Events are `created`, `destroyed`, `sold`, `owner_changed`, `defeated` and `removed`. `destroyed`
carries `by`, the killer's player id, when there is one. `removed` covers the rest, such as a
deployed MCV.

- `seen` on objects and events tells whether the local player can see them. It follows the shroud,
  cloaks and tunnels, but leaves out your own sensor arrays.
- Objects carry only their `type`. Look up name, cost and health in `/types`.
- Score values are credits, split into `army`, `economy`, `technology` and `defense`.
  They use the list price of each type. Kills of allies do not count.
- `income_per_minute` is the tiberium value unloaded in the last 60 game seconds.
- `idle_production_seconds` counts time with a production building but nothing in progress.
  A held item and a finished building that waits for placement count as idle.
- Score totals start at zero when a match or save is loaded.
- `/map` rows start at `origin`. `land` uses the letters in `legend`, `level` is base 36,
  `explored` is 1 where the local player lifted the shroud, and a
  space is outside the map. In network games unexplored cells are blank.
- `game_seconds` is `frame` divided by 15.
- `position` is in leptons. One `cell` is 256 leptons.
- `credits_harvested` is the value unloaded at refineries since the match or save was loaded.
- Player counts include passengers. `/objects` leaves passengers out.
- `age_ms` grows while the game is paused or in a menu.

In network games the API shows only your own side, unless you are an observer.

## Recordings

The mod writes each match to `Telemetry/<UTC time>_<map>.jsonl.gz` next to `Game.exe`. The file holds
raw engine values and no computed scores, so you can change the analysis and run it again on old
matches. Set `OPENTS_TELEMETRY_RECORD=0` to turn recording off.

Each new match first deletes the oldest recordings until the folder holds at most 500 MB. The newest
old one always stays. Copy recordings elsewhere to keep them. Compression uses
[zlib](https://zlib.net/), built into `version.dll`.

`report.py FILE` rebuilds the match and prints a summary. `--csv OUT` writes a timeline. It also
reads uncompressed `.jsonl` files. For your own analysis, import `replay` from `report.py`:

```python
from report import replay

for match, line in replay("match.jsonl.gz"):
    units = match.tables["unit"]  # every field of every unit at match.frame
```

Each line is a JSON object with a type in `t`:

| `t` | Holds |
| --- | --- |
| `header` | Format, mod version, game build, start time, map, mission names, units |
| `types` | Every plain field of each building, infantry, unit, aircraft and tiberium type |
| `map` | Same as `/map` at match start |
| `snap` | Changed fields of each house, object, factory and superweapon, by id |
| `cells` | Changed cells as x, y, land, overlay, overlay data. Every 225 frames |
| `kill` | Each raw `Record_The_Kill` call, including sales and captures |
| `order` | Each command of the local player: event, object ids or cells, unit type |
| `input` | Keys and mouse buttons from the game's input buffer. Local games only |
| `camera` | View center in map pixels and view rectangle. On change |
| `end` | `won`, `lost`, `restarted` or `quit`. Missing when the game just closed |

- Field names are the engine's own names from `Game.pdb`. A field is 0 until a line sets it.
  `snap` lines come up to five per second. `gone` lists ids that left the game.
- `TarCom` and `NavCom` hold the id of the target, or 0.
- Numbers, flags, enums and arrays of up to 32 entries are recorded. Not recorded: other pointers,
  strings, longer arrays, bullets, particles, AI teams and triggers.
- `order` lines repeat for each object of a group order. `PLACE` without a `cell` is mostly the
  sidebar releasing a finished unit by itself.
- `key` is a Windows virtual key code. `pixel` is in game screen pixels.
- View center: `x = (X - Y) * 24 / 256`, `y = (X + Y) * 12 / 256` minus the height lift, with
  `X` and `Y` in leptons.
- In campaigns your house carries the `Handle` from `SUN.INI`, or `Player`.
- `input` also holds keys typed into game dialogs, such as save names.
- Files hold player names but no IP addresses. Look at that before you share one.
- In network games a file holds only what the API may show.
- Loading a save starts a new file.

## How it works

1. Game.exe imports `version.dll`, so the mod loads at startup. It passes all version calls
   on to the real DLL.
2. The mod redirects one call in `Main_Loop`, the `Sync_Delay` call at the end of each frame.
   The game thread copies the state there, so no data changes mid-read.
3. The mod also wraps the engine's `Record_The_Kill` method, which names victim and killer.
   It redirects `Queue_AI` to read your orders and the match result.
4. A second thread serves the copies over HTTP.

`gen_offsets.py` reads every address and field offset from `Game.pdb`. The mod compares the
PDB id in the running Game.exe and stays passive when it differs. After an OpenTS update, put
the new `Game.exe` and `Game.pdb` in place and run `make clean && make`.

## Test

`make test` plays a computer skirmish on a virtual display in `build/sandbox`. The API uses
port 8799 there. Try `python3 tui.py --port 8799`.

## Package

`make package` downloads the newest OpenTS release, builds against it and writes
`build/telemetry-<release>.zip`. GitHub runs the same step on each push and every Monday.
The DLL works only with the OpenTS release named in the zip.

To install a zip, copy `version.dll` next to `Game.exe`.

## License

GPL-3.0-or-later, like OpenTS.
