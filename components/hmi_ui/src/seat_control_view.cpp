// SeatControlView: the stick straight to the seat.

#include "hmi_ui/seat_control_view.hpp"

#include <utility>

#include "ui.h"

#include "hmi_rtps_spec.hpp"
#include "hmi_ui/nav_view.hpp"
#include "hmi_ui/overdraw.hpp"
#include "hmi_ui/widget_tree.hpp"

void hmi::ui::SeatControlView::destroy_cb(void *) {
  if (ui_SeatControlScreen != nullptr && lv_screen_active() != ui_SeatControlScreen) {
    ui_SeatControlScreen_screen_destroy();
  }
}

void hmi::ui::SeatControlView::unloaded_cb(lv_event_t *) { lv_async_call(destroy_cb, nullptr); }

void hmi::ui::SeatControlView::back_cb(lv_event_t *e) {
  static_cast<SeatControlView *>(lv_event_get_user_data(e))->returning_ = true;
  _ui_screen_change(&ui_SeatScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_SeatScreen_screen_init);
}

void hmi::ui::SeatControlView::ensure() {
  if (ui_SeatControlScreen != nullptr) {
    return;
  }
  ui_SeatControlScreen_screen_init();
  config_.bind_chrome(ui_DriveBand13, ui_TopBar13, ui_MenuKey13, ui_MenuOverlay13);
  // The seat screen's banner: the link or the MCB lost. Losing either takes the
  // screen home anyway (main's drive_screen_follow_state), with the reason.
  config_.bind_lost_banner(ui_ErrorBanner13);
  // The same calibrated stick the JoystickScreen draws, -100..+100.
  for (lv_obj_t *bar : {ui_SeatControlXBar, ui_SeatControlYBar, ui_SeatControlTwistBar}) {
    lv_bar_set_range(bar, -100, 100);
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
  }
  lv_bar_bind_value(ui_SeatControlXBar, config_.x);
  lv_bar_bind_value(ui_SeatControlYBar, config_.y);
  lv_bar_bind_value(ui_SeatControlTwistBar, config_.twist);
  NavView::claim_clicks(ui_SeatControlBack);
  NavView::focus_ring(ui_SeatControlBack);
  mirror_states(ui_SeatControlBack);
  lv_obj_add_event_cb(ui_SeatControlBack, back_cb, LV_EVENT_CLICKED, this);
  lv_group_add_obj(group_, ui_SeatControlBack);
  lv_obj_add_event_cb(ui_SeatControlScreen, config_.screen_loaded, LV_EVENT_SCREEN_LOADED, nullptr);
  lv_obj_add_event_cb(ui_SeatControlScreen, unloaded_cb, LV_EVENT_SCREEN_UNLOADED, nullptr);
  strip_screen_overdraw(ui_SeatControlScreen);
}

void hmi::ui::SeatControlView::open(Target target) {
  // The MIB takes manual seat control only while idle, not while it drives: the
  // gate's own test, refused here rather than opening a screen that sends nothing.
  if (!config_.seat_ready()) {
    config_.refuse();
    return;
  }
  target_ = target;
  ensure();
  const bool seat = target == Target::SEAT;
  lv_label_set_text(ui_SeatControlTitle, seat ? "Seat" : "Swivel");
  lv_label_set_text(ui_SeatControlTopic, seat ? RAMMP_TOPIC_JOYSTICK_SEAT_XY_TWIST
                                              : RAMMP_TOPIC_JOYSTICK_SWIVEL_XY_TWIST);
  lv_label_set_text(ui_SeatControlHint, seat ? "Move the joystick to move the seat.\n"
                                               "Press the joystick button, or <, to stop."
                                             : "Move the joystick to turn the swivel.\n"
                                               "Press the joystick button, or <, to stop.");
  _ui_screen_change(&ui_SeatControlScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                    &ui_SeatControlScreen_screen_init);
}

void hmi::ui::SeatControlView::arrive(const lv_obj_t *screen) {
  // The back button is the only thing the cursor ever holds: the stick is
  // moving the seat, and its arrows land on a button with no key handler, so
  // they walk nothing. The stick button clicks it, which is "stop".
  config_.nav->use_group(group_, screen);
  lv_group_focus_obj(ui_SeatControlBack);
}

bool hmi::ui::SeatControlView::take_returning() { return std::exchange(returning_, false); }
