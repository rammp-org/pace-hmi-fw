# Builds espp/rtps's SPDPAgent.cpp so it never adopts a peer with no address on the HMI's
# subnet. Starts from RAMMP-mib-fw's cmake/espp_rtps_on_subnet_only.cmake (#77) and adds the
# second edit below.
#
# A Jetson node bound to another NIC announces only that NIC's address. espp/rtps adopts it
# anyway: the peer takes a participant slot and four SEDP proxies, every send to it fails
# ("Host is unreachable"), and each failure logs a line from the send path. On the MIB that
# gapped the wheel commands past the boards' 200 ms watchdog (rammp-org/RAMMP-mib-fw#75).
# The HMI starts its participant only once DHCP has given it an address
# (rtps_comms_start), so the case the fallback was written for can't occur here.
#
# Two edits:
# 1. addProxiesForBuiltInEndpoints() loses the fallback that takes any valid locator when
#    none is on our subnet. (The MIB's edit.)
# 2. processProxyData()'s early "usable locator" check asks for a locator on our subnet too.
#    With edit 1 alone the off-subnet peer passes that check, fails to get its proxies, and
#    espp/rtps 1.4.2+ reads the failure as a full proxy pool: it evicts a participant the HMI
#    has no match with to make room, then drops the newcomer anyway. Every announcement from
#    an off-subnet peer cost an on-subnet one its slot.
#
# The source is rewritten at configure time, so managed_components stays untouched, and the
# build stops if a new espp/rtps changes this code. Delete this file once espp/rtps has an
# option for it.
idf_component_get_property(rtps_lib espp__rtps COMPONENT_LIB)
idf_component_get_property(rtps_dir espp__rtps COMPONENT_DIR)
set(spdp_src "${rtps_dir}/src/discovery/SPDPAgent.cpp")
set(spdp_out "${CMAKE_BINARY_DIR}/espp_rtps/SPDPAgent.cpp")

file(READ "${spdp_src}" spdp_text)
set(fallback_regex
    "  // Fallback: if subnet check fails.*still use any valid unicast locator so SEDP matching can proceed\\.\n  if \\(!locator\\) {\n    for [^\n]*\n      LocatorIPv4 \\*l = [^\n]*\n      if \\(l->isValid\\(\\)\\) {\n        locator = l;\n        break;\n      }\n    }\n  }\n")
string(REGEX REPLACE "${fallback_regex}" "" spdp_patched "${spdp_text}")
if(spdp_patched STREQUAL spdp_text)
  message(FATAL_ERROR "espp/rtps: the off-subnet fallback in SPDPAgent.cpp has changed; "
                      "review cmake/espp_rtps_on_subnet_only.cmake")
endif()
set(usable_old
    "    if (m_proxyDataBuffer.m_metatrafficUnicastLocatorList[i].isValid()) {\n      usableLocator = true;")
set(usable_new
    "    if (m_proxyDataBuffer.m_metatrafficUnicastLocatorList[i].isValid() &&\n        m_proxyDataBuffer.m_metatrafficUnicastLocatorList[i].isSameSubnet(\n            mp_participant->m_localIpAddress, mp_participant->m_localPrefixLength)) {\n      usableLocator = true;")
string(REPLACE "${usable_old}" "${usable_new}" spdp_on_subnet "${spdp_patched}")
if(spdp_on_subnet STREQUAL spdp_patched)
  message(FATAL_ERROR "espp/rtps: the usable-locator check in SPDPAgent.cpp has changed; "
                      "review cmake/espp_rtps_on_subnet_only.cmake")
endif()
set(spdp_patched "${spdp_on_subnet}")

file(CONFIGURE OUTPUT "${spdp_out}" CONTENT "${spdp_patched}" @ONLY)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${spdp_src}")

get_target_property(rtps_sources ${rtps_lib} SOURCES)
list(TRANSFORM rtps_sources REPLACE ".*/src/discovery/SPDPAgent\\.cpp$" "${spdp_out}")
if(NOT "${spdp_out}" IN_LIST rtps_sources)
  message(FATAL_ERROR "espp/rtps: SPDPAgent.cpp isn't among the component's sources")
endif()
set_target_properties(${rtps_lib} PROPERTIES SOURCES "${rtps_sources}")
