# hmi::drive: when the HMI asks the MIB to drive, to stop and for push assist, what it does with
# the answers, and when the stick may drive. Pure logic: no LVGL, no ESP-IDF, no RTPS stack.
# Host tests: components/drive_session/test (tests/manifest.d/drive_session.yaml).
idf_component_register(
  SRCS "src/drive_session.cpp" "src/mib_view.cpp"
  INCLUDE_DIRS "include"
  REQUIRES hmi_rtps_spec rammp_rtps_messages)

fw_component_options(${COMPONENT_LIB})

# Safety code: a switch over an enum names every enumerator (CS-TYP-06).
target_compile_options(${COMPONENT_LIB} PRIVATE -Wswitch-enum -Werror=switch-enum)
