# Agent notes

- The mod is a `version.dll` proxy for OpenTS x64. Never patch Game.exe on disk.
- Keep changes local. Nothing goes upstream to OpenTS.
- Never write offsets by hand. Add fields to `FIELDS` in `gen_offsets.py`.
- Read game memory only in `take_snapshot()`, on the game thread.
- The mod must never write game state. That desyncs network games.
- Keep the `house_visible()` filter for network games.
- Engine counters can be wrong: `HarvestedCredits` is never filled, and `CurBuildings` counts
  unfinished buildings. Compare new fields with the game screen.
- Build in the arch distrobox. Test with `make test` before `make deploy`.
- Commit only as burchet.
- Comments have at most 7 words, function names 4, messages 10.
- The repo is private. Use the burchet `gh` profile:
  `env -u GITHUB_TOKEN GH_CONFIG_DIR=~/.config/gh-burchet gh …`. Plain `git push` already uses it.
- Never put real names, personal paths or Claude session links in commits or files.
