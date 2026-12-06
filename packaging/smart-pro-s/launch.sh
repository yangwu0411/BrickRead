#!/bin/sh
APP="$(CDPATH= cd -- "$(dirname -- "$0")" && pwd)" || exit 1
BASE="$APP"
cd "$BASE" || exit 1
export BRICKREAD_CONFIG=reader.cfg
export SCREEN_WIDTH=1280 SCREEN_HEIGHT=720
export LD_LIBRARY_PATH="$BASE/lib:/usr/trimui/lib:/usr/lib${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"
SDL_GAMECONTROLLERCONFIG_FILE="$BASE/gamecontrollerdb.txt" "$BASE/gptokeyb" -k reader -c "$APP/reader.gptk" &
mapper_pid=$!
trap 'kill "$mapper_pid" 2>/dev/null' EXIT INT TERM
sleep 1
"$APP/reader" 2>"$APP/log.txt"
