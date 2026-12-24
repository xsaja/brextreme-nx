#!/usr/bin/env bash
# The menu, the settings file's edits and the reading of GitHub's answer, checked on the PC (MSYS2 MINGW64's g++):
#   tools/menu_test/build.sh <work dir> [a releases/latest JSON]
# Writes the screens as .ppm to the work dir, drawn by a small software rasterizer.
set -euo pipefail
HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$HERE/../.."
OUT="$1"
mkdir -p "$OUT"
cd "$ROOT"
[ -f "$OUT/imgui.a" ] || {
    for f in imgui imgui_draw imgui_tables imgui_widgets; do g++ -O1 -Ithird_party/imgui -c third_party/imgui/$f.cpp -o "$OUT/$f.o" & done
    wait
    ar rcs "$OUT/imgui.a" "$OUT"/imgui*.o
}
g++ -std=c++20 -O1 -Wall -Wextra -static -Iswitch -Isdk/runtime -Ithird_party/imgui tools/menu_test/main.cpp switch/menu.cpp \
    switch/settings_file.cpp "$OUT/imgui.a" -limm32 -ldwmapi -lgdi32 -o "$OUT/menu_test"
"$OUT/menu_test" "$@"
