// The few ESP-IDF and FreeRTOS calls the app makes, for the host (idf_fake.cpp).
#pragma once

#include <assert.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int esp_err_t;
#define ESP_OK 0
#define ESP_FAIL -1
#define ESP_ERR_INVALID_STATE 0x103
#define ESP_ERROR_CHECK(x) assert((x) == ESP_OK)
const char *esp_err_to_name(esp_err_t err);

#define IRAM_ATTR
#define RTC_NOINIT_ATTR

int64_t esp_timer_get_time(void);
#define ESP_LOGI(tag, ...) ((void)(tag))

// ---- heap: every capability is the host's heap; sizes are fixed so a run repeats
#define MALLOC_CAP_8BIT (1 << 2)
#define MALLOC_CAP_DMA (1 << 3)
#define MALLOC_CAP_SPIRAM (1 << 10)
#define MALLOC_CAP_INTERNAL (1 << 11)
#define MALLOC_CAP_DEFAULT (1 << 12)
typedef struct {
  size_t total_free_bytes, total_allocated_bytes, largest_free_block, minimum_free_bytes;
  size_t allocated_blocks, free_blocks, total_blocks;
} multi_heap_info_t;
void *heap_caps_malloc(size_t size, uint32_t caps);
void *heap_caps_calloc(size_t n, size_t size, uint32_t caps);
void *heap_caps_realloc(void *p, size_t size, uint32_t caps);
void *heap_caps_aligned_alloc(size_t align, size_t size, uint32_t caps);
void heap_caps_free(void *p);
size_t heap_caps_get_free_size(uint32_t caps);
size_t heap_caps_get_minimum_free_size(uint32_t caps);
size_t heap_caps_get_largest_free_block(uint32_t caps);
bool heap_caps_check_integrity_all(bool print);
bool heap_caps_check_integrity(uint32_t caps, bool print);
void heap_caps_get_info(multi_heap_info_t *info, uint32_t caps);

// ---- system
typedef enum {
  ESP_RST_UNKNOWN,
  ESP_RST_POWERON,
  ESP_RST_EXT,
  ESP_RST_SW,
  ESP_RST_PANIC,
  ESP_RST_INT_WDT,
  ESP_RST_TASK_WDT,
  ESP_RST_WDT,
  ESP_RST_DEEPSLEEP,
  ESP_RST_BROWNOUT,
  ESP_RST_SDIO,
  ESP_RST_USB,
  ESP_RST_JTAG,
  ESP_RST_EFUSE,
  ESP_RST_PWR_GLITCH,
  ESP_RST_CPU_LOCKUP
} esp_reset_reason_t;
esp_reset_reason_t esp_reset_reason(void);
void esp_restart(void) __attribute__((noreturn));
int esp_clk_cpu_freq(void);
typedef struct {
  char version[32], project_name[32], time[16], date[16], idf_ver[32];
} esp_app_desc_t;
const esp_app_desc_t *esp_app_get_description(void);
typedef struct {
  size_t stack_size, prio;
  bool inherit_cfg;
  const char *thread_name;
  int pin_to_core;
  uint32_t stack_alloc_caps;
} esp_pthread_cfg_t;
esp_pthread_cfg_t esp_pthread_get_default_config(void);
esp_err_t esp_pthread_set_cfg(const esp_pthread_cfg_t *cfg);

// ---- GPIO: what estop-core uses
typedef enum {
  GPIO_NUM_NC = -1,
  GPIO_NUM_0 = 0,
  GPIO_NUM_2 = 2,
  GPIO_NUM_47 = 47,
  GPIO_NUM_48 = 48,
  GPIO_NUM_MAX = 55
} gpio_num_t;
#define GPIO_IS_VALID_GPIO(n) ((int)(n) >= 0 && (int)(n) < GPIO_NUM_MAX)
typedef enum {
  GPIO_INTR_DISABLE,
  GPIO_INTR_POSEDGE,
  GPIO_INTR_NEGEDGE,
  GPIO_INTR_ANYEDGE
} gpio_int_type_t;
typedef enum { GPIO_MODE_INPUT = 1 } gpio_mode_t;
typedef enum { GPIO_PULLUP_DISABLE, GPIO_PULLUP_ENABLE } gpio_pullup_t;
typedef enum { GPIO_PULLDOWN_DISABLE, GPIO_PULLDOWN_ENABLE } gpio_pulldown_t;
typedef struct {
  uint64_t pin_bit_mask;
  gpio_mode_t mode;
  gpio_pullup_t pull_up_en;
  gpio_pulldown_t pull_down_en;
  gpio_int_type_t intr_type;
} gpio_config_t;
typedef void (*gpio_isr_t)(void *);
esp_err_t gpio_config(const gpio_config_t *config);
esp_err_t gpio_set_intr_type(gpio_num_t pin, gpio_int_type_t type);
esp_err_t gpio_isr_handler_add(gpio_num_t pin, gpio_isr_t handler, void *arg);
esp_err_t gpio_isr_handler_remove(gpio_num_t pin);
esp_err_t gpio_install_isr_service(int flags);
esp_err_t gpio_intr_enable(gpio_num_t pin);
esp_err_t gpio_intr_disable(gpio_num_t pin);
int gpio_get_level(gpio_num_t pin);

