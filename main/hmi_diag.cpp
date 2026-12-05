#include "hmi_diag.hpp"

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <vector>

#include "esp_heap_caps.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

#include "format.hpp"
#include "hmi_estop.hpp"
#include "rtps_comms.hpp"

namespace {

/// Durations counted by the longest threshold they pass, plus the longest seen.
struct Timing {
  std::atomic<uint32_t> count{0};
  std::atomic<uint32_t> over_a{0};
  std::atomic<uint32_t> over_b{0};
  std::atomic<uint32_t> over_c{0};
  std::atomic<uint32_t> max_us{0};
  void note(int64_t us, int64_t a_us, int64_t b_us, int64_t c_us) {
    count++;
    if (us >= a_us) {
      over_a++;
    }
    if (us >= b_us) {
      over_b++;
    }
    if (us >= c_us) {
      over_c++;
    }
    const auto value = static_cast<uint32_t>(us < 0 ? 0 : us);
    if (value > max_us.load()) {
      max_us = value;
    }
  }
  std::string json() const {
    return fmt::format("[{},{},{},{},{}]", count.load(), over_a.load(), over_b.load(),
                       over_c.load(), max_us.load() / 1000);
  }
};

Timing cycle;   // stick task period: over 50, 100, 200 ms (33 ms is due)
Timing adc;     // the cycle's ADC reads: over 10, 20, 50 ms
Timing publish; // one stick publish call: over 5, 20, 100 ms
std::atomic<uint32_t> publish_refused{0};
std::atomic<int64_t> last_cycle_us{0};

} // namespace

void hmi_diag_stick_cycle() {
  const int64_t now = esp_timer_get_time();
  const int64_t last = last_cycle_us.exchange(now);
  if (last != 0) {
    cycle.note(now - last, 50'000, 100'000, 200'000);
  }
}

void hmi_diag_adc_read(int64_t duration_us) { adc.note(duration_us, 10'000, 20'000, 50'000); }

void hmi_diag_stick_publish(int64_t duration_us, bool sent) {
  publish.note(duration_us, 5'000, 20'000, 100'000);
  if (!sent) {
    publish_refused++;
  }
}

std::string hmi_diag_json() {
  const auto estop = hmi_estop.status();
  const auto mib = rtps_comms_mcb_stats();
  // Each timing: [count, over the first threshold, the second, the third, longest ms].
  return fmt::format(
      "\"diag\":{{\"t_ms\":{},\"cycle_50_100_200\":{},\"adc_10_20_50\":{},"
      "\"publish_5_20_100\":{},\"publish_refused\":{},"
      "\"estop\":{{\"pub_seq\":{},\"tx_errors\":{},\"rx_errors\":{},\"latch_fresh\":{}}},"
      "\"mib_status\":{{\"samples\":{},\"lost\":{},\"max_gap_ms\":{}}},"
      "\"heap\":{{\"free\":{},\"min\":{},\"largest\":{},\"dma_free\":{}}}}}",
      esp_timer_get_time() / 1000, cycle.json(), adc.json(), publish.json(),
      publish_refused.load(), estop.pub_seq, estop.tx_errors, estop.rx_errors,
      estop.latch_fresh ? "true" : "false", mib.samples, mib.lost, mib.max_gap_us / 1000,
      heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
      heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
      heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
      heap_caps_get_free_size(MALLOC_CAP_DMA));
}

// uxTaskGetSystemState() holds the kernel's lock, with interrupts off on this core, while
// it walks every task: the cache bounds that to once a second however often a host asks.
std::string hmi_diag_tasks_json() {
  constexpr int64_t kPeriodUs = 1'000'000;
  static std::mutex mutex;
  static std::string cached;
  static int64_t taken_us = 0;
  std::lock_guard<std::mutex> lock(mutex);
  const int64_t now = esp_timer_get_time();
  if (taken_us != 0 && now - taken_us < kPeriodUs) {
    return cached;
  }
  std::vector<TaskStatus_t> tasks(uxTaskGetNumberOfTasks() + 4);
  configRUN_TIME_COUNTER_TYPE total = 0;
  const UBaseType_t n = uxTaskGetSystemState(tasks.data(), tasks.size(), &total);
  taken_us = now;
  std::string json = fmt::format("{{\"taken_ms\":{},\"run_time_us\":{},\"tasks\":[", now / 1000,
                                 static_cast<uint64_t>(total));
  for (UBaseType_t i = 0; i < n; i++) {
    std::array<char, configMAX_TASK_NAME_LEN> name{};
    std::strncpy(name.data(), tasks[i].pcTaskName, name.size() - 1);
    for (auto &c : name) {
      if (c == '"' || c == '\\') {
        c = '_';
      }
    }
    json += fmt::format("{}[\"{}\",{},{},{}]", i ? "," : "", name.data(),
                        static_cast<unsigned>(tasks[i].uxCurrentPriority),
                        static_cast<unsigned>(tasks[i].usStackHighWaterMark),
                        static_cast<uint64_t>(tasks[i].ulRunTimeCounter));
  }
  json += "]}";
  cached = json;
  return cached;
}
