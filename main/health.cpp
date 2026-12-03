#include "health.hpp"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <memory>
#include <mutex>

#include "esp_app_desc.h"
#include "esp_attr.h"
#include "esp_core_dump.h"
#include "esp_heap_caps.h"
#include "esp_system.h"
#include "esp_task_wdt.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"
#include "sdkconfig.h"

#include "format.hpp"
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

// Failed starts in a row (health_init_failed), kept the same way.
constexpr uint32_t kInitMagic = 0x494E4954; // "INIT"
struct InitRecord {
  uint32_t magic;
  uint32_t failed_starts;
  uint32_t check;
};
RTC_NOINIT_ATTR InitRecord init_record;

uint32_t init_check(const InitRecord &r) { return ~(r.magic ^ (r.failed_starts * 2654435761u)); }

///////////////////////////////////////////////////////////////////////////////
// The record

uint32_t record_number = 0;

// The last panic's core dump, read once: which task, where, and from which image.
std::string coredump_text() {
#if CONFIG_ESP_COREDUMP_ENABLE_TO_FLASH
  if (esp_core_dump_image_check() != ESP_OK) {
    return "present=0";
  }
  // about 1.2 KB with its stack dump: not on rtps_pub's stack
  auto summary = std::make_unique<esp_core_dump_summary_t>();
  if (esp_core_dump_get_summary(summary.get()) != ESP_OK) {
    return "present=1 summary=unreadable";
  }
  char task[sizeof(summary->exc_task) + 1] = {};
  std::memcpy(task, summary->exc_task, sizeof(summary->exc_task));
  std::replace(task, task + std::strlen(task), ' ', '_');
  char dump_elf[sizeof(summary->app_elf_sha256) + 1] = {};
  std::memcpy(dump_elf, summary->app_elf_sha256, sizeof(summary->app_elf_sha256));
  char this_elf[sizeof(summary->app_elf_sha256) + 1] = {};
  esp_app_get_elf_sha256(this_elf, sizeof(summary->app_elf_sha256));
  return fmt::format("present=1 task={} pc={:#010x} ra={:#010x} mcause={:#x} mtval={:#010x} "
                     "elf={} this_elf={}",
                     task, summary->exc_pc, summary->ex_info.ra, summary->ex_info.mcause,
                     summary->ex_info.mtval, dump_elf, this_elf);
#else
  return "present=0 partition=none";
#endif
}

// Per-task stack headroom. uxTaskGetSystemState() is the only public way to list every
// task, and it measures each stack inside one critical section (interrupts off for some
// 30 tasks; how long is not known before a board says so in task_list_us), so it runs
// only when the number of tasks changes.
// Between those, each stack is measured here, from the address the list gave: the same
// count of never-written fill bytes, with the scheduler running. A task deleted since the
// list was made reads as whatever its freed stack now holds, until the next list.
int64_t list_us = 0; // how long the last uxTaskGetSystemState() took
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
constexpr uint8_t kStackFill = 0xa5; // tskSTACK_FILL_BYTE, private to FreeRTOS's tasks.c
struct TaskSlot {
  char name[configMAX_TASK_NAME_LEN];
  const uint8_t *stack; // its lowest address: the end the stack grows towards
  uint32_t free;        // bytes never written, at the last look
};
std::vector<TaskSlot> tasks;
UBaseType_t tasks_listed = 0; // uxTaskGetNumberOfTasks() when `tasks` was built

void list_tasks(UBaseType_t count) {
  std::vector<TaskStatus_t> status(count + 4); // a task may start between the two calls
  const int64_t before = esp_timer_get_time();
  const UBaseType_t got = uxTaskGetSystemState(status.data(), status.size(), nullptr);
  list_us = esp_timer_get_time() - before;
  tasks.clear();
  tasks.reserve(got);
  for (UBaseType_t i = 0; i < got; i++) {
    TaskSlot slot{};
    // pcTaskName points into the task's control block: a fixed-size copy, never strlen
    for (size_t c = 0; c + 1 < sizeof(slot.name) && status[i].pcTaskName[c] != '\0'; c++) {
      const char ch = status[i].pcTaskName[c];
      slot.name[c] = ch > ' ' && ch < 0x7f && ch != '=' ? ch : '_';
    }
    slot.stack = reinterpret_cast<const uint8_t *>(status[i].pxStackBase);
    slot.free = status[i].usStackHighWaterMark;
    tasks.push_back(slot);
  }
  std::sort(tasks.begin(), tasks.end(),
            [](const TaskSlot &a, const TaskSlot &b) { return std::strcmp(a.name, b.name) < 0; });
  tasks_listed = count;
}

// Never reads past what was unused at the last look, so never past the stack.
uint32_t unused_stack(const TaskSlot &task) {
  uint32_t n = 0;
  while (n < task.free && task.stack[n] == kStackFill) {
    n++;
  }
  return n;
}
#endif

// Lists the tasks again if one has come or gone. Before the sys line, which prints how
// long the listing took.
void refresh_task_list() {
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
  if (const UBaseType_t count = uxTaskGetNumberOfTasks(); count != tasks_listed) {
    list_tasks(count);
  }
#endif
}

