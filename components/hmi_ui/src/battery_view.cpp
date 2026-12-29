// BatteryView: the chair's battery in the TopBar.

#include "hmi_ui/battery_view.hpp"

#include <algorithm>

#include "hmi_format/battery.hpp"
#include "ui.h"

#include "components/ui_comp_topbar.h"
#include "hmi_ui/colours.hpp"

namespace {
constexpr lv_state_t LOW_STATE = LV_STATE_USER_1;

// The warning colour (LOW_STATE) below 20%.
void show_low(lv_obj_t *obj, lv_subject_t *pct) {
  if (hmi::format::battery_low(lv_subject_get_int(pct))) {
    lv_obj_add_state(obj, LOW_STATE);
  } else {
    lv_obj_remove_state(obj, LOW_STATE);
  }
}

// part | state as a style selector (C++ will not OR two different enum types)
constexpr lv_style_selector_t low(lv_part_t part) {
  return static_cast<lv_style_selector_t>(part) | static_cast<lv_style_selector_t>(LOW_STATE);
}
} // namespace

void hmi::ui::BatteryView::bar_observer_cb(lv_observer_t *observer, lv_subject_t *subject) {
  lv_obj_t *bar = lv_observer_get_target_obj(observer);
  lv_bar_set_value(bar, std::max<int32_t>(lv_subject_get_int(subject), 0), LV_ANIM_OFF);
  show_low(bar, subject);
}

void hmi::ui::BatteryView::label_observer_cb(lv_observer_t *observer, lv_subject_t *subject) {
  show_low(lv_observer_get_target_obj(observer), subject);
}

void hmi::ui::BatteryView::init() {
  lv_subject_init_string(&text_subject_, text_buf_.data(), text_prev_buf_.data(), text_buf_.size(),
                         "--");
  lv_subject_init_int(&pct_subject_, hmi::format::BATTERY_UNKNOWN);
}

void hmi::ui::BatteryView::note_received() { rx_us_ = config_.now_us(); }

void hmi::ui::BatteryView::show(int32_t pct, const char *text) {
  lv_subject_copy_string(&text_subject_, text);
  lv_subject_set_int(&pct_subject_, pct);
}

void hmi::ui::BatteryView::poll() {
  const int64_t rx = rx_us_.load();
  if (lv_subject_get_int(&pct_subject_) != hmi::format::BATTERY_UNKNOWN &&
      (rx == 0 || config_.now_us() - rx > STALE_US)) {
    show(hmi::format::BATTERY_UNKNOWN, "--");
  }
}

void hmi::ui::BatteryView::poll_cb(lv_timer_t *timer) {
  static_cast<BatteryView *>(lv_timer_get_user_data(timer))->poll();
}

void hmi::ui::BatteryView::start_poll() { lv_timer_create(poll_cb, POLL_MS, this); }

void hmi::ui::BatteryView::bind(lv_obj_t *bar) {
  if (bar == nullptr) {
    return;
  }
  lv_obj_t *battery = ui_comp_get_child(bar, UI_COMP_TOPBAR_BATTERY);
  lv_obj_t *battery_pct = ui_comp_get_child(bar, UI_COMP_TOPBAR_BATTERYPCT);
  const lv_color_t warn = lv_color_hex(STATUS_ORANGE);
  lv_obj_set_style_bg_color(battery, warn, low(LV_PART_INDICATOR));
  lv_obj_set_style_border_color(battery, warn, low(LV_PART_MAIN));
  lv_obj_set_style_text_color(battery_pct, warn, low(LV_PART_MAIN));
  // The generated label is right-aligned in a box ending right of the bar, so a longer
  // text ("24.8 V") grew left over the icon. Anchor its left edge just past the bar and
  // let it grow right instead (~100 px to the screen edge).
  lv_obj_update_layout(bar);
  lv_obj_set_width(battery_pct, LV_SIZE_CONTENT);
  lv_obj_set_style_text_align(battery_pct, LV_TEXT_ALIGN_LEFT, LV_PART_MAIN);
  lv_obj_set_x(battery_pct, lv_obj_get_x(battery) + lv_obj_get_width(battery) + 12);
  lv_label_bind_text(battery_pct, &text_subject_, nullptr);
  lv_subject_add_observer_obj(&pct_subject_, bar_observer_cb, battery, nullptr);
  lv_subject_add_observer_obj(&pct_subject_, label_observer_cb, battery_pct, nullptr);
}
