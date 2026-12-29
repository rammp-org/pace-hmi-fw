#pragma once
// The burger menu, and moving around with the joystick.
//
// Spec V2 gives every screen but BootScreen the same chrome: a TopBar across
// the top, a DriveBand under it, a MenuKey in the bottom 162 px, and a
// MenuOverlay that exactly covers the 720x921 body between them and starts
// hidden. Tapping the key slides the overlay up over the body; the TopBar, the
// band and the key itself do not move, which is what the spec means by
// "sticky".
//
// The joystick reaches all of it. Every screen's focus group ends with that
// screen's burger key: push down past the last row (or key, or log line) and
// the key is focused; push up from it and you are back where you were. The
// stick button presses whatever is focused -- a row, a button, the key. In the
// open menu, up and down walk the rows, and left (or the key) closes it.
//
// The Drive screen is the exception, because there the stick drives: nothing
// on it takes focus but its key, which has no focus ring, so a short press of
// the stick button opens the menu and a hold still stops the chair. The button
// selects on RELEASE, and only for a press shorter than a hold's grace, so a
// hold never also clicks.
//
// What the cursor looks like: rows (menu, settings, diagnostics) go negative,
// the spec's own "selected"; buttons get a ring in the theme's focus colour,
// because on a button the negative already means pressed -- a drive mode
// filled is the one selected, and the key filled white is "menu open".

#include <array>
#include <cstddef>
#include <cstdint>

#include "lvgl.h"

#include "hmi_ui/shared_subjects.hpp"

namespace hmi::ui {

/// The menu's destinations, in the order MenuOverlay draws them. Adding a row in SquareLine means
/// a line here, one in NavView::ROW_IDS and a case in NavView::go -- the row order is the menu
/// order, nothing else encodes it.
enum class NavDest : uint8_t {
  DRIVE, ///< "Drive": the Drive screen, or Locked (where it is asked for)
  SEAT,  ///< "Seat Functions"
  // The rest alphabetically.
  BENCH,    ///< "Bench", behind the PIN gate
  DIAG,     ///< "Diagnostics"
  INTERNET, ///< "Internet Settings": Ethernet or WiFi, and which network
  JOYSTICK, ///< "Joystick", the test screen with CALIBRATE on it
  LOG,      ///< "Log"
  SKUNK,    ///< "Skunk Works"
  SETTINGS, ///< "UI Settings"
};
inline constexpr size_t NAV_DEST_COUNT = 9;

/// One instance. Every call is on the UI task with lvgl_mutex held, or in app_main before
/// lv_task starts.
class NavView {
public:
  struct Config {
    const SharedSubjects *shared;
    lv_subject_t *estop;      ///< int: EStopCause; with the link and state, it greys two rows
    lv_subject_t *menu_slide; ///< int: 0 = the menu appears at once, 1 = it slides
    void (*gate_update)();    ///< the menu or the screen changed: may the stick drive now?
    bool (*mcb_ready)();      ///< the MIB would take a request to drive, or for the seat
    lv_observer_cb_t ready_observer; ///< greys its target while mcb_ready() is false
    void (*refuse_seat)();           ///< Seat Functions picked with the MCB not ready
    void (*refuse_drive)();          ///< Drive picked with the MCB not ready
    /// The burger key, with the menu shut. True when the MIB has to be asked to stop first: the
    /// menu stays shut and main opens it once the MIB has.
    bool (*key_waits_for_mib)();
    bool (*home_refused)();          ///< DRIVE in the band: true when it may not leave the screen
    void (*open_dest)(NavDest dest); ///< opens a screen built on demand
    /// Hands the joystick to the screen being shown and puts the cursor at its top. Called on
    /// load; closing the menu restores the group without this reset.
    void (*enter_screen)(const lv_obj_t *screen);
    void (*arrived)(const lv_obj_t *screen);     ///< the screen is up and has the stick
    void (*cursor_lost)(const lv_obj_t *screen); ///< the backstop is about to re-enter it
  };

  constexpr explicit NavView(const Config &config) noexcept
      : config_(config) {}

  /// @brief Takes the joystick's indev, and makes the groups the menu owns and the backstop
  ///        that gives a lost cursor back.
  /// app_main, before lv_task starts.
  void init(lv_indev_t *indev);
  /// The group for screens with at most a button or two of their own; whoever enters one of
  /// them refills it.
  [[nodiscard]] lv_group_t *shared_group() const { return shared_group_; }

