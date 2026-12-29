// espp::Button and Interrupt, fed by board::set_gpio.
#pragma once

#include <functional>
#include <string_view>

#include "base_component.hpp"
#include "task.hpp"

namespace espp {
class Interrupt {
public:
  struct Event {
    uint8_t gpio_num;
    bool active;
  };
  enum class ActiveLevel { LOW = 0, HIGH = 1 };
  enum class Type { ANY_EDGE };
  using event_callback_fn = std::function<void(const Event &)>;
  struct PinConfig {
    int gpio_num;
    event_callback_fn callback;
    bool auto_reenable = true;
    ActiveLevel active_level;
    Type interrupt_type = Type::ANY_EDGE;
    bool pullup_enabled = false;
    bool pulldown_enabled = false;
  };
};
class Button : public Interrupt {
public:
  using InterruptType = Interrupt::Type;
  struct Config {
    std::string_view name{"Button"};
    int isr_core_id = -1;
    PinConfig interrupt_config;
    Task::BaseConfig task_config{};
    Logger::Verbosity log_level = Logger::Verbosity::WARN;
  };
  explicit Button(const Config &config);
};
} // namespace espp
