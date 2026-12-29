#pragma once

/**
 * @file hmi_service_link.hpp
 * @brief Firmware updates over Ethernet: the service link the MIB and the PACE RACERs
 *        serve (components/service_link), on tcp :5555 with "PACE?" discovery on udp :5556.
 *
 * An update is refused while the MIB reports the chair being driven
 * (rtps_comms_chair_driving). A new image confirms itself after 20 s with RTPS up, the
 * MIB's rule; one that never gets there loses to the previous image at the next reset.
 */

/// Opens the service port. Call after rtps_comms_start() has brought the TCP/IP stack up.
void hmi_service_link_start();
