// espp::Task::start() as on the board: there it hands the task's name, stack, priority and core
// to esp_pthread first. Its Linux half leaves that out, so the linker sends every call here
// (--wrap) and this does it. Built with -fno-access-control: the configuration is private.
#include "idf_fake.h"
#include "task.hpp"

extern "C" bool __real__ZN4espp4Task5startEv(espp::Task *task);
extern "C" bool __wrap__ZN4espp4Task5startEv(espp::Task *task) {
  if (!task->is_started()) {
    esp_pthread_cfg_t cfg = esp_pthread_get_default_config();
    cfg.thread_name = task->config_.name.c_str();
    cfg.stack_size = task->config_.stack_size_bytes;
    cfg.prio = task->priority_.load();
    cfg.pin_to_core = task->config_.core_id;
    cfg.stack_alloc_caps = task->config_.stack_alloc_caps;
    esp_pthread_set_cfg(&cfg);
  }
  return __real__ZN4espp4Task5startEv(task);
}
