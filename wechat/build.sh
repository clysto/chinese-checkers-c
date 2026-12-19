#!/bin/sh
set -eu
cd "$(dirname "$0")/.."
out=${1:-build-wechat}
mkdir -p "$out"

# A WASI reactor supplies libc without a main loop. The search context alone
# uses about 200 KiB of stack. Keep the desktop TT and full endgame table.
zig cc -target wasm32-wasi -mcpu=mvp -mexec-model=reactor \
  -std=gnu11 -O3 -flto -s -Isrc \
  -Dclock_gettime=worker_clock_gettime -Wl,-z,stack-size=1048576 \
  src/checkers.c src/endgame.c src/search.c wechat/engine.c \
  -o "$out/checkers.wasm"

for target in game miniprogram; do
  dir="$out/$target"
  mkdir -p "$dir/workers"
  # DevTools may have saved a real AppID in the generated project.
  for file in "wechat/$target/"*; do
    if [ "${file##*/}" = project.config.json ] && [ -f "$dir/project.config.json" ]; then
      continue
    fi
    cp -R "$file" "$dir/"
  done
  cp wechat/board.js "$out/checkers.wasm" "$dir/"
  cp wechat/worker.js "$dir/workers/engine.js"
  if [ "$target" = game ]; then
    cp wechat/branding/icon-144.png "$dir/icon.png"
  fi
  echo "Built $dir"
done
