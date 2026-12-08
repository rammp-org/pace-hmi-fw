#!/bin/bash
# Builds ../hmi_screen.wasm: the joystick's ProtoBOB screens for the virtual chair's virtual
# joystick. clang 18+ with the wasm32-wasi libraries (Ubuntu: apt install clang lld wasi-libc
# libc++-18-dev-wasm32 libc++abi-18-dev-wasm32 libclang-rt-18-dev-wasm32).
#   LVGL=<lvgl 9.5 checkout>  HMI=<pace-hmi-fw checkout>  ./build.sh
set -e
H=$(cd "$(dirname "$0")" && pwd)
HMI=${HMI:-$(cd "$H/../../.." && pwd)}
export LVGL=${LVGL:?set LVGL to an LVGL 9.5 checkout} UI=$HMI/components/ui
R=$HMI/external/rammp-rtps/components/rammp_rtps_messages/include
"$H/build_libs.sh"
CF="--target=wasm32-wasi -O2 -std=c++20 -fno-exceptions -DLV_CONF_INCLUDE_SIMPLE -I$H -I$LVGL -I$UI -I$HMI/main -I$R"
cd "$H"
clang++ $CF -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -c "$HMI/main/protobob.cpp" -o obj/protobob.o
clang++ $CF -Wall -Wno-unused-function -c hmi_web.cpp -o obj/hmi_web.o
FONTS=()
for f in "$HMI"/main/protobob_fonts/*.c; do
  o=obj/$(basename "$f" .c).o
  clang --target=wasm32-wasi -O2 -w -DLV_CONF_INCLUDE_SIMPLE -I"$H" -I"$LVGL" -c "$f" -o "$o"
  FONTS+=("$o")
done
clang --target=wasm32-wasi -O2 -c cxa_stub.c -o obj/cxa_stub.o
clang++ --target=wasm32-wasi -O2 -mexec-model=reactor -Wl,--strip-all \
  -Wl,--allow-undefined-file=imports.txt -Wl,-z,stack-size=1048576 -Wl,--initial-memory=67108864 \
  obj/hmi_web.o obj/protobob.o "${FONTS[@]}" obj/cxa_stub.o libui_wasm.a liblvgl_wasm.a -o ../hmi_screen.wasm
ls -la ../hmi_screen.wasm
