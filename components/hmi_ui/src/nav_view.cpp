// NavView: the burger menu, and moving around with the joystick.

#include "hmi_ui/nav_view.hpp"

#include <algorithm>
#include <iterator>
#include <utility>

#include "ui.h"

#include "components/ui_comp_driveband.h"
#include "components/ui_comp_menukey.h"
#include "components/ui_comp_menuoverlay.h"
#include "hmi_ui/actions_view.hpp"
#include "hmi_ui/overdraw.hpp"
#include "hmi_ui/widget_tree.hpp"

namespace {

// The overlay sits over the body; sliding it clear of the screen bottom is the
// closed position. 921 px in 280 ms is the spec's transition.
constexpr int32_t MENU_SHOWN_Y = 195;
constexpr int32_t MENU_HIDDEN_Y = 195 + 921;
constexpr uint32_t MENU_SLIDE_MS = 280;
// p21 "ROW PRESS": the row holds negative this long before anything moves.
constexpr uint32_t ROW_PRESS_MS = 300;
// p21 "HOME BUTTON": a dissolve from any screen back to Drive.
constexpr uint32_t HOME_FADE_MS = 120;

// The child id of each NavDest's row.
constexpr std::array<uint32_t, hmi::ui::NAV_DEST_COUNT> ROW_IDS{
    UI_COMP_MENUOVERLAY_ROW1, UI_COMP_MENUOVERLAY_ROW2, UI_COMP_MENUOVERLAY_ROW3,
    UI_COMP_MENUOVERLAY_ROW4, UI_COMP_MENUOVERLAY_ROW5, UI_COMP_MENUOVERLAY_ROW6,
    UI_COMP_MENUOVERLAY_ROW7, UI_COMP_MENUOVERLAY_ROW8, UI_COMP_MENUOVERLAY_ROW9,
};
// How often the backstop looks for a lost cursor.
constexpr uint32_t BACKSTOP_MS = 500;
// hold-to-repeat feel. LVGL's defaults (400 ms then every 100 ms) are tuned
// for a keyboard and run the settings list far too fast for a joystick you
// steer with; these are the two knobs if it feels wrong on the bench.
constexpr uint32_t LONG_PRESS_MS = 500;
constexpr uint32_t LONG_PRESS_REPEAT_MS = 250;

} // namespace

void hmi::ui::NavView::init(lv_indev_t *indev) {
  indev_ = indev;
  // The fallback group, for the screens whose content nothing focuses: Drive,
  // Update and Boot. It holds nothing, so the stick's LVGL half is idle there
  // while HoldEngine still reads the same latch for the exit hold.
  shared_group_ = lv_group_create();
  // The burger menu's rows. Filled per overlay when the menu opens, because
  // every screen carries its own instance of all of them.
  menu_group_ = lv_group_create();
  lv_indev_set_group(indev_, shared_group_);
  lv_timer_create(backstop_cb, BACKSTOP_MS, this);
  lv_indev_set_long_press_time(indev_, LONG_PRESS_MS);
  lv_indev_set_long_press_repeat_time(indev_, LONG_PRESS_REPEAT_MS);
}

// A backstop for the stick losing its cursor: if its group ever has nothing
// focused while the screen has settled, hand it back to the screen that is
// up, as a fresh arrival would. Reported, because it means some path left the
// group behind and that path wants fixing too.
void hmi::ui::NavView::backstop_cb(lv_timer_t *timer) {
  auto *view = static_cast<NavView *>(lv_timer_get_user_data(timer));
  lv_group_t *g = lv_indev_get_group(view->indev_);
  if (g != nullptr && lv_group_get_focused(g) != nullptr) {
    view->lost_checks_ = 0;
    return;
  }
  // Only screens with the burger key, which always has something to
  // focus (Boot and Update have none), and only when it stays lost for
  // two checks in a row: a screen change or a row press in flight
  // passes through an empty group on its way to SCREEN_LOADED.
  if (view->chrome_of(lv_screen_active()) == nullptr || view->press_timer_ != nullptr ||
      ++view->lost_checks_ < 2) {
    return;
  }
  view->lost_checks_ = 0;
  view->config_.cursor_lost(lv_screen_active());
  view->arrive(lv_screen_active());
}

