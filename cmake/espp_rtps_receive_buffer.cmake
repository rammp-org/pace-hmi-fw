# Builds espp/rtps's EsppTransport.cpp with a 1472-byte per-datagram receive buffer instead
# of 8192. Taken from pace-racer-fw's cmake/espp_rtps_receive_buffer.cmake (atos-drive D50).
#
# Each datagram the reactor hands a worker goes through espp::UdpSocket::receive(), which
# allocates a zeroed buffer of ReceiveConfig::buffer_size with new[] for the recvfrom() and
# then copies the datagram out of it. EsppTransport fixes that size at 8 KB when
# fragmentation is off, and espp/rtps through 1.4.9 has no option for it (esp-cpp/espp#969;
# #970 adds RTPS_RECEIVE_BUFFER_SIZE and is not merged). With exceptions off a new[] that
# fails is an abort: on 2026-12-02 a MIB reboot panicked both chair wheels in exactly this
# allocation (rammp-org/pace-racer-fw#31).
#
# On the HMI the 8 KB comes from PSRAM (anything over CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL,
# 512), where there is room, so what this saves here is the work: 8 KB of PSRAM zeroed per
# datagram on a priority-20 worker becomes 1472 bytes.
#
# 1472 is the largest datagram the HMI can be handed. lwIP here does not reassemble IPv4
# fragments (CONFIG_LWIP_IP4_REASSEMBLY off, checked below), so a datagram is at most one
# Ethernet frame's payload: 1500 MTU - 20 IPv4 header - 8 UDP header. A buffer of that size
# truncates nothing.
#
# The source is rewritten at configure time, as cmake/espp_rtps_on_subnet_only.cmake does,
# so managed_components stays untouched, and the build stops if a new espp/rtps changes
# this code. Delete this file once espp/rtps has the option, and set it to 1472.
if(NOT DEFINED CONFIG_LWIP_MAX_SOCKETS)
  message(FATAL_ERROR "sdkconfig values are not visible here; the checks below would pass "
                      "vacuously (cmake/espp_rtps_receive_buffer.cmake)")
endif()
if(CONFIG_LWIP_IP4_REASSEMBLY)
  message(FATAL_ERROR "CONFIG_LWIP_IP4_REASSEMBLY is on: a reassembled datagram can exceed "
                      "1472 B; review cmake/espp_rtps_receive_buffer.cmake")
endif()
if(CONFIG_RTPS_ENABLE_FRAGMENTATION)
  message(FATAL_ERROR "CONFIG_RTPS_ENABLE_FRAGMENTATION is on; "
                      "review cmake/espp_rtps_receive_buffer.cmake")
endif()

idf_component_get_property(rtps_lib espp__rtps COMPONENT_LIB)
idf_component_get_property(rtps_dir espp__rtps COMPONENT_DIR)
set(transport_src "${rtps_dir}/src/communication/EsppTransport.cpp")
set(transport_out "${CMAKE_BINARY_DIR}/espp_rtps/EsppTransport.cpp")

file(READ "${transport_src}" transport_text)
set(rx_size "#else\n  receive_config.buffer_size = 1024 * 8;\n#endif\n")
string(FIND "${transport_text}" "${rx_size}" at)
if(at EQUAL -1)
  message(FATAL_ERROR "espp/rtps: EsppTransport::startReceiver()'s receive buffer size has "
                      "changed; review cmake/espp_rtps_receive_buffer.cmake")
endif()
string(REPLACE "${rx_size}" "#else\n  receive_config.buffer_size = 1472; // one Ethernet frame's UDP payload: lwIP does no reassembly (cmake/espp_rtps_receive_buffer.cmake)\n#endif\n" transport_patched "${transport_text}")
file(CONFIGURE OUTPUT "${transport_out}" CONTENT "${transport_patched}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${transport_src}")

get_target_property(rtps_sources ${rtps_lib} SOURCES)
list(TRANSFORM rtps_sources REPLACE ".*/src/communication/EsppTransport\\.cpp$" "${transport_out}")
if(NOT "${transport_out}" IN_LIST rtps_sources)
  message(FATAL_ERROR "espp/rtps: EsppTransport.cpp isn't among the component's sources")
endif()
set_target_properties(${rtps_lib} PROPERTIES SOURCES "${rtps_sources}")