// ---- FreeRTOS on sched.hpp, one tick = 1 ms
typedef int BaseType_t;
typedef unsigned UBaseType_t;
typedef uint32_t TickType_t;
typedef uint8_t StackType_t;
typedef void *TaskHandle_t;
typedef void *QueueHandle_t;
typedef struct {
  void *unused[4];
} StaticTask_t;
typedef struct {
  void *unused[4];
} StaticQueue_t;
typedef void (*TaskFunction_t)(void *);
#define pdTRUE 1
#define pdFALSE 0
#define pdPASS 1
#define portMAX_DELAY 0xffffffffu
#define tskNO_AFFINITY 0x7fffffff
#define pdMS_TO_TICKS(ms) ((TickType_t)(ms))
#define portYIELD_FROM_ISR(x) ((void)(x))
TickType_t xTaskGetTickCount(void);
void vTaskDelay(TickType_t ticks);
TaskHandle_t xTaskCreateStaticPinnedToCore(TaskFunction_t f, const char *name, uint32_t stack,
                                           void *arg, UBaseType_t prio, StackType_t *stack_buf,
                                           StaticTask_t *tcb, BaseType_t core);
BaseType_t xTaskCreatePinnedToCoreWithCaps(TaskFunction_t f, const char *name, uint32_t stack,
                                           void *arg, UBaseType_t prio, TaskHandle_t *out,
                                           BaseType_t core, UBaseType_t caps);
void vTaskDeleteWithCaps(TaskHandle_t task);
TaskHandle_t xTaskGetHandle(const char *name);
UBaseType_t uxTaskGetStackHighWaterMark(TaskHandle_t task);
BaseType_t xTaskNotifyGive(TaskHandle_t task);
void vTaskNotifyGiveFromISR(TaskHandle_t task, BaseType_t *woken);
uint32_t ulTaskNotifyTake(BaseType_t clear, TickType_t ticks);
QueueHandle_t xQueueCreateStatic(UBaseType_t length, UBaseType_t item, uint8_t *storage,
                                 StaticQueue_t *queue);
BaseType_t xQueueSend(QueueHandle_t handle, const void *item, TickType_t ticks);
BaseType_t xQueueReceive(QueueHandle_t handle, void *item, TickType_t ticks);
BaseType_t xQueuePeek(QueueHandle_t handle, void *item, TickType_t ticks);
BaseType_t xQueueOverwrite(QueueHandle_t handle, const void *item);

// ---- the panel and the PPA
typedef void *esp_lcd_panel_handle_t;
esp_err_t esp_lcd_dpi_panel_get_frame_buffer(esp_lcd_panel_handle_t panel, uint32_t n, void **fb0,
                                             ...);
#define ESP_CACHE_MSYNC_FLAG_DIR_C2M 4
esp_err_t esp_cache_msync(void *addr, size_t size, int flags);
typedef struct ppa_client *ppa_client_handle_t;
typedef enum { PPA_OPERATION_SRM } ppa_operation_t;
typedef enum { PPA_SRM_COLOR_MODE_RGB565 } ppa_srm_color_mode_t;
typedef enum { PPA_SRM_ROTATION_ANGLE_0, PPA_SRM_ROTATION_ANGLE_180 = 2 } ppa_srm_rotation_angle_t;
typedef enum { PPA_TRANS_MODE_BLOCKING } ppa_trans_mode_t;
typedef struct {
  ppa_operation_t oper_type;
} ppa_client_config_t;
typedef struct {
  struct {
    const void *buffer;
    uint32_t pic_w, pic_h, block_w, block_h;
    ppa_srm_color_mode_t srm_cm;
  } in;
  struct {
    void *buffer;
    uint32_t buffer_size, pic_w, pic_h;
    ppa_srm_color_mode_t srm_cm;
  } out;
  ppa_srm_rotation_angle_t rotation_angle;
  float scale_x, scale_y;
  ppa_trans_mode_t mode;
} ppa_srm_oper_config_t;
esp_err_t ppa_register_client(const ppa_client_config_t *config, ppa_client_handle_t *client);
esp_err_t ppa_do_scale_rotate_mirror(ppa_client_handle_t client, const ppa_srm_oper_config_t *op);

#ifdef __cplusplus
}
#endif