hmi::ui::NavView::Chrome *hmi::ui::NavView::chrome_of(const lv_obj_t *screen) {
  auto *const found = std::ranges::find_if(
      chrome_, [screen](const Chrome &c) { return c.screen != nullptr && c.screen == screen; });
  return found != chrome_.end() ? found : nullptr;
}

void hmi::ui::NavView::chrome_forget_cb(lv_event_t *e) {
  auto *view = static_cast<NavView *>(lv_event_get_user_data(e));
  const lv_obj_t *key = lv_event_get_target_obj(e);
  std::ranges::replace_if(
      view->chrome_, [key](const Chrome &c) { return c.key == key; }, Chrome{});
}

bool hmi::ui::NavView::locked() const { return lv_subject_get_int(config_.shared->locked) != 0; }

// The joystick's cursor on a button: a second outline in the theme's text
// colour, a gap outside the button's own stroke. Not the theme's blue "focused"
// colour, which all but vanishes on black -- and the spec's rule is that no
// control uses colour to say it is chosen. Themeable, so it follows a day/night
// switch.
//
// Set for FOCUS_KEY as well as FOCUSED: a focus the keypad caused carries both,
// and LVGL ranks FOCUS_KEY above FOCUSED, so the default theme's own FOCUS_KEY
// outline -- two dim blue pixels -- would otherwise win over this one.
void hmi::ui::NavView::ring_style(lv_obj_t *obj, int32_t width, int32_t pad) {
  for (lv_state_t state : {LV_STATE_FOCUSED, LV_STATE_FOCUS_KEY}) {
    const lv_style_selector_t sel =
        static_cast<lv_style_selector_t>(LV_PART_MAIN) | static_cast<lv_style_selector_t>(state);
    if (width > 0) {
      ui_object_set_themeable_style_property(obj, sel, LV_STYLE_OUTLINE_COLOR,
                                             _ui_theme_color_text);
      ui_object_set_themeable_style_property(obj, sel, LV_STYLE_OUTLINE_OPA, _ui_theme_alpha_text);
    }
    lv_obj_set_style_outline_width(obj, width, sel);
    lv_obj_set_style_outline_pad(obj, pad, sel);
  }
}

void hmi::ui::NavView::focus_ring(lv_obj_t *obj) { ring_style(obj, 4, 6); }

// The burger key spans the screen edge to edge, so an outside ring would be
// off-screen and an inside one on the key itself would be painted over by its
// Ground. The ring goes on the Ground, inset -- the Ground sees the key's
// focus through mirror_states -- and the key's own outline is switched off.
void hmi::ui::NavView::key_focus_ring(lv_obj_t *key) {
  ring_style(key, 0, 0);
  lv_obj_t *ground = ui_comp_get_child(key, UI_COMP_MENUKEY_GROUND);
  ring_style(ground, 4, -14);
  // With the menu open the key is CHECKED, which fills its ground with the text
  // colour -- and a ring in the text colour on that is invisible. Focused AND
  // checked, the ring takes the background colour instead. LVGL ranks a style
  // by its state bits, and FOCUSED|CHECKED outranks FOCUSED alone.
  const lv_style_selector_t open_and_focused = static_cast<lv_style_selector_t>(LV_PART_MAIN) |
                                               static_cast<lv_style_selector_t>(LV_STATE_FOCUSED) |
                                               static_cast<lv_style_selector_t>(LV_STATE_CHECKED);
  ui_object_set_themeable_style_property(ground, open_and_focused, LV_STYLE_OUTLINE_COLOR,
                                         _ui_theme_color_background);
  ui_object_set_themeable_style_property(ground, open_and_focused, LV_STYLE_OUTLINE_OPA,
                                         _ui_theme_alpha_background);
  lv_obj_set_style_outline_width(ground, 4, open_and_focused);
  lv_obj_set_style_outline_pad(ground, -14, open_and_focused);
}

