#pragma once
// The SkunkWorksScreen: a grid of one-press actions.

#include <cstdint>

#include "lvgl.h"

#include "hmi_ui/nav_port.hpp"

namespace hmi::ui {

/// One tile per action main lists (actions_spec.h): a title, a subtitle, and what it needs of
/// the MIB. The stick walks the tiles as the grid the flex panel wraps them into; the stick
/// button (or a tap) runs the focused one.
///
/// A tile that needs the MIB greys out (UNAVAILABLE) while the MIB could not act on it, so it
/// says nothing would happen before anyone presses it - and the local actions stay reachable,
/// which a full-screen banner would not allow. The tiles exist only while the screen is up.
class ActionsView {
public:
  static constexpr int TILES_MAX = 8;
  /// A tile the MIB could not act on right now. Not LV_STATE_DISABLED: LVGL drops every input
  /// event aimed at a disabled object, LV_EVENT_KEY included, so the cursor landing on a
  /// greyed tile could never leave it again. A user state greys it and leaves it walkable.
  static constexpr lv_state_t UNAVAILABLE = LV_STATE_USER_2;
  static constexpr lv_style_selector_t UNAVAILABLE_STYLE =
      static_cast<lv_style_selector_t>(LV_PART_MAIN) |
      static_cast<lv_style_selector_t>(UNAVAILABLE);

  struct Tile {
    const char *title;
    const char *subtitle;
    /// Binds what greys the tile (sets UNAVAILABLE on it); null for one that is always live.
    void (*bind_needs)(lv_obj_t *tile);
    void (*run)(); ///< what a press does. UI task (a click)
  };

  struct Config {
    const NavPort *nav;
    const Tile *tiles;       ///< in the order they are drawn
    int count;               ///< at most TILES_MAX
    void (*screen_ensure)(); ///< builds the screen if it is not up
    void (*refuse)();        ///< the refusal cue for a greyed tile
  };

  constexpr explicit ActionsView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Creates the tiles' group, which outlives the screen.
  /// app_main, before lv_task starts.
  void init();
  /// @brief Builds the tiles and shows the screen.
  /// UI task (a menu pick).
  void open();
  /// @brief The screen's arrival: the joystick on the first tile.
  /// @param screen the screen being shown
  /// UI task.
  void arrive(const lv_obj_t *screen);
  /// @brief Deletes the tiles (their observers and events go with them).
  /// UI task (the screen's unload).
  void clear();

private:
  void focus(int index);
  static void click_cb(lv_event_t *e);
  static void key_cb(lv_event_t *e);

  Config config_;
  lv_obj_t *buttons_[TILES_MAX]{};
  int button_count_ = 0; // tiles on screen; 0 while it is not up
  int cursor_ = 0;       // which tile the joystick is on
  int cols_ = 1;         // tiles per row, measured once they are laid out
  lv_group_t *group_ = nullptr;
};

} // namespace hmi::ui
