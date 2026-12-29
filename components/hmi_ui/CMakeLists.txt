# hmi_ui: the screens' views, everything drawn with LVGL that has moved out of main (CS-UI-02).
idf_component_register(SRCS "src/actions_view.cpp"
                            "src/battery_view.cpp"
                            "src/bench_pin_view.cpp"
                            "src/brightness_view.cpp"
                            "src/button_grid.cpp"
                            "src/diagnostics_view.cpp"
                            "src/display_flip.cpp"
                            "src/fps_meter.cpp"
                            "src/hold_gesture.cpp"
                            "src/lock_view.cpp"
                            "src/motor_rows.cpp"
                            "src/nav_view.cpp"
                            "src/on_demand_screens.cpp"
                            "src/overdraw.cpp"
                            "src/refusal_view.cpp"
                            "src/rtps_label_view.cpp"
                            "src/seat_control_view.cpp"
                            "src/seat_view.cpp"
                            "src/settings_view.cpp"
                            "src/status_band_view.cpp"
                            "src/topbar_view.cpp"
                            "src/widget_tree.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES esp_driver_ppa hmi_format hmi_models hmi_rtps_spec logger lvgl rammp_rtps_messages settings
                       PRIV_REQUIRES esp_mm esp_timer ui)

fw_component_options(${COMPONENT_LIB})