// Makes `g` the joystick's group, with `screen`'s burger key appended as its
// last member. Removed and re-added every time rather than once, because the
// list screens rebuild their rows on every visit and the key has to stay after
// them for "down past the last row" to reach it.
void hmi::ui::NavView::use_group(lv_group_t *g, const lv_obj_t *screen) {
  lv_group_set_wrap(g, false);
  if (const Chrome *c = chrome_of(screen)) {
    lv_group_add_obj(g, c->key); // removes it from wherever it was first
  }
  screen_group_ = g;
  lv_indev_set_group(indev_, g);
}

// Down past the end of a list, grid or log: on to the burger key.
void hmi::ui::NavView::to_key() {
  if (const Chrome *c = chrome_of(lv_screen_active())) {
    lv_group_focus_obj(c->key);
  }
}

void hmi::ui::NavView::menu_anim_cb(void *obj, int32_t y) {
  lv_obj_set_y(static_cast<lv_obj_t *>(obj), y);
}

void hmi::ui::NavView::menu_hide_cb(lv_anim_t *a) {
  auto *overlay = static_cast<lv_obj_t *>(a->var);
  lv_obj_set_hidden(overlay, true);
  // A row replayed on arrival (drop_row_) goes back to resting once it is
  // out of sight, ready for the next time this overlay opens.
  for (uint32_t id : ROW_IDS) {
    lv_obj_remove_state(ui_comp_get_child(overlay, id), LV_STATE_CHECKED);
  }
}

void hmi::ui::NavView::menu_slide(lv_obj_t *overlay, int32_t from, int32_t to,
                                  bool hide_after) const {
  lv_anim_delete(overlay, menu_anim_cb);
  // Instant unless UI Settings turns the slide on: straight to where the
  // slide would have ended, hidden if that is where it was going.
  if (lv_subject_get_int(config_.menu_slide) == 0) {
    lv_obj_set_y(overlay, to);
    if (hide_after) {
      lv_anim_t done;
      lv_anim_init(&done);
      lv_anim_set_var(&done, overlay);
      menu_hide_cb(&done);
    }
    return;
  }
  lv_obj_set_y(overlay, from);
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, overlay);
  lv_anim_set_exec_cb(&a, menu_anim_cb);
  lv_anim_set_values(&a, from, to);
  lv_anim_set_duration(&a, MENU_SLIDE_MS);
  lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
  if (hide_after) {
    lv_anim_set_completed_cb(&a, menu_hide_cb);
  }
  lv_anim_start(&a);
}

void hmi::ui::NavView::key_open_look(const lv_obj_t *screen, bool open) {
  if (const Chrome *c = chrome_of(screen)) {
    lv_obj_set_state(c->key, LV_STATE_CHECKED, open);
  }
}

// Closes the menu over the screen that is up and gives the stick back to it,
// on the key the menu was opened from.
void hmi::ui::NavView::close_menu() {
  if (open_ == nullptr) {
    return;
  }
  lv_obj_t *overlay = open_;
  open_ = nullptr;
  if (press_timer_ != nullptr) {
    lv_timer_delete(press_timer_);
    press_timer_ = nullptr;
  }
  key_open_look(lv_screen_active(), false);
  menu_slide(overlay, lv_obj_get_y(overlay), MENU_HIDDEN_Y, true);
  lv_group_remove_all_objs(menu_group_);
  if (screen_group_ != nullptr) {
    use_group(screen_group_, lv_screen_active());
    to_key();
  }
  config_.gate_update();
}

void hmi::ui::NavView::open_menu(lv_obj_t *overlay) {
  if (open_ != nullptr) {
    return;
  }
  open_ = overlay;
  lv_obj_set_hidden(overlay, false);
  menu_slide(overlay, MENU_HIDDEN_Y, MENU_SHOWN_Y, false);
  key_open_look(lv_screen_active(), true);

  // The rows belong to whichever overlay is up, so the group is rebuilt rather
  // than filled once: every screen has its own instance of them. The key
  // goes last, so down from the bottom row reaches it and a press closes.
  lv_group_remove_all_objs(menu_group_);
  // The menu wraps: down from the burger key is the top row again, up from
  // the top row is the key. It is the one list short enough that going round
  // is quicker than going back.
  lv_group_set_wrap(menu_group_, true);
  for (uint32_t id : ROW_IDS) {
    lv_group_add_obj(menu_group_, ui_comp_get_child(overlay, id));
  }
  if (const Chrome *c = chrome_of(lv_screen_active())) {
    lv_group_add_obj(menu_group_, c->key);
  }
  lv_indev_set_group(indev_, menu_group_);
  lv_group_focus_obj(ui_comp_get_child(overlay, ROW_IDS[0]));
  config_.gate_update();
}

