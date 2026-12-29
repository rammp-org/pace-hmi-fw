#include "idf_fake.h"

#include <algorithm>
#include <cstdarg>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <string>
#include <unistd.h>

#include "board.hpp"
#include "sched.hpp"
#include "trace.hpp"

namespace {
struct Notify {
  void *handle;
  uint32_t count;
};
Notify notify[16];
Notify &notify_of(void *task) {
  auto *n = std::find_if(std::begin(notify), std::end(notify), [task](const Notify &x) {
    return x.handle == nullptr || x.handle == task;
  });
  if (n == std::end(notify)) {
    std::abort();
  }
  n->handle = task;
  return *n;
}
struct Queue {
  UBaseType_t length, item, used, first;
  uint8_t *data;
};
struct Isr {
  gpio_isr_t handler;
  void *arg;
  gpio_int_type_t type;
  bool enabled;
};
Isr isr[GPIO_NUM_MAX];
int level[GPIO_NUM_MAX];
bool levels_ready = false;
alignas(128) uint8_t frame_buffer[2][board::WIDTH * board::HEIGHT * 2];
int64_t until(TickType_t ticks) {
  return ticks == portMAX_DELAY ? sched::FOREVER : sched::now_us() + int64_t{ticks} * 1000;
}
} // namespace

int board::gpio(int pin) {
  if (!levels_ready) { // every input is pulled up
    std::fill(std::begin(level), std::end(level), 1);
    levels_ready = true;
  }
  return level[pin];
}

void board::set_gpio(int pin, int value) {
  const int before = gpio(pin);
  level[pin] = value;
  const Isr &i = isr[pin];
  const bool edge = before != value &&
                    (i.type == GPIO_INTR_ANYEDGE || (i.type == GPIO_INTR_NEGEDGE && value == 0) ||
                     (i.type == GPIO_INTR_POSEDGE && value == 1));
  if (i.handler != nullptr && i.enabled && edge) {
    i.handler(i.arg);
  }
}

