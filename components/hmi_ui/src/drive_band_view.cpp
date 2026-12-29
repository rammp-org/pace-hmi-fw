// DriveBandView: the Drive screen's speed readout and drive-profile buttons.

#include "hmi_ui/drive_band_view.hpp"

#include "ui.h"

#include "hmi_format/speed.hpp"
#include "hmi_rtps_spec.hpp"
#include "hmi_ui/widget_tree.hpp"

static_assert(hmi::format::MPH_PER_MPS == rammp::kMphPerMps &&
                  hmi::format::SPEED_MAX_TENTHS == rammp::kSpeedMaxTenths,
              "hmi_format's speed constants must match the shared spec's");

void hmi::ui::DriveBandView::click_cb(lv_event_t *e) {
  const auto *button = static_cast<const Button *>(lv_event_get_user_data(e));
  // Ask, do not assume: the profile subject is what the MIB reports, and it is fed
  // from MibStatus.active_profile. Setting it here would highlight a button the chair
  // may refuse, which is the one thing these three must not do.
  button->view->config_.store_profile(button->profile);
  button->view->config_.profile_clicked();
}

// Highlights the button whose mode the MIB reports: CHECKED, which the design
// draws as the negative of the resting button (spec: Button states), themed
// both ways. All three are drawn at rest, so nothing is lit until the MIB says.
void hmi::ui::DriveBandView::button_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *mine = static_cast<const Button *>(lv_observer_get_user_data(observer));
  const bool selected =
      static_cast<rammp::DriveProfile>(lv_subject_get_int(subject)) == mine->profile;
  lv_obj_set_state(lv_observer_get_target_obj(observer), LV_STATE_CHECKED, selected);
}

void hmi::ui::DriveBandView::bind_button(lv_obj_t *button, Button *data) {
  if (button == nullptr) {
    return;
  }
  lv_obj_add_event_cb(button, click_cb, LV_EVENT_CLICKED, data);
  // The label takes the inverted colour with the button (pressed and checked).
  mirror_states(button);
  lv_subject_add_observer_obj(&profile_, button_observer, button, data);
}

// Mirrors what the MIB reports out to the ADC task, which cannot take the LVGL lock,
// so the next DriveCommand carries the profile the chair actually took. It does not
// publish: the subject is fed from MibStatus now, and republishing on every sample
// would put a DriveCommand on the wire twice a second.
void hmi::ui::DriveBandView::store_observer(lv_observer_t *observer, lv_subject_t *subject) {
  static_cast<const DriveBandView *>(lv_observer_get_user_data(observer))
      ->config_.store_profile(static_cast<rammp::DriveProfile>(lv_subject_get_int(subject)));
}

// The speed reaches the subject as tenths; the label wants "N.N".
void hmi::ui::DriveBandView::speed_observer(lv_observer_t *observer, lv_subject_t *subject) {
  char text[16];
  hmi::format::speed_text(lv_subject_get_int(subject), text);
  lv_label_set_text(lv_observer_get_target_obj(observer), text);
}

void hmi::ui::DriveBandView::set_profile(rammp::DriveProfile profile) {
  lv_subject_set_int(&profile_, static_cast<int32_t>(profile));
}

void hmi::ui::DriveBandView::bind() {
  lv_subject_add_observer_obj(&speed_tenths_, speed_observer, ui_SpeedValue, nullptr);
  lv_subject_init_int(&profile_, static_cast<int32_t>(rammp::DriveProfile::NORMAL));
  buttons_ = {Button{this, rammp::DriveProfile::HIGH}, Button{this, rammp::DriveProfile::NORMAL},
              Button{this, rammp::DriveProfile::LOW}};
  bind_button(ui_ModeManual, &buttons_[0]);
  bind_button(ui_ModeAssist, &buttons_[1]);
  bind_button(ui_ModeAuto, &buttons_[2]);
  lv_subject_add_observer(&profile_, store_observer, this);
}
