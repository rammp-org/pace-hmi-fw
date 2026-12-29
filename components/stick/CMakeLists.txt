# hmi::stick: raw stick millivolts to the keypad key, the drive command and the seat command, and
# what one edge of the stick button means. Pure logic: no LVGL, no ESP-IDF, no RTPS.
# Host tests: components/stick/test (tests/manifest.d/stick.yaml).
idf_component_register(
  SRCS "src/stick_pipeline.cpp"
  INCLUDE_DIRS "include"
  REQUIRES joystick)

fw_component_options(${COMPONENT_LIB})

# Safety code: a switch over an enum names every enumerator (CS-TYP-06).
target_compile_options(${COMPONENT_LIB} PRIVATE -Wswitch-enum -Werror=switch-enum)
