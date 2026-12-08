#!/usr/bin/env bash
# Builds base_sim (the virtual chair's base linkages, run by the base firmware's own pose code):
#   ../base_sim.exe  for Windows (mingw-w64, static: runs on any Windows PC, nothing to install)
#   ./base_sim       for Linux (tests)
# from prototype-fw/base_linkage (main/ + test/sim/) and this folder's sim/eyou_motor.hpp.
#   BASE=~/code/rammp-org/prototype-fw/base_linkage ./build.sh
# Rebuild whenever base_linkage's pose code (pose_runner, pose_planner, base_controller,
# base_geometry, base_calibration) changes, so the virtual chair keeps moving as the chair does.
set -euo pipefail
cd "$(dirname "$0")"
: "${BASE:?set BASE to prototype-fw/base_linkage}"
src=(base_sim.cpp "$BASE/main/pose_runner.cpp" "$BASE/main/base_controller.cpp")
inc=(-I sim -I "$BASE/test/sim" -I "$BASE/main")
flags=(-std=c++20 -O2 -Wall -Wextra)
"${CXX:-c++}" "${flags[@]}" "${inc[@]}" -o base_sim "${src[@]}" -pthread
echo "base_sim (Linux): ok"
if command -v x86_64-w64-mingw32-g++-posix >/dev/null; then
  x86_64-w64-mingw32-g++-posix "${flags[@]}" -D_USE_MATH_DEFINES "${inc[@]}" -static -s -o ../base_sim.exe "${src[@]}"
  echo "../base_sim.exe (Windows): $(stat -c %s ../base_sim.exe) bytes"
else
  echo "no x86_64-w64-mingw32-g++-posix: base_sim.exe not rebuilt"
fi
