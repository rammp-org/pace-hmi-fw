# hmi_ui: the screens' views, everything drawn with LVGL that has moved out of main (CS-UI-02).
idf_component_register(SRCS "src/battery_view.cpp"
                            "src/bench_pin_view.cpp"
                            "src/brightness_view.cpp"
                            "src/button_grid.cpp"
                            "src/display_flip.cpp"
                            "src/fps_meter.cpp"
                            "src/overdraw.cpp"
                            "src/rtps_label_view.cpp"
                            "src/status_band_view.cpp"
                            "src/topbar_view.cpp"
                            "src/widget_tree.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_ppa hmi_models logger lvgl
                       PRIV_REQUIRES esp_mm esp_timer format hmi_format rammp_rtps_messages ui)

fw_component_options(${COMPONENT_LIB})
