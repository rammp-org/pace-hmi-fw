// LockView: the padlock and its ring.

#include "hmi_ui/lock_view.hpp"

#include "hmi_ui/hold_gesture.hpp"
#include "ui.h"

namespace {
constexpr int32_t SHACKLE_RISE_PX = 30; // spec 01b: 103 px -> 133 px, bottom fixed
constexpr uint32_t RING_SPIN_MS = 900;  // one turn of the waiting arc
constexpr int32_t RING_WAIT_ARC = 25;   // how much of the ring goes round
constexpr int32_t RING_REST_DEG = 270;  // where the ring starts
} // namespace

void hmi::ui::LockView::spin_cb(void *ring, int32_t angle) {
  lv_arc_set_rotation(static_cast<lv_obj_t *>(ring), angle);
}

void hmi::ui::LockView::init() {
  // Where the shackle sits at rest, so the 01b rise can be undone exactly.
  lv_obj_update_layout(ui_Shackle);
  shackle_rest_y_ = lv_obj_get_y(ui_Shackle);
  shackle_rest_h_ = lv_obj_get_height(ui_Shackle);
  lv_arc_set_range(ui_LockRing, 0, HOLD_MAX);
  lv_obj_set_clickable(ui_LockRing, false);
}

void hmi::ui::LockView::rest() {
  waiting_ = false;
  lv_anim_delete(ui_LockRing, spin_cb);
  lv_arc_set_rotation(ui_LockRing, RING_REST_DEG);
  lv_arc_set_value(ui_LockRing, 0);
  lv_obj_set_y(ui_Shackle, shackle_rest_y_);
  lv_obj_set_height(ui_Shackle, shackle_rest_h_);
}

void hmi::ui::LockView::wait() {
  waiting_ = true;
  lv_arc_set_value(ui_LockRing, RING_WAIT_ARC);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, ui_LockRing);
  lv_anim_set_exec_cb(&a, spin_cb);
  lv_anim_set_values(&a, RING_REST_DEG, RING_REST_DEG + 360);
  lv_anim_set_duration(&a, RING_SPIN_MS);
  lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
  lv_anim_start(&a);
}

void hmi::ui::LockView::open() {
  waiting_ = false;
  lv_anim_delete(ui_LockRing, spin_cb);
  lv_arc_set_rotation(ui_LockRing, RING_REST_DEG);
  lv_arc_set_value(ui_LockRing, HOLD_MAX);
  lv_obj_set_y(ui_Shackle, shackle_rest_y_ - SHACKLE_RISE_PX);
  lv_obj_set_height(ui_Shackle, shackle_rest_h_ + SHACKLE_RISE_PX);
}

// While nothing else is showing, the ring follows the hold (stick or button:
// only the one "Start driving" picks ever fills).
void hmi::ui::LockView::hold_observer(lv_observer_t *observer, lv_subject_t *subject) {
  const auto *view = static_cast<const LockView *>(lv_observer_get_user_data(observer));
  if (!view->waiting_ && lv_subject_get_int(view->config_.locked) != 0) {
    lv_arc_set_value(ui_LockRing, lv_subject_get_int(subject));
  }
}

void hmi::ui::LockView::bind_hold(lv_subject_t *progress) {
  lv_subject_add_observer_obj(progress, hold_observer, ui_LockRing, this);
}
