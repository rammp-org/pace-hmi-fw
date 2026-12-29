# hmi_ui: the screens' views, everything drawn with LVGL that has moved out of main (CS-UI-02).
idf_component_register(SRCS "src/battery_view.cpp"
                            "src/bench_pin_view.cpp"
                            "src/brightness_view.cpp"
                            "src/button_grid.cpp"
                            "src/rtps_label_view.cpp"
                            "src/status_band_view.cpp"
                            "src/topbar_view.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES hmi_models lvgl
                       PRIV_REQUIRES hmi_format rammp_rtps_messages ui)

fw_component_options(${COMPONENT_LIB})