void hmi::ui::NavView::home() {
  close_menu();
  if (locked()) {
    _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, HOME_FADE_MS, 0,
                      &ui_LockedScreen_screen_init);
  } else {
    _ui_screen_change(&ui_DriveScreen, LV_SCREEN_LOAD_ANIM_FADE_ON, HOME_FADE_MS, 0,
                      &ui_DriveScreen_screen_init);
  }
}

// Swaps the screen underneath. The overlay that was up belonged to the screen
// being left and goes with it; the destination's own overlay replays the drop
// (drop_row_, in arrive), which is the spec's "the screen
// underneath swaps to the destination, then the panel drops".
void hmi::ui::NavView::go(NavDest dest) {
  const lv_obj_t *const before = lv_screen_active();
  if (open_ != nullptr) {
    lv_obj_set_hidden(open_, true);
    for (uint32_t id : ROW_IDS) {
      lv_obj_remove_state(ui_comp_get_child(open_, id), LV_STATE_CHECKED);
    }
    key_open_look(lv_screen_active(), false);
    lv_group_remove_all_objs(menu_group_);
    open_ = nullptr;
    drop_row_ = std::to_underlying(dest);
  }
  switch (dest) {
  case NavDest::DRIVE:
    // Where driving is: Drive while the chair drives, the Locked screen -- with
    // the hold that asks for it -- while it does not.
    if (locked()) {
      _ui_screen_change(&ui_LockedScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                        &ui_LockedScreen_screen_init);
    } else {
      _ui_screen_change(&ui_DriveScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                        &ui_DriveScreen_screen_init);
    }
    break;
  case NavDest::SEAT:
    _ui_screen_change(&ui_SeatScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_SeatScreen_screen_init);
    break;
  case NavDest::LOG:
    _ui_screen_change(&ui_LogScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0, &ui_LogScreen_screen_init);
    break;
  case NavDest::SKUNK:
  case NavDest::DIAG:
  case NavDest::SETTINGS:
    config_.open_dest(dest);
    break;
  case NavDest::BENCH:
    // The PIN gate, not the motors: passing it is what opens the actuator page.
    _ui_screen_change(&ui_BenchGateScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_BenchGateScreen_screen_init);
    break;
  case NavDest::INTERNET:
    _ui_screen_change(&ui_InternetScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_InternetScreen_screen_init);
    break;
  case NavDest::JOYSTICK:
    _ui_screen_change(&ui_JoystickScreen, LV_SCREEN_LOAD_ANIM_NONE, 0, 0,
                      &ui_JoystickScreen_screen_init);
    break;
  }
  // A row picked on its own screen (UI Settings from UI Settings): LVGL skips
  // a load of the screen already up, so SCREEN_LOADED never comes, and the
  // stick would be left on the menu's group -- emptied above -- with nothing
  // to focus until another screen loaded. Arrive by hand instead.
  // Filled by name, not by position, so reordering the menu cannot shift it.
  std::array<const lv_obj_t *, NAV_DEST_COUNT> dest_screens{};
  dest_screens[std::to_underlying(NavDest::DRIVE)] = locked() ? ui_LockedScreen : ui_DriveScreen;
  dest_screens[std::to_underlying(NavDest::SEAT)] = ui_SeatScreen;
  dest_screens[std::to_underlying(NavDest::BENCH)] = ui_BenchGateScreen;
  dest_screens[std::to_underlying(NavDest::DIAG)] = ui_DiagnosticsScreen;
  dest_screens[std::to_underlying(NavDest::INTERNET)] = ui_InternetScreen;
  dest_screens[std::to_underlying(NavDest::JOYSTICK)] = ui_JoystickScreen;
  dest_screens[std::to_underlying(NavDest::LOG)] = ui_LogScreen;
  dest_screens[std::to_underlying(NavDest::SKUNK)] = ui_SkunkWorksScreen;
  dest_screens[std::to_underlying(NavDest::SETTINGS)] = ui_SettingsScreen;
  if (dest_screens[std::to_underlying(dest)] == before && lv_screen_active() == before) {
    arrive(before);
  }
  config_.gate_update();
}