extern "C" {
const char *esp_err_to_name(esp_err_t err) { return err == ESP_OK ? "ESP_OK" : "ESP_FAIL"; }
int64_t esp_timer_get_time(void) { return sched::now_us(); }

void *heap_caps_malloc(size_t size, uint32_t) { return std::malloc(size); }
void *heap_caps_calloc(size_t n, size_t size, uint32_t) { return std::calloc(n, size); }
void *heap_caps_realloc(void *p, size_t size, uint32_t) { return std::realloc(p, size); }
void *heap_caps_aligned_alloc(size_t align, size_t size, uint32_t) {
  return std::aligned_alloc(align, (size + align - 1) / align * align);
}
void heap_caps_free(void *p) { std::free(p); }
size_t heap_caps_get_free_size(uint32_t caps) {
  return (caps & MALLOC_CAP_SPIRAM) != 0 ? 20'000'000 : 150'000;
}
size_t heap_caps_get_minimum_free_size(uint32_t) { return 90'000; }
size_t heap_caps_get_largest_free_block(uint32_t) { return 60'000; }
bool heap_caps_check_integrity_all(bool) { return true; }
bool heap_caps_check_integrity(uint32_t, bool) { return true; }
void heap_caps_get_info(multi_heap_info_t *info, uint32_t) {
  *info = {20'000'000, 1'000'000, 10'000'000, 19'000'000, 1000, 10, 1010};
}

esp_reset_reason_t esp_reset_reason(void) { return ESP_RST_POWERON; }
void esp_restart(void) {
  trace::line("RESTART", "");
  trace::finish();
}
int esp_clk_cpu_freq(void) { return 360'000'000; }
const esp_app_desc_t *esp_app_get_description(void) {
  static const esp_app_desc_t desc = {"host", "rammp-hmi-p4", "00:00:00", "Jan  1 2026", "v6.0"};
  return &desc;
}
esp_pthread_cfg_t esp_pthread_get_default_config(void) {
  return {.stack_size = 3072,
          .prio = 5,
          .inherit_cfg = false,
          .thread_name = nullptr,
          .pin_to_core = -1,
          .stack_alloc_caps = 0};
}
esp_err_t esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg) {
  trace::event("TASK", "{} stack {} prio {} core {} caps {}",
               cfg->thread_name ? cfg->thread_name : "-", cfg->stack_size, cfg->prio,
               cfg->pin_to_core, cfg->stack_alloc_caps);
  sched::set_new_thread_priority(static_cast<int>(cfg->prio));
  return ESP_OK;
}

esp_err_t gpio_config(const gpio_config_t *) { return ESP_OK; }
esp_err_t gpio_set_intr_type(gpio_num_t pin, gpio_int_type_t type) {
  isr[pin].type = type;
  return ESP_OK;
}
esp_err_t gpio_isr_handler_add(gpio_num_t pin, gpio_isr_t handler, void *arg) {
  isr[pin].handler = handler;
  isr[pin].arg = arg;
  return ESP_OK;
}
esp_err_t gpio_isr_handler_remove(gpio_num_t pin) {
  isr[pin] = {};
  return ESP_OK;
}
esp_err_t gpio_install_isr_service(int) { return ESP_OK; }
esp_err_t gpio_intr_enable(gpio_num_t pin) {
  isr[pin].enabled = true;
  return ESP_OK;
}
esp_err_t gpio_intr_disable(gpio_num_t pin) {
  isr[pin].enabled = false;
  return ESP_OK;
}
int gpio_get_level(gpio_num_t pin) { return board::gpio(pin); }

TickType_t xTaskGetTickCount(void) { return static_cast<TickType_t>(sched::now_us() / 1000); }
void vTaskDelay(TickType_t ticks) { sched::sleep_us(int64_t{ticks} * 1000); }
TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t f, const char *name, uint32_t stack,
                                           void *arg, UBaseType_t prio, StackType_t *,
                                           StaticTask_t *, BaseType_t core) {
  trace::event("TASK", "{} stack {} prio {} core {} static", name, stack, prio, core);
  void *handle = nullptr;
  sched::start(f, arg, static_cast<int>(prio), &handle);
  return handle;
}
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t f, const char *name, uint32_t stack,
                                           void *arg, UBaseType_t prio, TaskHandle_t *out,
                                           BaseType_t core, UBaseType_t caps) {
  trace::event("TASK", "{} stack {} prio {} core {} caps {}", name, stack, prio, core, caps);
  sched::start(f, arg, static_cast<int>(prio), out);
  return pdPASS;
}
void vTaskDeleteWithCaps(TaskHandle_t) { sched::wait_on(&notify, sched::FOREVER); }
TaskHandle_t xTaskGetHandle(const char *) { return sched::self(); }
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t) { return 4000; }
BaseType_t xTaskNotifyGive(TaskHandle_t task) {
  Notify &n = notify_of(task);
  n.count++;
  sched::wake(&n, true);
  return pdPASS;
}
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *) { xTaskNotifyGive(task); }
uint32_t ulTaskNotifyTake(BaseType_t, TickType_t ticks) {
  Notify &n = notify_of(sched::self());
  if (n.count == 0) {
    sched::wait_on(&n, until(ticks));
  }
  const uint32_t count = n.count;
  n.count = 0;
  return count;
}
QueueHandle_t xQueueCreateStatic(UBaseType_t length, UBaseType_t item, uint8_t *storage,
                                 StaticQueue_t *) {
  return new Queue{length, item, 0, 0, storage};
}
BaseType_t xQueueSend(QueueHandle_t handle, const void *item, TickType_t ticks) {
  auto *q = static_cast<Queue *>(handle);
  const int64_t end = until(ticks);
  while (q->used == q->length) {
    if (ticks == 0 || !sched::wait_on(q, end)) {
      return pdFALSE;
    }
  }
  std::memcpy(q->data + static_cast<size_t>((q->first + q->used) % q->length) * q->item, item,
              q->item);
  q->used++;
  sched::wake(q, true);
  return pdTRUE;
}
BaseType_t xQueuePeek(QueueHandle_t handle, void *item, TickType_t ticks) {
  const auto *q = static_cast<Queue *>(handle);
  const int64_t end = until(ticks);
  while (q->used == 0) {
    if (ticks == 0 || !sched::wait_on(q, end)) {
      return pdFALSE;
    }
  }
  std::memcpy(item, q->data + static_cast<size_t>(q->first) * q->item, q->item);
  return pdTRUE;
}
BaseType_t xQueueReceive(QueueHandle_t handle, void *item, TickType_t ticks) {
  if (xQueuePeek(handle, item, ticks) != pdTRUE) {
    return pdFALSE;
  }
  auto *q = static_cast<Queue *>(handle);
  q->first = (q->first + 1) % q->length;
  q->used--;
  sched::wake(q, true);
  return pdTRUE;
}
BaseType_t xQueueOverwrite(QueueHandle_t handle, const void *item) {
  static_cast<Queue *>(handle)->used = 0;
  return xQueueSend(handle, item, 0);
}

esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t, uint32_t n, void **fb0, ...) {
  *fb0 = frame_buffer[0];
  va_list more;
  va_start(more, fb0);
  if (n > 1) {
    *va_arg(more, void **) = frame_buffer[1];
  }
  va_end(more);
  return ESP_OK;
}
esp_err_t esp_cache_msync(void *, size_t, int) { return ESP_OK; }
esp_err_t ppa_register_client(const ppa_client_config_t *, ppa_client_handle_t *client) {
  *client = reinterpret_cast<ppa_client_handle_t>(frame_buffer);
  return ESP_OK;
}
esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t, const ppa_srm_oper_config_t *op) {
  const auto *in = static_cast<const uint16_t *>(op->in.buffer);
  auto *out = static_cast<uint16_t *>(op->out.buffer);
  std::reverse_copy(in, in + static_cast<size_t>(op->in.pic_w) * op->in.pic_h, out);
  return ESP_OK;
}
} // extern "C"
