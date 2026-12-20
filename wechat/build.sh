#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
dir="${1:-build-wechat}/game"
mkdir -p "$dir/workers" "$dir/sounds"

# A WASI reactor supplies libc without a main loop. The search context alone
# uses about 200 KiB of stack. Keep the desktop TT and full endgame table.
zig cc -target wasm32-wasi -mcpu=mvp -mexec-model=reactor \
  -std=gnu11 -O3 -flto -s -Isrc \
  -DCHECKERS_COOPERATIVE -Dclock_gettime=worker_clock_gettime -Wl,-z,stack-size=1048576 \
  src/checkers.c src/endgame.c src/search.c src/ai.c src/opening.c src/match.c wechat/engine.c \
  -o "$dir/checkers.wasm"

# Preserve the AppID in an existing local project.
if [ ! -f "$dir/project.config.json" ]; then
  cp wechat/game/project.config.json "$dir/"
fi
cp wechat/game/game.js wechat/game/game.json wechat/board.js wechat/board-art.js wechat/motion.js wechat/sound.js "$dir/"
cp wechat/sounds/*.mp3 "$dir/sounds/"
cp wechat/worker.js "$dir/workers/engine.js"
cp wechat/branding/icon-144.png "$dir/icon.png"
cp wechat/branding/home.png "$dir/"
echo "Built $dir"
