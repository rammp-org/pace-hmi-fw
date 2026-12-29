#pragma once
// What the views need from navigation.

#include "lvgl.h"

#include "hmi_ui/fn.hpp"

namespace hmi::ui {

/// Navigation's calls for the views; main fills one table. All UI task.
struct NavPort {
  Fn<void()> to_key;                                             ///< focus the burger key
  Fn<void(lv_group_t *group, const lv_obj_t *screen)> use_group; ///< hand the joystick a group
  void (*focus_ring)(lv_obj_t *obj);                             ///< the cursor's ring on a button
};

} // namespace hmi::ui