void hmi::ui::NavView::press_done_cb(lv_timer_t *t) {
  const auto *row = static_cast<const Row *>(lv_timer_get_user_data(t));
  row->view->press_timer_ = nullptr; // repeat count 1: LVGL deletes it after this
  row->view->go(row->dest);
}

// A row picked, by touch or by the stick button: it turns negative and holds
// ROW_PRESS_MS, then the screen underneath changes.
void hmi::ui::NavView::row_cb(lv_event_t *e) {
  auto *row = static_cast<Row *>(lv_event_get_user_data(e));
  NavView &view = *row->view;
  if (view.press_timer_ != nullptr) {
    return; // one pick at a time
  }
  // Seat Functions needs the MCB, as the old seat page did: refused on the
  // spot rather than opening a screen whose every button would be refused in
  // turn.
  if (row->dest == NavDest::SEAT && !view.config_.mcb_ready()) {
    // Refused where it was picked: the menu stays up, the row stays greyed,
    // and the reason is waiting on the banner underneath once it closes.
    view.config_.refuse_seat();
    return;
  }
  // Drive the same way, while there is a drive to ask for: driving already,
  // the row only goes back to the Drive screen.
  if (row->dest == NavDest::DRIVE && view.locked() && !view.config_.mcb_ready()) {
    view.config_.refuse_drive();
    return;
  }
  lv_obj_add_state(lv_event_get_target_obj(e), LV_STATE_CHECKED);
  view.press_timer_ = lv_timer_create(press_done_cb, ROW_PRESS_MS, row);
  lv_timer_set_repeat_count(view.press_timer_, 1);
}

// The key toggles.
void hmi::ui::NavView::key_cb(lv_event_t *e) {
  auto *view = static_cast<NavView *>(lv_event_get_user_data(e));
  const Chrome *c = view->chrome_of(lv_obj_get_screen(lv_event_get_current_target_obj(e)));
  if (c == nullptr) {
    return;
  }
  if (view->open_ == c->overlay) {
    view->close_menu();
    return;
  }
  if (!view->config_.key_waits_for_mib()) {
    view->open_menu(c->overlay);
  }
}

// The stick on a menu row. The keypad indev hands arrows to the focused object
// rather than moving the group, so the walk is done here. Right is "go", like
// the chevron says; left closes, like the key.
void hmi::ui::NavView::row_key_cb(lv_event_t *e) {
  lv_obj_t *row = lv_event_get_target_obj(e);
  switch (lv_event_get_key(e)) {
  case LV_KEY_UP:
    lv_group_focus_prev(lv_obj_get_group(row));
    return;
  case LV_KEY_DOWN:
    lv_group_focus_next(lv_obj_get_group(row));
    return;
  case LV_KEY_RIGHT:
    lv_obj_send_event(row, LV_EVENT_CLICKED, nullptr);
    return;
  case LV_KEY_LEFT:
  case LV_KEY_ESC:
    static_cast<NavView *>(lv_event_get_user_data(e))->close_menu();
    return;
  default:
    return;
  }
}

// The stick on the burger key. It is always last in its group: up goes back
// to whatever is above; down goes on only in the open menu, which wraps round
// to its top row (a screen's own group does not wrap, so there it stays put).
void hmi::ui::NavView::key_key_cb(lv_event_t *e) {
  const uint32_t key = lv_event_get_key(e);
  lv_group_t *g = lv_obj_get_group(lv_event_get_target_obj(e));
  if (key == LV_KEY_UP || key == LV_KEY_LEFT) {
    lv_group_focus_prev(g);
  } else if (key == LV_KEY_DOWN || key == LV_KEY_RIGHT) {
    lv_group_focus_next(g);
  }
}

