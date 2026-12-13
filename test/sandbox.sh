#!/usr/bin/env bash
# Plays an AI skirmish in a sandbox.
set -euo pipefail
GAME="$1"
BOX="${SANDBOX:-$PWD/build/sandbox}"
PROTON="${PROTON:-$HOME/.local/share/Steam/steamapps/common/Proton - Experimental}"
SCREEN="${SCREEN:-:97}"
export OPENTS_TELEMETRY_PORT="${PORT:-8799}"

mkdir -p "$BOX/game" "$BOX/prefix"
for file in "$GAME"/*; do
    name="$(basename "$file")"
    case "$name" in
        Debug|Telemetry|"Saved Games"|SUN.INI|KEYBOARD.INI|*.SAV|version.dll|ddraw.dll|wsock32.dll) ;;
        *) ln -sfn "$file" "$BOX/game/$name" ;;
    esac
done
# Wine finds DLLs beside the executable.
rm -f "$BOX/game/Game.exe"
cp "$GAME/Game.exe" "${MOD:-build/version.dll}" "$BOX/game/"
cp test/SPAWN.INI "$BOX/game/SPAWN.INI"
printf '[Intro]\nPlayIntro=no\n[Options]\nSimulateWhileUnfocused=yes\n[Video]\nScreenWidth=1024\nScreenHeight=768\nFullscreen=no\n' > "$BOX/game/SUN.INI"

Xvfb "$SCREEN" -screen 0 1024x768x24 >/dev/null 2>&1 &
XVFB=$!
echo $$ > "$BOX/pid"
export WINEPREFIX="$BOX/prefix" DISPLAY="$SCREEN" WINEDEBUG="${WINEDEBUG:--all}"
export WINEDLLOVERRIDES="${OVERRIDE-version=n,b};mscoree,mshtml="
unset WAYLAND_DISPLAY
trap '"$PROTON/files/bin/wineserver" -k || true; kill $XVFB || true' EXIT
"$PROTON/files/bin/wine" wineboot -u
# Drive Z reports no free space.
ln -sfn "$BOX/game" "$BOX/prefix/dosdevices/x:"
cd "$BOX/game"
timeout "${SECONDS_TO_RUN:-120}" "$PROTON/files/bin/wine" 'X:\Game.exe' -SPAWN -MULTIINSTANCE || true