  /// @brief Wires one screen's chrome.
  /// @param key its burger key
  /// @param overlay its menu
  /// @param band the DriveBand whose DRIVE cell goes home; may be null
  void attach_chrome(lv_obj_t *key, lv_obj_t *overlay, lv_obj_t *band);

  /// The joystick's cursor on a button: a ring round it.
  static void focus_ring(lv_obj_t *obj);
  /// Only the outermost object of a composite stays clickable, so the whole of it
  /// is the hit target rather than whichever child happens to be under the finger.
  static void claim_clicks(lv_obj_t *obj);
  /// A button that sits in a screen's focus group: ringed when the cursor is on
  /// it, inverted when pressed, and walkable with the stick.
  static void focusable_button(lv_obj_t *button);

  /// Makes `g` the joystick's group, with `screen`'s burger key appended as its last member.
  void use_group(lv_group_t *g, const lv_obj_t *screen);
  /// Down past the end of a list, grid or log: on to the burger key.
  void to_key();

  [[nodiscard]] bool menu_is_open() const { return open_ != nullptr; }
  /// Opens the menu of the screen that is up, if it has one.
  void open_menu_here();
  /// Whether the next screen to load opens its menu.
  void open_menu_on_arrival(bool open) { menu_on_arrival_ = open; }
  /// Where DRIVE in the band goes: the Drive screen while the chair is driving,
  /// the Locked screen -- where holding the stick button asks for it -- while it is not. Either
  /// way it is where the chair's state is, which is what "home" has to mean.
  void home();
  /// Everything that happens when a screen comes up: on SCREEN_LOADED, or by
  /// hand when the destination was already the screen up.
  void arrive(const lv_obj_t *screen);
  /// A screen's name; "?" for one that is not listed.
  [[nodiscard]] static const char *screen_name(const lv_obj_t *screen);

private:
  struct Chrome {
    lv_obj_t *screen;
    lv_obj_t *key;
    lv_obj_t *overlay;
  };
  struct Row { // a row's callback data, the same for every overlay
    NavView *view;
    NavDest dest;
  };

  [[nodiscard]] Chrome *chrome_of(const lv_obj_t *screen);
  [[nodiscard]] bool locked() const;
  void menu_slide(lv_obj_t *overlay, int32_t from, int32_t to, bool hide_after) const;
  void key_open_look(const lv_obj_t *screen, bool open);
  void close_menu();
  void open_menu(lv_obj_t *overlay);
  void go(NavDest dest);
  void drop_menu(const lv_obj_t *screen);
  static void ring_style(lv_obj_t *obj, int32_t width, int32_t pad);
  static void key_focus_ring(lv_obj_t *key);
  static void clear_clickable(lv_obj_t *obj);
  static void chrome_forget_cb(lv_event_t *e);
  static void menu_anim_cb(void *obj, int32_t y);
  static void menu_hide_cb(lv_anim_t *a);
  static void press_done_cb(lv_timer_t *t);
  static void row_cb(lv_event_t *e);
  static void key_cb(lv_event_t *e);
  static void row_key_cb(lv_event_t *e);
  static void key_key_cb(lv_event_t *e);
  static void button_key_cb(lv_event_t *e);
  static void band_cb(lv_event_t *e);
  static void backstop_cb(lv_timer_t *timer);

  Config config_;
  // Each screen's key and overlay, filled in as attach_chrome wires them, so
  // "the burger key on the screen that is up" is one lookup. The screens built on
  // demand come and go, so an entry is emptied when its key is deleted.
  std::array<Chrome, 16> chrome_{};
  std::array<Row, NAV_DEST_COUNT> rows_{};
  lv_indev_t *indev_ = nullptr;
  lv_group_t *shared_group_ = nullptr;
  lv_group_t *menu_group_ = nullptr;   // the open menu's rows
  lv_group_t *screen_group_ = nullptr; // the screen underneath's, to hand back on close
  lv_obj_t *open_ = nullptr;           // the overlay while it is up
  bool menu_on_arrival_ = false;
  // A row picked and holding negative, waiting out ROW_PRESS_MS; and the row whose
  // press the destination's own overlay replays on arrival, sliding away.
  lv_timer_t *press_timer_ = nullptr;
  int drop_row_ = -1;
  int lost_checks_ = 0; // backstop checks in a row with nothing focused
};

} // namespace hmi::ui