// A plain button in a screen's group (Calibrate): down to the
// next member -- in practice, the key.
void hmi::ui::NavView::button_key_cb(lv_event_t *e) {
  const uint32_t key = lv_event_get_key(e);
  lv_group_t *g = lv_obj_get_group(lv_event_get_target_obj(e));
  if (key == LV_KEY_DOWN || key == LV_KEY_RIGHT) {
    lv_group_focus_next(g);
  } else if (key == LV_KEY_UP || key == LV_KEY_LEFT) {
    lv_group_focus_prev(g);
  }
}

// A button that sits in a screen's focus group: ringed when the cursor is on
// it, inverted when pressed, and walkable with the stick.
void hmi::ui::NavView::focusable_button(lv_obj_t *button) {
  focus_ring(button);
  mirror_states(button);
  lv_obj_add_event_cb(button, button_key_cb, LV_EVENT_KEY, nullptr);
}

void hmi::ui::NavView::band_cb(lv_event_t *e) {
  auto *view = static_cast<NavView *>(lv_event_get_user_data(e));
  if (!view->config_.home_refused()) {
    view->home();
  }
}

// Only the outermost object of a composite stays clickable, so the whole of it
// is the hit target rather than whichever child happens to be under the finger.
//
// All the way down, not one level: LVGL hit-tests the DEEPEST clickable object
// under the point, and lv_obj_create() makes every container clickable. The
// burger key is a Ground holding three Bars, and the three bars are what a
// finger actually lands on -- clearing only Ground left the key dead in the
// middle, which is the whole of it anyone aims at.
void hmi::ui::NavView::clear_clickable(lv_obj_t *obj) {
  for (uint32_t i = 0; i < lv_obj_get_child_count(obj); i++) {
    lv_obj_t *child = lv_obj_get_child(obj, static_cast<int32_t>(i));
    lv_obj_set_clickable(child, false);
    clear_clickable(child);
  }
}

void hmi::ui::NavView::claim_clicks(lv_obj_t *obj) {
  clear_click_focusable_recursive(obj);
  clear_clickable(obj);
  lv_obj_set_clickable(obj, true);
}

// One screen's chrome. `band` is the DriveBand whose DRIVE cell goes home.
void hmi::ui::NavView::attach_chrome(lv_obj_t *key, lv_obj_t *overlay, lv_obj_t *band) {
  lv_obj_t *screen = lv_obj_get_screen(key);
  // This screen's slot if it had one (a screen rebuilt on demand), else the
  // first free one.
  auto *const slot = std::ranges::find_if(
      chrome_, [screen](const Chrome &c) { return c.screen == nullptr || c.screen == screen; });
  if (slot != chrome_.end()) {
    *slot = {screen, key, overlay};
  }
  lv_obj_add_event_cb(key, chrome_forget_cb, LV_EVENT_DELETE, this);

  keep_overlay_fill(overlay);
  claim_clicks(key);
  mirror_states(key);
  // Not on the Drive screen: there the key is the only thing that ever holds
  // focus, and a ring round it for as long as someone drives is noise.
  if (screen != ui_DriveScreen) {
    key_focus_ring(key);
  } else {
    ring_style(key, 0, 0); // not even the theme's
  }
  lv_obj_add_event_cb(key, key_cb, LV_EVENT_CLICKED, this);
  lv_obj_add_event_cb(key, key_key_cb, LV_EVENT_KEY, nullptr);

  for (size_t i = 0; i < NAV_DEST_COUNT; i++) {
    rows_[i] = {this, static_cast<NavDest>(i)};
    lv_obj_t *row = ui_comp_get_child(overlay, ROW_IDS[i]);
    claim_clicks(row);
    // Exported in its focused preview state; the group is left as the only
    // writer of LV_STATE_FOCUSED, and the mirror carries it to the labels.
    set_focused_recursive(row, false);
    mirror_states(row);
    ring_style(row, 0, 0); // the row's negative is its cursor; no outline
    lv_obj_add_event_cb(row, row_cb, LV_EVENT_CLICKED, &rows_[i]);
    lv_obj_add_event_cb(row, row_key_cb, LV_EVENT_KEY, this);
  }
  // Drive and Seat Functions grey while the MCB could not act on them, the same
  // test and the same look as the MCB tiles on Skunk Works -- still walkable,
  // so the cursor never sticks on one, and refused by row_cb if picked.
  for (NavDest gated : {NavDest::DRIVE, NavDest::SEAT}) {
    lv_obj_t *row = ui_comp_get_child(overlay, ROW_IDS[std::to_underlying(gated)]);
    lv_obj_set_style_opa(row, LV_OPA_40, ActionsView::UNAVAILABLE_STYLE);
    for (lv_subject_t *subject :
         {config_.estop, config_.shared->rtps_link, config_.shared->mib_state}) {
      lv_subject_add_observer_obj(subject, config_.ready_observer, row, nullptr);
    }
  }

  if (band != nullptr) {
    claim_clicks(ui_comp_get_child(band, UI_COMP_DRIVEBAND_DRIVECELL));
    lv_obj_add_event_cb(ui_comp_get_child(band, UI_COMP_DRIVEBAND_DRIVECELL), band_cb,
                        LV_EVENT_CLICKED, this);
  }
}

