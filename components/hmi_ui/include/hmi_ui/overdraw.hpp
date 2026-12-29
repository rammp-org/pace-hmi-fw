#pragma once
// Overdraw: SquareLine gives every container an opaque background; these clear the fills
// nobody can see (src/overdraw.cpp has the rule).

#include <cstdint>

#include "lvgl.h"

namespace hmi::ui {

/// Marks an object that covers what is behind it. LVGL leaves the USER flags for exactly
/// this; nothing in the export uses them.
/// LVGL 9.6 deprecates lv_obj_set_flag/has_flag but has no setter for USER flags yet:
/// both still work, and with LV_USE_LOG off their deprecation notice compiles away.
inline constexpr lv_obj_flag_t OVERLAY_FLAG = LV_OBJ_FLAG_USER_1;

/// @brief Keeps `obj` out of the overdraw pass, and opaque whatever the theme says.
/// @param obj a banner, a menu or another panel drawn over its siblings
/// UI task (app_main at boot, a screen's *_ensure).
void keep_overlay_fill(lv_obj_t *obj);

/// @brief Clears the redundant background fills under one screen; the screen keeps its own.
/// @param screen The screen.
/// @return How many fills it cleared.
/// UI task (app_main at boot, a screen's *_ensure, the theme switch).
uint32_t strip_screen_overdraw(const lv_obj_t *screen);

/// @brief strip_screen_overdraw over every screen ui_init built; screens built on demand that
/// do not exist now are skipped.
/// @return How many fills it cleared.
/// UI task (app_main at boot, the theme switch).
uint32_t strip_all_overdraw();

} // namespace hmi::ui
