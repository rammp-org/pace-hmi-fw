# hmi_ui: the screens' views, everything drawn with LVGL that has moved out of main (CS-UI-02).
idf_component_register(SRCS "src/bench_pin_view.cpp"
                            "src/button_grid.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES hmi_models lvgl
                       PRIV_REQUIRES ui)

fw_component_options(${COMPONENT_LIB})