// Replays the row press on the destination's own overlay: shown where the old
// one was, the picked row negative, then slid away over the new screen.
void hmi::ui::NavView::drop_menu(const lv_obj_t *screen) {
  const int row = drop_row_;
  drop_row_ = -1;
  const Chrome *c = chrome_of(screen);
  if (row < 0 || c == nullptr) {
    return;
  }
  lv_obj_set_hidden(c->overlay, false);
  lv_obj_add_state(ui_comp_get_child(c->overlay, ROW_IDS[static_cast<size_t>(row)]),
                   LV_STATE_CHECKED);
  menu_slide(c->overlay, MENU_SHOWN_Y, MENU_HIDDEN_Y, true);
}

void hmi::ui::NavView::open_menu_here() {
  if (const Chrome *c = chrome_of(lv_screen_active())) {
    open_menu(c->overlay);
  }
}

void hmi::ui::NavView::arrive(const lv_obj_t *screen) {
  // The overlay that was up belonged to the screen being left. It was closed on
  // the way out, but a screen reached any other way (the unlock timer, a
  // completed hold) has to leave the menu behind too.
  open_ = nullptr;
  config_.enter_screen(screen);
  drop_menu(screen);
  // The burger key on Drive asked the MIB to stop, and it has: the menu the
  // key was pressed for, over the Locked screen that came up.
  if (menu_on_arrival_) {
    menu_on_arrival_ = false;
    if (const Chrome *c = chrome_of(screen)) {
      open_menu(c->overlay);
    }
  }
  config_.gate_update();
  config_.arrived(screen);
}

const char *hmi::ui::NavView::screen_name(const lv_obj_t *screen) {
  struct Named {
    lv_obj_t *const *obj;
    const char *name;
  };
  static const Named kScreens[] = {
      {&ui_BootScreen, "BootScreen"},
      {&ui_LockedScreen, "LockedScreen"},
      {&ui_DriveScreen, "DriveScreen"},
      {&ui_SeatScreen, "SeatScreen"},
      {&ui_JoystickScreen, "JoystickScreen"},
      {&ui_BenchGateScreen, "BenchGateScreen"},
      {&ui_BenchMotorsScreen, "BenchMotorsScreen"},
      {&ui_LogScreen, "LogScreen"},
      {&ui_InternetScreen, "InternetScreen"},
      {&ui_UpdateScreen, "UpdateScreen"},
      {&ui_SettingsScreen, "SettingsScreen"},
      {&ui_SkunkWorksScreen, "SkunkWorksScreen"},
      {&ui_DiagnosticsScreen, "DiagnosticsScreen"},
      {&ui_SeatControlScreen, "SeatControlScreen"},
  };
  const Named *const found = std::find_if(std::begin(kScreens), std::end(kScreens),
                                          [screen](const Named &e) { return *e.obj == screen; });
  return found != std::end(kScreens) ? found->name : "?";
}
