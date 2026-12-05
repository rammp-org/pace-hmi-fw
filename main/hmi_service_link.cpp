#include "hmi_service_link.hpp"

#include <chrono>
#include <memory>

#include "hmi_diag.hpp"
#include "logger.hpp"
#include "rtps_comms.hpp"
#include "service_link.hpp"

namespace {
espp::Logger logger({.tag = "service_link", .level = espp::Logger::Verbosity::INFO});
std::unique_ptr<hmi::ServiceLink> service;
} // namespace

void hmi_service_link_start() {
  if (service) {
    return;
  }
  service = std::make_unique<hmi::ServiceLink>(hmi::ServiceLink::Config{
      .refuse_ota = []() -> std::string {
        // Flash writes stall the cache, and the image ends in a restart: not with the
        // chair moving.
        return rtps_comms_chair_driving() ? "the chair is being driven: stop driving first"
                                          : "";
      },
      .ip = [] { return rtps_comms_ip(); },
      .info_extra = [] { return hmi_diag_json(); },
      .tasks = [] { return hmi_diag_tasks_json(); },
  });
  if (!service->start()) {
    logger.error("Service link did not start: no firmware updates over Ethernet");
    service.reset();
    return;
  }
  service->confirm_image_when([] { return rtps_comms_up(); }, std::chrono::seconds{20});
}
