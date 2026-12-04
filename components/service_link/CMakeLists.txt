idf_component_register(
  SRCS "src/service_link.cpp"
  INCLUDE_DIRS "include"
  REQUIRES base_component logger task dispatcher stream_frame ota
           esp_timer esp_app_format esp_hw_support lwip
)