// Appends the stack lines to the record.
void stack_lines(std::vector<std::string> &lines) {
#if CONFIG_FREERTOS_USE_TRACE_FACILITY
  constexpr size_t kPerLine = 6; // about 150 characters a line
  std::string line;
  for (size_t i = 0; i < tasks.size(); i++) {
    if (i % kPerLine == 0) {
      line = fmt::format("HEALTH stack n={}", record_number);
    }
    tasks[i].free = unused_stack(tasks[i]);
    line += fmt::format(" {}={}", tasks[i].name, tasks[i].free);
    if (i % kPerLine == kPerLine - 1 || i + 1 == tasks.size()) {
      lines.push_back(std::move(line));
    }
  }
#else
  (void)lines;
#endif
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

[[noreturn]] void health_init_failed(const char *what) {
  if (init_record.magic != kInitMagic || init_record.check != init_check(init_record)) {
    init_record = InitRecord{kInitMagic, 0, 0};
  }
  init_record.failed_starts++;
  init_record.check = init_check(init_record);
  const int wait_s = init_record.failed_starts > 3 ? 60 : 5;
  logger.error("INIT FAILED {}: failed start {} in a row, restarting in {} s", what,
               init_record.failed_starts, wait_s);
  vTaskDelay(pdMS_TO_TICKS(wait_s * 1000));
  esp_restart();
}

void health_init_done() {
  init_record = InitRecord{kInitMagic, 0, 0};
  init_record.check = init_check(init_record);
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

std::vector<std::string> health_record() {
  static std::mutex record_mutex; // rtps_start prints it until rtps_pub takes over
  std::lock_guard<std::mutex> lock(record_mutex);
  record_number++;
  std::vector<std::string> lines;
  lines.reserve(12);

  refresh_task_list();
  lines.push_back(fmt::format(
      "HEALTH sys n={} up_s={} ver={} reset={} boots={} panic={} task_wdt={} int_wdt={} "
      "brownout={} tasks={} task_list_us={}",
      record_number, esp_timer_get_time() / 1'000'000, esp_app_get_description()->version,
      health_reset_word(esp_reset_reason()), health_boot_count(), health_boot_count(ESP_RST_PANIC),
      health_boot_count(ESP_RST_TASK_WDT),
      health_boot_count(ESP_RST_INT_WDT) + health_boot_count(ESP_RST_WDT),
      health_boot_count(ESP_RST_BROWNOUT), uxTaskGetNumberOfTasks(), list_us));

  static const std::string coredump = coredump_text(); // flash does not change under us
  lines.push_back(fmt::format("HEALTH coredump n={} {}", record_number, coredump));

  // Internal RAM is where the stacks, lwIP and every allocation up to 512 B live; its
  // DMA-capable part is what the W5500's per-frame bounce buffer needs. free and min are
  // counters; the largest block needs a walk of the heap with its lock held, timed here.
  const int64_t before_walk = esp_timer_get_time();
  multi_heap_info_t internal{};
  heap_caps_get_info(&internal, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  multi_heap_info_t dma{};
  heap_caps_get_info(&dma, MALLOC_CAP_DMA);
  const int64_t walk_us = esp_timer_get_time() - before_walk;
  lines.push_back(fmt::format(
      "HEALTH heap n={} int_free={} int_min={} int_big={} int_blocks={} dma_free={} dma_min={} "
      "dma_big={} psram_free={} psram_min={} walk_us={}",
      record_number, internal.total_free_bytes, internal.minimum_free_bytes,
      internal.largest_free_block, internal.allocated_blocks, dma.total_free_bytes,
      dma.minimum_free_bytes, dma.largest_free_block, heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
      heap_caps_get_minimum_free_size(MALLOC_CAP_SPIRAM), walk_us));

  // LVGL's allocator is the PSRAM heap itself (lv_mem_psram.c), so these are the numbers
  // lv_mem_monitor() gives. PSRAM holds thousands of blocks, and the walk holds the lock
  // every allocation from PSRAM needs, a critical section: once every kPsramWalkEvery
  // records, the first a minute in so that it misses the discovery burst at start, and
  // the record it was last done in is printed (walked_n; 0 = not yet, the figures are 0).
  constexpr uint32_t kPsramWalkEvery = 30;
  constexpr uint32_t kPsramWalkFirst = 6;
  static multi_heap_info_t psram{};
  static uint32_t psram_walked = 0; // the record it was last walked in
  static int64_t psram_walk_us = 0;
  if (record_number % kPsramWalkEvery == kPsramWalkFirst) {
    const int64_t before = esp_timer_get_time();
    heap_caps_get_info(&psram, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    psram_walk_us = esp_timer_get_time() - before;
    psram_walked = record_number;
  }
  lines.push_back(fmt::format(
      "HEALTH lvgl n={} heap=psram total={} used={} used_blocks={} free_blocks={} big={} "
      "walked_n={} walk_us={}",
      record_number, heap_caps_get_total_size(MALLOC_CAP_SPIRAM), psram.total_allocated_bytes,
      psram.allocated_blocks, psram.free_blocks, psram.largest_free_block, psram_walked,
      psram_walk_us));

  stack_lines(lines);
  return lines;
}

uint32_t health_record_number() { return record_number; }

void health_print(const std::string &line) { fmt::print("{}\n", line); }
