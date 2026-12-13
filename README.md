# OpenTS telemetry

A drop-in mod that serves live Tiberian Sun game state over HTTP.
It needs the OpenTS v0.2.0 x64 build of `Game.exe`. No game file is changed.

## Use

```
make deps     # install MinGW and LLVM in the arch box
make          # build version.dll and copy it to the game
make run      # start the game through Steam
make tui      # follow the game in a terminal
make serve    # open the web dashboard
make undeploy # remove the mod
```

Wine prefers its own `version.dll`. Set this Steam launch option once:

```
WINEDLLOVERRIDES="version=n,b" %command%
```

Set `OPENTS_TELEMETRY_PORT` to change port 8765.

## API

The server listens on 127.0.0.1 only and is read-only.

| Path | Returns |
| --- | --- |
| `/health` | Mod status |
| `/state` | Match, players and all objects |
| `/players` | Match and players |
| `/objects` | Every building, unit, infantry and aircraft on the map |
| `/events?since=N` | `created`, `removed`, `owner_changed` and `defeated` events after `N` |
| `/history` | Economy and army samples, one per 75 frames |
| `/stream` | Server-sent events, up to five per second. Add `?objects=1` for objects |

```
curl -s localhost:8765/players | jq '.players[] | {name, credits, power}'
curl -sN localhost:8765/stream
```

- `game_seconds` is `frame` divided by 15.
- `position` is in leptons. One `cell` is 256 leptons.
- `credits_harvested` is the value unloaded at refineries since the match or save was loaded.
- `removed` covers destroyed, sold and deployed objects. The API cannot tell them apart.
- Player counts include passengers. `/objects` leaves passengers out.
- `age_ms` grows while the game is paused or in a menu.

In network games the API shows only your own side, unless you are an observer.

## How it works

1. Game.exe imports `version.dll`, so the mod loads at startup. It passes all version calls
   on to the real DLL.
2. The mod redirects one call in `Main_Loop`, the `Sync_Delay` call at the end of each frame.
   The game thread copies the state there, so no data changes mid-read.
3. A second thread serves the copies over HTTP.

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
