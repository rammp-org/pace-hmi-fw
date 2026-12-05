# Builds espp/rtps's SPDPAgent.cpp so the HMI only takes peers that are embedded RAMMP
# nodes or the bench tools: espp participants (vendor id 13.37: the MIB, the wheels) and
# this repo's Python stand-ins (scripts/rtps_host.py, vendor id 0xCA 0xFE). The PACE RACERs
# do the same for espp peers (pace-racer-fw atos-drive/cmake/espp_rtps_espp_peers_only.cmake).
#
# The HMI's topics are for the MIB. Every ROS 2 process on the robot LAN is a Cyclone DDS
# participant, and the HMI discovered each one and exchanged endpoints with it. When such a
# process shuts down, handling its departure took most of both cores for seconds (the four
# RTPS workers and the W5500 task: under 40 of 200 % idle for 5 s on the chair, 2026-12-05),
# and the stick stream ran late. Ignoring them means a ROS 2 process coming or going costs
# the HMI one dropped announcement. ROS 2 tools can't see the HMI's topics directly; they go
# through the MIB. CONFIG_HMI_RTPS_ROS_PEERS turns this file off for a bench that needs to.
#
# The source is rewritten at configure time, so managed_components stays untouched, and the
# build stops if a new espp/rtps changes this code. The anchor is espp/rtps 1.5.0's.
idf_component_get_property(rtps_lib espp__rtps COMPONENT_LIB)
idf_component_get_property(rtps_dir espp__rtps COMPONENT_DIR)
set(spdp_src "${rtps_dir}/src/discovery/SPDPAgent.cpp")
set(spdp_out "${CMAKE_BINARY_DIR}/espp_rtps/SPDPAgent.cpp")

file(READ "${spdp_src}" spdp_text)
set(own_packet "    return; // Our own packet\n  }\n")
string(FIND "${spdp_text}" "void SPDPAgent::processProxyData(const SequenceNumber_t &announcementSn) {\n  if (m_proxyDataBuffer.m_guid.prefix.id == mp_participant->m_guidPrefix.id) {\n${own_packet}" at)
if(at EQUAL -1)
  message(FATAL_ERROR "espp/rtps: SPDPAgent::processProxyData() has changed; "
                      "review cmake/espp_rtps_embedded_peers_only.cmake")
endif()
string(REPLACE "${own_packet}" "${own_packet}  {\n    const auto &vendor = m_proxyDataBuffer.m_vendorId.vendorId;\n    const bool espp = vendor == Config::VENDOR_ID.vendorId;\n    const bool bench_tool = vendor[0] == 0xCA && vendor[1] == 0xFE; // scripts/rtps_host.py\n    if (!espp && !bench_tool) {\n      return; // A ROS 2 process, which the HMI has no use for\n    }\n  }\n" spdp_patched "${spdp_text}")
file(CONFIGURE OUTPUT "${spdp_out}" CONTENT "${spdp_patched}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${spdp_src}")

get_target_property(rtps_sources ${rtps_lib} SOURCES)
list(TRANSFORM rtps_sources REPLACE ".*/src/discovery/SPDPAgent\\.cpp$" "${spdp_out}")
if(NOT "${spdp_out}" IN_LIST rtps_sources)
  message(FATAL_ERROR "espp/rtps: SPDPAgent.cpp isn't among the component's sources")
endif()
set_target_properties(${rtps_lib} PROPERTIES SOURCES "${rtps_sources}")
