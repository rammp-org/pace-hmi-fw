# net_link: the network link (W5500 Ethernet, or Wi-Fi through the Tab5's ESP32-C6), the HMI's one
# RTPS participant with every publisher and subscriber, its e-stop node, and the firmware-update
# port. README.md has the concern and requirements.
idf_component_register(SRCS "src/hmi_service_link.cpp"
                            "src/link_log.cpp"
                            "src/rtps_comms.cpp"
                       INCLUDE_DIRS "include"
                       REQUIRES estop_core hmi_rtps_spec
                       PRIV_REQUIRES cdr
                                     esp_driver_gpio
                                     esp_driver_spi
                                     esp_eth
                                     esp_event
                                     esp_hosted
                                     esp_netif
                                     esp_timer
                                     esp_wifi
                                     logger
                                     lwip
                                     rtps
                                     service_link
                                     storage
                                     task
                                     w5500)

fw_component_options(${COMPONENT_LIB})
