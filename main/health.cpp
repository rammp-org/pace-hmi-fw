#include "health.hpp"

#include <algorithm>
#include <cstddef>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "sdkconfig.h"

#include "logger.hpp"

namespace {

espp::Logger logger({.tag = "health", .level = espp::Logger::Verbosity::INFO});

///////////////////////////////////////////////////////////////////////////////
// Boot record

// RTC memory is not cleared by a reset, and holds noise after power-on: the magic and
// the check word tell a record from noise.
constexpr uint32_t kBootMagic = 0x484D4931; // "HMI1"
constexpr size_t kReasons = 16;             // esp_reset_reason_t runs 0..15 on IDF v6.0
struct BootRecord {
  uint32_t magic;
  uint32_t boots;               // since power-on, this boot included
  uint16_t by_reason[kReasons]; // boots per esp_reset_reason_t
  uint32_t check;
};
RTC_NOINIT_ATTR BootRecord boot_record;

uint32_t record_check(const BootRecord &r) {
  uint32_t sum = r.magic ^ (r.boots * 2654435761u);
  for (size_t i = 0; i < kReasons; i++) {
    sum = (sum << 5 | sum >> 27) ^ r.by_reason[i];
  }
  return sum;
}

size_t reason_index(int reset_reason) {
  return static_cast<size_t>(std::clamp(reset_reason, 0, static_cast<int>(kReasons) - 1));
}

// A reset nobody asked for.
bool is_fault(esp_reset_reason_t reason) {
  switch (reason) {
  case ESP_RST_PANIC:
  case ESP_RST_INT_WDT:
  case ESP_RST_TASK_WDT:
  case ESP_RST_WDT:
  case ESP_RST_BROWNOUT:
  case ESP_RST_CPU_LOCKUP:
  case ESP_RST_PWR_GLITCH:
    return true;
  default:
    return false;
  }
}

} // namespace

const char *health_reset_word(int reset_reason) {
  switch (static_cast<esp_reset_reason_t>(reset_reason)) {
  case ESP_RST_POWERON:
    return "POWERON";
  case ESP_RST_EXT:
    return "EXT_PIN";
  case ESP_RST_SW:
    return "SW";
  case ESP_RST_PANIC:
    return "PANIC";
  case ESP_RST_INT_WDT:
    return "INT_WDT";
  case ESP_RST_TASK_WDT:
    return "TASK_WDT";
  case ESP_RST_WDT:
    return "WDT";
  case ESP_RST_DEEPSLEEP:
    return "DEEPSLEEP";
  case ESP_RST_BROWNOUT:
    return "BROWNOUT";
  case ESP_RST_SDIO:
    return "SDIO";
  case ESP_RST_USB:
    return "USB";
  case ESP_RST_JTAG:
    return "JTAG";
  case ESP_RST_EFUSE:
    return "EFUSE";
  case ESP_RST_PWR_GLITCH:
    return "PWR_GLITCH";
  case ESP_RST_CPU_LOCKUP:
    return "CPU_LOCKUP";
  default:
    return "UNKNOWN";
  }
}

void health_boot() {
  const esp_reset_reason_t reason = esp_reset_reason();
  if (reason == ESP_RST_POWERON || boot_record.magic != kBootMagic ||
      boot_record.check != record_check(boot_record)) {
    boot_record = BootRecord{};
    boot_record.magic = kBootMagic;
  }
  boot_record.boots++;
  uint16_t &count = boot_record.by_reason[reason_index(reason)];
  count = static_cast<uint16_t>(std::min<uint32_t>(count + 1u, UINT16_MAX));
  boot_record.check = record_check(boot_record);

  // One line a serial log or the LogScreen can be searched for: which image, why it
  // started, and whether it has been restarting.
  const char *version = esp_app_get_description()->version;
  if (is_fault(reason)) {
    logger.warn("BOOT {} reset={} boots={} (since power-on)", version, health_reset_word(reason),
                boot_record.boots);
  } else {
    logger.info("BOOT {} reset={} boots={} (since power-on)", version, health_reset_word(reason),
                boot_record.boots);
  }
}

uint32_t health_boot_count() { return boot_record.boots; }

uint32_t health_boot_count(int reset_reason) {
  return boot_record.by_reason[reason_index(reset_reason)];
}

void health_watchdog_feed() {
#if CONFIG_ESP_TASK_WDT_INIT
  if (esp_task_wdt_status(nullptr) == ESP_ERR_NOT_FOUND) {
    esp_task_wdt_add(nullptr);
  }
  esp_task_wdt_reset();
#endif
}
