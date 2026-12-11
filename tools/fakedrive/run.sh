#!/bin/bash
# Build and run the fake-drive test of DvdPair.cpp (fakedrive.cpp) in WSL or any Linux with g++.
#   HIT_IMAGES  folder with JungleFlasher's orig78-4b00.bin, orig79-4b00.bin, orig59.bin, orig47.bin and
#               the LT+ builds LTPlus-78-4b00-3.0.bin, LTPlus-79-4b00-3.0.bin, LTPlus-47-2.0.bin,
#               LTPlus-59-2.0.bin (plaintext), e.g. ixtreme-hitachi/build
#   CD79        JungleFlasher's 79 Unlock Image.bin
#   OUT         build folder (default: a temp folder)
# Pass -v to print every command each scenario sends.
set -e
HERE="$(cd "$(dirname "$0")" && pwd)"
SRC="$HERE/../.."
: "${HIT_IMAGES:?set HIT_IMAGES}"
: "${CD79:?set CD79}"
OUT="${OUT:-$(mktemp -d)}"
mkdir -p "$OUT"

# The 360 is 32-bit: long -> int (long long kept), and drop the size checks of the 360 layouts.
for f in DvdPair.cpp DvdPair.h HitachiBlobs.h; do
    sed -e 's/long long/LONGLONG_KEEP/g' -e 's/\blong\b/int/g' -e 's/LONGLONG_KEEP/long long/g' \
        -e '/_size_check\[/d' "$SRC/$f" > "$OUT/$f"
done
cp "$HERE/fakedrive.cpp" "$OUT/"
g++ -std=c++11 -O1 -w -o "$OUT/fakedrive" "$OUT/fakedrive.cpp"
"$OUT/fakedrive" "$HIT_IMAGES" "$CD79" "$@"
