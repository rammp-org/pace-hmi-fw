#!/bin/bash
# LVGL 9.5 and the SquareLine export (components/ui), for WebAssembly (clang wasm32-wasi).
set -e
L=${LVGL:?set LVGL to an LVGL 9.5 checkout}; U=${UI:?set UI to components/ui}; H=$(cd "$(dirname "$0")" && pwd)
cd "$H"; mkdir -p obj/lv obj/ui
CF="--target=wasm32-wasi -O2 -w -DLV_CONF_INCLUDE_SIMPLE -I$H -I$L"
n=0
for s in $(find $L/src -name "*.c" -not -path "*/thorvg/*"); do
  o=obj/lv/$(echo $s | sed "s|$L/src/||; s|/|_|g").o
  [ -f $o ] && [ $o -nt $s ] && [ $o -nt $H/lv_conf.h ] && continue
  clang $CF -c $s -o $o & n=$((n+1)); [ $((n % 8)) -eq 0 ] && wait
done; wait
rm -f liblvgl_wasm.a; llvm-ar rcs liblvgl_wasm.a obj/lv/*.o 2>/dev/null || ar rcs liblvgl_wasm.a obj/lv/*.o
for s in $(find $U -name "*.c"); do
  clang $CF -I$U -c $s -o obj/ui/$(basename $s).o &
done; wait
for s in $U/ui_events.cpp $U/ui_theme_manager.cpp $U/ui_themes.cpp; do
  clang++ $CF -fno-exceptions -I$U -c $s -o obj/ui/$(basename $s).o
done
rm -f libui_wasm.a; llvm-ar rcs libui_wasm.a obj/ui/*.o 2>/dev/null || ar rcs libui_wasm.a obj/ui/*.o
echo "lvgl $(ls obj/lv | wc -l) objects, ui $(ls obj/ui | wc -l)"
