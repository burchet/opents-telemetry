# Agent notes

- The mod is a `version.dll` proxy for OpenTS x64. Never patch Game.exe on disk.
- Keep changes local. Nothing goes upstream to OpenTS.
- Never write offsets by hand. Add fields to `FIELDS` in `gen_offsets.py`.
- Read game memory only on the game thread: in `take_snapshot()`, `note_kill()`,
  `note_orders()`, `note_result()` and `record_input()`.
- Everything stays in `version.dll`: no helper programs, no Windows hooks.
- Never record keys in network games, they carry chat.
- The mod must never write game state. That desyncs network games.
- Keep the `house_visible()` filter for network games.
- Engine counters can be wrong: `HarvestedCredits` is never filled, and `CurBuildings` counts
  unfinished buildings. Compare new fields with the game screen.
- `Record_The_Kill` also runs for sold and captured objects, with no killer. Keep them apart.
- The per-type kill trackers (`DestroyedUnits`) run only in internet games. Do not use them.
- Raise `VERSION` in `telemetry.h` when the JSON format breaks.
- Recordings hold raw values only. Put derived numbers in `report.py`, never in `recorder.h`.
- Raise `format` in `recorder.h` when recorded lines change meaning. `report.py` must still read
  old files.
- `src/dashboard.html` is one file without outside requests. EA owns the game's art, sounds, fonts and logos:
  draw everything new.
- Style the page like a score screen: black, green lines, Arial.
- Pass every new enemy value through `secret()` in the page, or fair play leaks it.
- The server is open to the home network. Keep the private address and `Host` checks in `http.cpp`.
- `local.mk` holds the own PC for `make remote`. Never commit it.
- Keep IP addresses out of recordings (`PRIVATE` in `gen_offsets.py`).
- Build in the arch distrobox. Test with `make test` before `make deploy`.
- Commit only as burchet.
- Comments have at most 7 words, function names 4, messages 10.
- The repo is private. Use the burchet `gh` profile:
  `env -u GITHUB_TOKEN GH_CONFIG_DIR=$HOME/.config/gh-burchet gh …`. Plain `git push` already uses it.
- Never put real names, personal paths or Claude session links in commits or files.
