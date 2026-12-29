# The whole firmware application on the PC: main.cpp and every component that is not a driver,
# with real LVGL and the real UI export, on simulated time. README.md says what is faked.
#   cmake -G Ninja -S tests/host/app -B OUT [-DFW_ROOT=<another tree of this repo>]
# FW_ROOT picks the firmware sources; the fakes always come from this folder, so two trees can
# be run on the same script and compared (compare.py).
cmake_minimum_required(VERSION 3.20)
project(hmi_app C CXX ASM)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_EXTENSIONS ON)
set(CMAKE_C_STANDARD 17)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE RelWithDebInfo)
endif()
option(APP_COVERAGE "count the firmware's lines" OFF)
option(APP_SANITIZE "address and undefined-behaviour checks" OFF)

get_filename_component(HERE_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../../.. ABSOLUTE)
set(FW_ROOT ${HERE_ROOT} CACHE PATH "the firmware tree to run")
set(MC ${HERE_ROOT}/managed_components)
set(MSG ${FW_ROOT}/external/rammp-rtps/components/rammp_rtps_messages/include)
find_program(CCACHE ccache)
if(CCACHE)
  set(CMAKE_C_COMPILER_LAUNCHER ${CCACHE})
  set(CMAKE_CXX_COMPILER_LAUNCHER ${CCACHE})
endif()
if(APP_SANITIZE)
  add_compile_options(-fsanitize=address,undefined -fno-omit-frame-pointer)
  add_link_options(-fsanitize=address,undefined)
endif()

# sdkconfig.h is the board's, cut to what the app and LVGL read
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-include> $<$<COMPILE_LANGUAGE:C,CXX>:${CMAKE_CURRENT_SOURCE_DIR}/sdkconfig.h>)
include_directories(${CMAKE_CURRENT_SOURCE_DIR})
add_compile_definitions(LV_USE_STDLIB_MALLOC=LV_STDLIB_CUSTOM) # as in the repo's CMakeLists.txt
# The performance monitor's CPU load: LVGL's own figure, not the PC's /proc/stat
add_compile_definitions(LV_SYSMON_GET_IDLE=lv_timer_get_idle)
add_compile_options($<$<COMPILE_LANGUAGE:C,CXX>:-funsigned-char>) # as on RISC-V

file(GLOB_RECURSE LVGL_SRC ${MC}/lvgl__lvgl/src/*.c)
add_library(lvgl STATIC ${LVGL_SRC})
target_include_directories(lvgl PUBLIC ${MC}/lvgl__lvgl ${MC}/lvgl__lvgl/include)
target_compile_options(lvgl PRIVATE -O2 -w)

file(GLOB_RECURSE UI_SRC ${FW_ROOT}/components/ui/*.c ${FW_ROOT}/components/ui/*.cpp)
add_library(ui STATIC ${UI_SRC})
target_include_directories(ui PUBLIC ${FW_ROOT}/components/ui)
target_link_libraries(ui PUBLIC lvgl)
target_compile_options(ui PRIVATE -w)

add_library(espp STATIC ${MC}/espp__logger/src/logger.cpp ${MC}/espp__task/src/task.cpp
            ${MC}/espp__filters/src/simple_lowpass_filter.cpp
            ${FW_ROOT}/components/joystick/src/joystick.cpp
            ${MC}/espp__format/detail/fmt/src/format.cc
            ${MC}/estop_core/src/esp/edge_input.cpp ${MC}/estop_core/src/esp/node.cpp
            ${MC}/estop_core/src/esp/latch.cpp ${MC}/estop_core/src/core/node_logic.cpp
            ${MC}/estop_core/src/core/latch_logic.cpp)
target_include_directories(espp PUBLIC fakes ${FW_ROOT}/components/joystick/include)
foreach(c base_component base_peripheral drv2605 filters format input_drivers logger math task touch)
  target_include_directories(espp PUBLIC ${MC}/espp__${c}/include)
endforeach()
target_include_directories(espp PUBLIC ${MC}/espp__format/detail/fmt/include
                           ${MC}/estop_core/include ${MSG} ${MC}/espp__cdr/include
                           ${MC}/espp__cdr/detail/cdr/include
                           ${MC}/espp__reflect_cpp/detail/reflect-cpp/include)
target_compile_options(espp PRIVATE -w)
target_link_libraries(espp PUBLIC lvgl)

# The firmware: everything in main/ and components/ except the drivers and what is faked.
set(FAKED "(rtps_comms|hmi_service_link|remote_ui|storage|log_capture)\\.cpp$")
set(NOT_APP ui m5stack-tab5 joystick service_link fw_core)
file(GLOB FW_SRC ${FW_ROOT}/main/*.cpp ${FW_ROOT}/main/*.c)
set(FW_INC ${FW_ROOT}/main ${FW_ROOT}/components/joystick/include)
file(GLOB COMPONENTS ${FW_ROOT}/components/*)
foreach(dir IN LISTS COMPONENTS)
  get_filename_component(name ${dir} NAME)
  if(IS_DIRECTORY ${dir} AND NOT name IN_LIST NOT_APP)
    file(GLOB src ${dir}/src/*.cpp)
    list(APPEND FW_SRC ${src})
    list(APPEND FW_INC ${dir}/include)
  endif()
endforeach()
list(FILTER FW_SRC EXCLUDE REGEX ${FAKED})
add_library(firmware OBJECT ${FW_SRC})
target_include_directories(firmware PUBLIC ${FW_INC})
target_link_libraries(firmware PUBLIC ui espp)
target_compile_options(firmware PRIVATE -w $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++23>)
if(APP_COVERAGE)
  target_compile_options(firmware PRIVATE -O0 --coverage)
endif()

# click.wav under the names IDF's EMBED_TXTFILES gives it (it adds a NUL)
file(WRITE ${CMAKE_CURRENT_BINARY_DIR}/click.S
".section .rodata
.global _binary_click_wav_start
_binary_click_wav_start:
.incbin \"${FW_ROOT}/main/click.wav\"
.byte 0
.global _binary_click_wav_end
_binary_click_wav_end:
.section .note.GNU-stack,\"\",@progbits
")
# v6.1.0-alpha has no stick injection in its remote UI
file(STRINGS ${FW_ROOT}/main/remote_ui.hpp STICK_INJECT REGEX "remote_ui_stick\\(")
if(STICK_INJECT)
  set_source_files_properties(board.cpp PROPERTIES COMPILE_DEFINITIONS APP_HAS_STICK_INJECT=1)
endif()

add_executable(app player.cpp board.cpp net.cpp idf_fake.cpp task_start.cpp sched.cpp
               ${CMAKE_CURRENT_BINARY_DIR}/click.S)
target_include_directories(app PRIVATE ${FW_INC})
target_link_libraries(app PRIVATE firmware ui espp lvgl dl)
target_link_options(app PRIVATE -rdynamic -Wl,--wrap=_ZN4espp4Task5startEv)
set_source_files_properties(task_start.cpp PROPERTIES COMPILE_OPTIONS -fno-access-control)
if(APP_COVERAGE)
  target_link_options(app PRIVATE --coverage)
  target_compile_definitions(app PRIVATE APP_COVERAGE=1)
endif()
