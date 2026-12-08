#!/usr/bin/env bash
# Builds ../base_sim.wasm (base_sim_web.cpp + base_rig.hpp) for virtual_joystick.html: the base
# firmware's own pose code from prototype-fw/base_linkage, in the page.
#   BASE=~/code/rammp-org/prototype-fw/base_linkage ./build_web.sh
# clang 18 with the wasm32-wasi libraries (as ../hmi_web/build.sh). Rebuild whenever base_linkage's
# pose code changes (as base_sim.exe), then rebuild the page (web/: npm run build).
set -euo pipefail
cd "$(dirname "$0")"
: "${BASE:?set BASE to prototype-fw/base_linkage}"
mkdir -p obj
clang --target=wasm32-wasi -O2 -c ../hmi_web/cxa_stub.c -o obj/cxa_stub.o # C: libc++'s new / delete need it
clang++ --target=wasm32-wasi -O2 -std=c++20 -fno-exceptions -D_USE_MATH_DEFINES -include wasm_no_threads.hpp \
  -Wall -Wextra -Wno-unused-parameter -I sim -I "$BASE/test/sim" -I "$BASE/main" \
  -mexec-model=reactor -Wl,--strip-all -Wl,-z,stack-size=1048576 \
  base_sim_web.cpp "$BASE/main/pose_runner.cpp" "$BASE/main/base_controller.cpp" obj/cxa_stub.o -o ../base_sim.wasm
ls -la ../base_sim.wasm
