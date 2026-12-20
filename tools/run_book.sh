#!/bin/sh
# Run inside the book container, with the headless project mounted at /work.
# Source data stays intact, including after an interrupted generation.
set -eu
cd /work
depth=${BOOK_DEPTH:-8}
out="analysis-d$depth"
mkdir -p "$out"
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DCHECKERS_MARCH_NATIVE=ON
cmake --build build --parallel 6 --target checkers_bookgen checkers_tests checkers_ai_tests
ctest --test-dir build --output-on-failure -R '^(checkers_tests|checkers_ai_tests)$'
python3 -u tools/expand_book.py build/checkers_bookgen --jobs 16 --depth "$depth" --width 2 --out "$out" "$@"

# Validate exactly the generated data without replacing the seed or the app.
mkdir -p "$out/verify"
cp src/opening.c "$out/opening_data.inc" "$out/verify/"
cc -std=gnu11 -O3 -march=native -Isrc -pthread tests/ai.c "$out/verify/opening.c" \
  src/ai.c src/checkers.c src/search.c src/endgame.c -o "$out/verify/check-book"
"$out/verify/check-book" --expanded
"$out/verify/check-book"
sha256sum "$out/opening_data.inc"
echo "BOOK COMPLETE: $out/opening_data.inc (validated)"
