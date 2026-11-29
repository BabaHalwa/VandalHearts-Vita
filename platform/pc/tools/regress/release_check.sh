#!/usr/bin/env bash
# Pass the include_stage directory from a configured Vita beta or desktop build.
set -euo pipefail
pc="$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)"
include_stage="$(realpath "$1")"
out="$(mktemp -d)"
trap 'rm -f "$out/settings.o" "$out/menu" "$out/power" "$out/ini" "$out/vandalhearts.ini"; rmdir "$out"' EXIT

cc="${CC:-cc}"
flags=(-g -O1 -DPERMUTER -DPC_PORT -DVH_VITA_RELEASE -I"$pc/include" -I"$pc/src" -I"$include_stage"
       -fno-builtin-csqrt -ffunction-sections -fdata-sections -fsanitize=address,undefined -fno-sanitize-recover=all -no-pie)
"$cc" "${flags[@]}" -c "$pc/src/pc_release_settings.c" -o "$out/settings.o"
"$cc" "${flags[@]}" -D__vita__ -DVH_VITA_GPU -DVH_VITA_DIAGNOSTICS -DVH_VITA_H264 -DVH_FRAME_PROFILE \
    "$pc/tools/regress/release_menu_test.c" "$out/settings.o" -Wl,--gc-sections -lSDL2 -o "$out/menu"
"$out/menu"
"$cc" "${flags[@]}" -D__vita__ -I"$pc/tools/regress/mocks" \
    "$pc/tools/regress/release_power_test.c" "$pc/src/pc_release_settings.c" -Wl,--gc-sections -o "$out/power"
"$out/power"
"$cc" "${flags[@]}" -DVH_UNIFIED "$pc/src/pc_bootstrap.c" "$out/settings.o" \
    "$pc/tools/regress/release_settings_test.c" -Wl,--gc-sections -lSDL2 -o "$out/ini"
"$out/ini" "$out" "$pc/packaging/vita-beta/vandalhearts-defaults.ini"
