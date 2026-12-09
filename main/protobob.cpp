// ProtoBOB screen: see protobob.hpp.
#include "protobob.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <utility>
#include <vector>

#include "protobob_fonts/protobob_fonts.h"
#include "ui.h"

namespace protobob {
namespace {

/////////////////////////////////////////////////////////////////////////////
// Seat geometry
//
// The seat map draws, and checks targets against, the seat firmware's own route region:
// STEM_V3/main/operable_region.hpp kVisibility Rev E (2026-12-07: the clearance region, the
// whole reach with 25-40 mm from every crash point, shrunk 2 mm), copied verbatim. Its frame
// is the M3 analysis frame (mm, origin M1); the wire's is the STEM console's: mm from the
// seat's CAD home, M3 at (66, 208.5). The MIB checks every target again; this copy only keeps
// the screen from offering one the seat would refuse.
/////////////////////////////////////////////////////////////////////////////

struct Point {
  float x;
  float y;
};
constexpr Point kRegion[] = {
    {-38.4f, 368.3f}, {-39.0f, 423.8f}, {-37.0f, 427.2f}, {-35.0f, 460.4f}, {-27.0f, 494.2f}, {-13.0f, 524.4f},
    {1.8f, 543.0f}, {25.8f, 559.0f}, {51.7f, 567.0f}, {86.4f, 569.0f}, {97.8f, 566.9f}, {101.0f, 560.3f},
    {106.6f, 556.2f}, {152.8f, 544.8f}, {190.3f, 531.3f}, {220.4f, 516.9f}, {243.2f, 504.4f}, {246.9f, 500.4f},
    {268.9f, 458.3f}, {285.0f, 406.3f}, {287.0f, 379.2f}, {289.0f, 375.8f}, {287.0f, 321.8f}, {279.7f, 291.0f},
    {247.2f, 287.0f}, {208.5f, 274.7f}, {178.1f, 260.5f}, {140.1f, 234.8f}, {109.2f, 246.8f}, {88.2f, 251.0f},
    {51.8f, 251.0f}, {39.1f, 248.9f}, {5.5f, 237.1f}, {-18.6f, 246.8f}, {-23.0f, 253.8f}, {-33.0f, 307.8f},
};
static_assert(std::size(kRegion) == 36, "operable_region.hpp kVisibility (Rev E) point count");
constexpr Point kCadHome{66.0f, 208.5f}; // the console's x_rel / y_rel origin (plate (66, 360))
// The seat's HOME (StemController::Config::home, M3 (120, 290)), in the wire's frame. Since Rev E
// the CAD home itself is outside the region: presets and taps are pulled in toward this instead.
constexpr Mm kSeatHome{120.0f - kCadHome.x, 290.0f - kCadHome.y};
// The reference box, drawn dashed as the chair console does (2026-12-08): the old seat window
// (Rev D), HOME +/-100 mm, -74 / +152 mm; M3 x 20..220, y 216..442. Reference only: targets are
// checked against kRegion, not this.
constexpr Point kRefBoxLo{20.0f - kCadHome.x, 216.0f - kCadHome.y};
constexpr Point kRefBoxHi{220.0f - kCadHome.x, 442.0f - kCadHome.y};

bool inside_m3(float x, float y) {
  bool in = false;
  for (size_t i = 0, j = std::size(kRegion) - 1; i < std::size(kRegion); j = i++) {
    const Point &a = kRegion[i];
    const Point &b = kRegion[j];
    if ((a.y > y) != (b.y > y) && x < (b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x) {
      in = !in;
    }
  }
  return in;
}

} // namespace

bool seat_point_ok(Mm p) { return inside_m3(p.x + kCadHome.x, p.y + kCadHome.y); }

// As the console's tourReachable: halve toward the seat's home until the point is inside, then
// 3 mm in.
Mm seat_pull_in(Mm p) {
  if (seat_point_ok(p)) {
    return p;
  }
  const Mm h = kSeatHome;
  const Mm d{p.x - h.x, p.y - h.y};
  float lo = 0.0f;
  float hi = 1.0f;
  for (int k = 0; k < 30; k++) {
    const float m = (lo + hi) / 2.0f;
    (seat_point_ok({h.x + d.x * m, h.y + d.y * m}) ? lo : hi) = m;
  }
  const float len = std::hypot(d.x, d.y);
  const float f = std::max(0.0f, lo - 3.0f / std::max(len, 1e-6f));
  return {h.x + d.x * f, h.y + d.y * f};
}

Mm seat_preset(SeatPreset preset) {
  // Home, and the region's edge straight up / forward / back from home (Rev E: the whole reach,
  // not the old box; the far nominal points are pulled in to the edge).
  Mm nominal = kSeatHome;
  switch (preset) {
  case SeatPreset::MaxUp: nominal = {kSeatHome.x, kSeatHome.y + 400.0f}; break;
  case SeatPreset::MaxFwd: nominal = {kSeatHome.x + 300.0f, kSeatHome.y}; break;
  case SeatPreset::MaxRev: nominal = {kSeatHome.x - 300.0f, kSeatHome.y}; break;
  default: break;
  }
  const Mm p = seat_pull_in(nominal);
  return {std::round(p.x), std::round(p.y)}; // whole mm: the wire's resolution
}


namespace {

/////////////////////////////////////////////////////////////////////////////
// Look: AT Dev (Jon's pick from the style study, 2026-12-04)
//
// White ground, black type, AT Dev blue for what is on or chosen (the drive mode in use, the
// pose the base is at, DRIVING, a move running), red only for the brake and for refusals.
// Controls are rounded fills (outlines on Drive, the Go buttons and the tabs). A button that
// starts something fills with blue, left to right, while it is held (kConfirmMs); full = started.
// Plus Jakarta Sans throughout.
// Fixed colours, not the SquareLine theme's: this screen keeps its look in either theme.
/////////////////////////////////////////////////////////////////////////////

constexpr lv_color_t kInk = LV_COLOR_MAKE(0x0B, 0x0B, 0x0C);     // type, the status card
constexpr lv_color_t kInk2 = LV_COLOR_MAKE(0x3B, 0x3D, 0x42);    // secondary type
constexpr lv_color_t kBlue = LV_COLOR_MAKE(0x6B, 0xA8, 0xF8);    // AT Dev blue
constexpr lv_color_t kFill = LV_COLOR_MAKE(0xEE, 0xEE, 0xEE);    // a control at rest, tracks
// (greys picked to stay neutral on the panel's 16-bit colour: 0xF1F2F4 turns pink there)
constexpr lv_color_t kLine = LV_COLOR_MAKE(0xD5, 0xD7, 0xDC);    // the idle tab's outline
constexpr lv_color_t kSoftPress = LV_COLOR_MAKE(0xDE, 0xDE, 0xDE); // a tap on a selector
constexpr lv_color_t kRed = LV_COLOR_MAKE(0xD9, 0x2D, 0x20);     // the brake
constexpr lv_color_t kRedPressed = LV_COLOR_MAKE(0xA3, 0x22, 0x18);
constexpr lv_color_t kAlert = LV_COLOR_MAKE(0xC0, 0x26, 0x1A);   // refusals on white (5.9:1)
constexpr lv_color_t kCardMuted = LV_COLOR_MAKE(0xB5, 0xB8, 0xBF); // on the black card
constexpr lv_color_t kCardTrack = LV_COLOR_MAKE(0x2A, 0x2B, 0x2F);
constexpr lv_color_t kCardAlert = LV_COLOR_MAKE(0xFF, 0x8A, 0x80);  // a problem, on black
constexpr lv_color_t kMapGrid = LV_COLOR_MAKE(0xDE, 0xDE, 0xDE);
constexpr lv_color_t kMapHome = LV_COLOR_MAKE(0x7A, 0x7E, 0x87);
constexpr lv_color_t kTick = LV_COLOR_MAKE(0x9A, 0x9E, 0xA6);
constexpr lv_color_t kWhite = LV_COLOR_MAKE(0xFF, 0xFF, 0xFF);

constexpr lv_state_t kUnavailable = LV_STATE_USER_1; // greyed but still pressable: says no

constexpr lv_style_selector_t sel(lv_part_t part, lv_state_t state) {
  return static_cast<lv_style_selector_t>(part) | static_cast<lv_style_selector_t>(state);
}
constexpr lv_style_selector_t kMain = sel(LV_PART_MAIN, LV_STATE_DEFAULT);
constexpr lv_style_selector_t on(lv_state_t state) { return sel(LV_PART_MAIN, state); }

// A bare box: no theme styles, no padding, not scrollable, not clickable.
lv_obj_t *box(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_pos(o, x, y);
  lv_obj_set_size(o, w, h);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
  return o;
}

lv_obj_t *solid(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, lv_color_t c,
                int32_t radius = 0) {
  lv_obj_t *o = box(parent, x, y, w, h);
  lv_obj_set_style_bg_color(o, c, kMain);
  lv_obj_set_style_bg_opa(o, LV_OPA_COVER, kMain);
  lv_obj_set_style_radius(o, radius, kMain);
  return o;
}

lv_obj_t *dot(lv_obj_t *parent, int32_t d, lv_color_t c) {
  lv_obj_t *o = solid(parent, 0, 0, d, d, c, LV_RADIUS_CIRCLE);
  return o;
}

lv_obj_t *text(lv_obj_t *parent, const lv_font_t *font, lv_color_t c, const char *t, int32_t x,
               int32_t y) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_remove_style_all(l);
  lv_obj_set_pos(l, x, y);
  lv_obj_set_style_text_font(l, font, kMain);
  lv_obj_set_style_text_color(l, c, kMain);
  lv_label_set_text(l, t);
  return l;
}

// A label whose colour follows the button it is in (text colour is inherited).
lv_obj_t *inner_text(lv_obj_t *parent, const lv_font_t *font, const char *t) {
  lv_obj_t *l = lv_label_create(parent);
  lv_obj_remove_style_all(l);
  lv_obj_set_style_text_font(l, font, kMain);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, kMain);
  lv_label_set_text(l, t);
  return l;
}

void set_text(lv_obj_t *label, const char *t) {
  if (label != nullptr && strcmp(lv_label_get_text(label), t) != 0) {
    lv_label_set_text(label, t); // only on a change: a set redraws it
  }
}

void set_color(lv_obj_t *o, lv_color_t c) {
  if (!lv_color_eq(lv_obj_get_style_text_color(o, LV_PART_MAIN), c)) {
    lv_obj_set_style_text_color(o, c, kMain);
  }
}
void set_bg(lv_obj_t *o, lv_color_t c) {
  if (!lv_color_eq(lv_obj_get_style_bg_color(o, LV_PART_MAIN), c)) {
    lv_obj_set_style_bg_color(o, c, kMain);
  }
}

// Colours for one state of a control.
void paint(lv_obj_t *b, lv_state_t st, lv_color_t bg, lv_color_t fg) {
  lv_obj_set_style_bg_color(b, bg, on(st));
  lv_obj_set_style_bg_opa(b, LV_OPA_COVER, on(st));
  lv_obj_set_style_text_color(b, fg, on(st));
}

// A control with nothing in it yet. Greyed (kUnavailable) stays pressable, so a press can
// say no; chosen + greyed ("you are here": the base will not move to where it is) reads solid.
lv_obj_t *control(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius) {
  lv_obj_t *b = lv_button_create(parent);
  lv_obj_remove_style_all(b);
  lv_obj_set_pos(b, x, y);
  lv_obj_set_size(b, w, h);
  lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_radius(b, radius, kMain);
  lv_obj_set_style_opa(b, LV_OPA_40, on(kUnavailable));
  lv_obj_set_style_opa(b, LV_OPA_COVER, on(static_cast<lv_state_t>(LV_STATE_CHECKED | kUnavailable)));
  return b;
}

// The flat tile (poses, heights, seat and swivel presets): grey at rest, blue when it is
// where the base is, a darker grey while pressed (a pose or height tile fills with blue on top).
lv_obj_t *tile(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, int32_t radius,
               const char *title, const lv_font_t *font) {
  lv_obj_t *b = control(parent, x, y, w, h, radius);
  paint(b, LV_STATE_DEFAULT, kFill, kInk);
  paint(b, LV_STATE_CHECKED, kBlue, kInk);
  paint(b, LV_STATE_PRESSED, kSoftPress, kInk);
  lv_obj_t *l = inner_text(b, font, title); // child 0: the title
  lv_obj_center(l);
  return b;
}

lv_obj_t *title_of(lv_obj_t *b) { return lv_obj_get_child(b, 0); }

// A tile's second line ("you are here", "45%"); empty = the title centred alone.
lv_obj_t *tile_sub(lv_obj_t *b, int32_t lift) {
  lv_obj_t *s = inner_text(b, &pb_jakarta_600_18, "");
  lv_obj_align(s, LV_ALIGN_BOTTOM_MID, 0, -10);
  lv_obj_set_user_data(s, reinterpret_cast<void *>(static_cast<intptr_t>(lift)));
  return s;
}
void set_sub(lv_obj_t *sub, const char *t) {
  if (strcmp(lv_label_get_text(sub), t) == 0)
    return;
  lv_label_set_text(sub, t);
  const auto lift = static_cast<int32_t>(reinterpret_cast<intptr_t>(lv_obj_get_user_data(sub)));
  lv_obj_align(title_of(lv_obj_get_parent(sub)), LV_ALIGN_CENTER, 0, t[0] != 0 ? -lift : 0);
}

// A selector's segment (drive mode): clear in its grey track, blue when it is the one in use.
lv_obj_t *segment(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, const char *title) {
  lv_obj_t *b = control(parent, x, y, w, h, 15);
  lv_obj_set_style_bg_opa(b, LV_OPA_TRANSP, kMain);
  lv_obj_set_style_text_color(b, kInk2, kMain);
  paint(b, LV_STATE_PRESSED, kSoftPress, kInk);
  paint(b, LV_STATE_CHECKED, kBlue, kInk);
  lv_obj_set_style_opa(b, LV_OPA_40, on(LV_STATE_DISABLED)); // no input while greyed
  lv_obj_center(inner_text(b, &pb_jakarta_700_24, title));
  return b;
}

// The icons on ENABLE and the brake, drawn in the button's text colour: a circle with a play
// triangle, or with a stop square.
enum class Icon : uint8_t { Play, Stop };
void icon_draw_cb(lv_event_t *e) {
  lv_obj_t *o = lv_event_get_target_obj(e);
  lv_layer_t *layer = lv_event_get_layer(e);
  const auto kind = static_cast<Icon>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  lv_area_t a;
  lv_obj_get_coords(o, &a);
  const lv_color_t c = lv_obj_get_style_text_color(o, LV_PART_MAIN);
  const int32_t cx = (a.x1 + a.x2) / 2;
  const int32_t cy = (a.y1 + a.y2) / 2;
  const int32_t r = lv_area_get_width(&a) / 2;
  lv_draw_arc_dsc_t ring;
  lv_draw_arc_dsc_init(&ring);
  ring.color = c;
  ring.width = 3;
  ring.start_angle = 0;
  ring.end_angle = 360;
  ring.center = {cx, cy};
  ring.radius = static_cast<uint16_t>(r);
  lv_draw_arc(layer, &ring);
  if (kind == Icon::Play) {
    lv_draw_triangle_dsc_t t;
    lv_draw_triangle_dsc_init(&t);
    t.color = c;
    const lv_value_precise_t s = static_cast<lv_value_precise_t>(r) * 0.42f;
    // lv_value_precise_t is int32 on the Tab5 build (LV_USE_FLOAT off): cast, no narrowing
    const auto xl = static_cast<lv_value_precise_t>(static_cast<float>(cx) - static_cast<float>(s) * 0.7f);
    t.p[0] = {xl, cy - s};
    t.p[1] = {xl, cy + s};
    t.p[2] = {cx + s, static_cast<lv_value_precise_t>(cy)};
    lv_draw_triangle(layer, &t);
  } else {
    lv_draw_rect_dsc_t sq;
    lv_draw_rect_dsc_init(&sq);
    sq.bg_color = c;
    sq.bg_opa = LV_OPA_COVER;
    sq.radius = 3;
    const int32_t s = r * 2 / 5;
    const lv_area_t q{cx - s, cy - s, cx + s, cy + s};
    lv_draw_rect(layer, &sq, &q);
  }
}
lv_obj_t *icon(lv_obj_t *parent, Icon kind) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_size(o, 38, 38);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_event_cb(o, icon_draw_cb, LV_EVENT_DRAW_MAIN_END,
                      reinterpret_cast<void *>(static_cast<intptr_t>(kind)));
  return o;
}

// A row (or column) that lays its children out and centres them.
lv_obj_t *flex(lv_obj_t *parent, lv_flex_flow_t flow, int32_t gap) {
  lv_obj_t *o = lv_obj_create(parent);
  lv_obj_remove_style_all(o);
  lv_obj_set_size(o, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_add_flag(o, LV_OBJ_FLAG_EVENT_BUBBLE);
  lv_obj_set_flex_flow(o, flow);
  lv_obj_set_flex_align(o, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_set_style_pad_column(o, gap, kMain);
  lv_obj_set_style_pad_row(o, gap, kMain);
  return o;
}

/////////////////////////////////////////////////////////////////////////////
// Layout (720 x 1280, absolute)
/////////////////////////////////////////////////////////////////////////////

constexpr int32_t kX = 28;          // left margin
constexpr int32_t kW = 664;         // 720 - 2 * 28
constexpr int32_t kCardY = 66;      // the status card
constexpr int32_t kCardH = 182;
constexpr int32_t kModeY = 266;     // Slow / Fast (the drive speed)
constexpr int32_t kModeH = 74;
constexpr int32_t kCtrlY = 358;     // Drive | Stop
constexpr int32_t kCtrlH = 120;
constexpr int32_t kTabsY = 498;     // Base | Seat
constexpr int32_t kTabsH = 70;
constexpr int32_t kPageY = 588;     // the page under the tabs
constexpr int32_t kPageH = 1116 - kPageY; // down to the menu key
constexpr int32_t kKeyY = 1116;

// Seat map panel, page coordinates.
constexpr int32_t kMapX = kX;
constexpr int32_t kMapY = 0;
constexpr int32_t kMapW = 300;
constexpr int32_t kMapH = 400;
constexpr int32_t kMapPad = 10;
constexpr int32_t kColX = kMapX + kMapW + 16; // the column right of the map
constexpr int32_t kColW = kX + kW - kColX;

/////////////////////////////////////////////////////////////////////////////
// State
/////////////////////////////////////////////////////////////////////////////

struct BaseTile {
  const char *title;
  rammp::BasePose pose;
  uint8_t height_in;
  uint16_t bit;
};
constexpr BaseTile kBaseTiles[] = {
    {"Holonomic", rammp::BasePose::HOLONOMIC, 0, rammp::kBaseAllowHolonomic},
    {"Forward", rammp::BasePose::FORWARD, 0, rammp::kBaseAllowForward},
    {"Home", rammp::BasePose::HOME, 3, rammp::base_allow_height(3)},
    {"4", rammp::BasePose::HEIGHT, 4, rammp::base_allow_height(4)},
    {"5", rammp::BasePose::HEIGHT, 5, rammp::base_allow_height(5)},
    {"6", rammp::BasePose::HEIGHT, 6, rammp::base_allow_height(6)},
    {"7", rammp::BasePose::HEIGHT, 7, rammp::base_allow_height(7)},
    {"8", rammp::BasePose::HEIGHT, 8, rammp::base_allow_height(8)},
    {"9", rammp::BasePose::HEIGHT, 9, rammp::base_allow_height(9)},
};
constexpr int kBaseTileCount = static_cast<int>(std::size(kBaseTiles));

constexpr const char *kPresetTitle[] = {"Home", "Max up", "Max fwd", "Max rev"};
constexpr SeatPreset kPresets[] = {SeatPreset::Home, SeatPreset::MaxUp, SeatPreset::MaxFwd,
                                   SeatPreset::MaxRev};

enum class Page : uint8_t { Base, Seat };
// The controls that start something (press and hold to confirm): 0..8 = a base tile, then these.
constexpr int kNone = -1;
constexpr int kSeat = 100;   // Go to target
constexpr int kSwivel = 101; // Turn seat
constexpr int kEnable = 102; // Drive
constexpr uint32_t kLatchGraceMs = 800;   // a status this young may still show the last move's end
constexpr uint32_t kLatchAckMs = 2500;    // the base has not taken the move up by then: give up
constexpr uint32_t kLatchMaxMs = 120000;  // no move runs this long (the longest is ~20 s)
constexpr uint32_t kDriveAskMs = 4000;    // Drive stays full this long waiting for ENABLED
constexpr uint32_t kEndedShowMs = 8000;   // how long the page says why the screen ended a move

struct Ui {
  Hooks hooks;
  Screen s;
  uint8_t theme = 0xFF; // the SquareLine theme the menu key was last restyled under
  // top line and status card
  lv_obj_t *link_dot = nullptr;
  lv_obj_t *link_text = nullptr;
  lv_obj_t *chip_dot = nullptr;
  lv_obj_t *chip_text = nullptr;
  lv_obj_t *word = nullptr; // Ready / Driving / Not ready
  lv_obj_t *range_value = nullptr;
  // controls
  lv_obj_t *enable = nullptr;
  lv_obj_t *enable_title = nullptr;
  lv_obj_t *enable_sub = nullptr;
  lv_obj_t *brake = nullptr;
  lv_obj_t *tabs[2] = {};
  lv_obj_t *pages[2] = {};
  Page page = Page::Base;
  // base page
  lv_obj_t *base_tiles[kBaseTileCount] = {};
  lv_obj_t *base_tile_subs[kBaseTileCount] = {};
  lv_obj_t *base_where = nullptr;
  lv_obj_t *base_line = nullptr;
  lv_obj_t *base_bar = nullptr;
  // seat page
  lv_obj_t *map = nullptr;
  lv_obj_t *map_now = nullptr;    // the seat (black dot)
  lv_obj_t *map_target = nullptr; // the target (blue ring)
  lv_obj_t *map_path = nullptr;   // now -> target (dashed)
  lv_point_precise_t path_points[2] = {};
  lv_obj_t *seat_now_text = nullptr;
  lv_obj_t *seat_target_text = nullptr;
  lv_obj_t *presets[4] = {};
  lv_obj_t *go_seat = nullptr;
  lv_obj_t *go_seat_sub = nullptr;
  lv_obj_t *swivel_text = nullptr;
  lv_obj_t *swivel = nullptr; // slider: left end = seat turned left
  lv_obj_t *swivel_presets[3] = {};
  lv_obj_t *go_swivel = nullptr;
  lv_obj_t *go_swivel_sub = nullptr;
  lv_obj_t *seat_line = nullptr;
  bool target_set = false;
  Mm target{0.0f, 0.0f};
  // map transform, forward to the LEFT (Jon, 2026-12-04: as the chair's side view, front on the
  // left): px = ox + (x1 - x) * k, py = oy + (y1 - y) * k (panel-local; x1 = the most forward x)
  float k = 1.0f, x1 = 0.0f, y1 = 0.0f, ox = 0.0f, oy = 0.0f;
  std::vector<lv_area_t> fill; // the region as panel-local rectangles (scanlines merged)
  // Press and hold to confirm (kConfirmMs: the control fills with blue), then the move runs on
  // its own: the screen resends it every tick until the base reports its end, or a stop.
  int arming = kNone;          // the control being held to confirm
  int32_t arm_permille = 0;    // how far its fill has got
  int latched = kNone;         // the move running: a base tile, kSeat or kSwivel
  uint32_t latched_at = 0;     // lv_tick_get() when it was confirmed
  bool latch_seen = false;     // its status has shown it running
  rammp::SeatMoveCommand seat_cmd{}; // the seat move as confirmed (the map may change after)
  uint32_t drive_asked_at = 0; // Drive confirmed, not driving yet (0 = not waiting)
  char ended[80] = "";         // why the screen itself ended the last move, for the page
  uint32_t ended_at = 0;
  uint8_t base_seq = 0;
  uint8_t seat_seq = 0;
  // the swivel before its zero is confirmed (after every power-on): Left / Right jog it 1 deg,
  // the middle tile, held, sets the zero (SeatMoveKind SWIVEL_JOG / SWIVEL_ZERO, one shots)
  bool swivel_zeroed = true;
  bool seat_may = false;        // a seat command may start now (refresh_seat)
  rammp::SeatMoveCommand shot{}; // the last one shot, sent on three ticks (best-effort link)
  int shot_left = 0;
};
Ui *ui = nullptr;

/////////////////////////////////////////////////////////////////////////////
// Seat map
/////////////////////////////////////////////////////////////////////////////

lv_point_precise_t map_px(Mm p) {
  return {static_cast<lv_value_precise_t>(ui->ox + (ui->x1 - p.x) * ui->k),
          static_cast<lv_value_precise_t>(ui->oy + (ui->y1 - p.y) * ui->k)};
}
Mm map_mm(int32_t px, int32_t py) {
  return {ui->x1 - (static_cast<float>(px) - ui->ox) / ui->k,
          ui->y1 - (static_cast<float>(py) - ui->oy) / ui->k};
}

// Fits the region in the panel and turns it into rectangles once: drawing it is then a
// handful of fills, whatever part of the map is being redrawn.
void map_layout() {
  // the region and the reference box both fit (the box's bottom is below the region's)
  float xmin = std::min(kRefBoxLo.x, kRefBoxHi.x), xmax = std::max(kRefBoxLo.x, kRefBoxHi.x);
  float ymin = std::min(kRefBoxLo.y, kRefBoxHi.y), ymax = std::max(kRefBoxLo.y, kRefBoxHi.y);
  for (const Point &p : kRegion) {
    xmin = std::min(xmin, p.x - kCadHome.x);
    xmax = std::max(xmax, p.x - kCadHome.x);
    ymin = std::min(ymin, p.y - kCadHome.y);
    ymax = std::max(ymax, p.y - kCadHome.y);
  }
  const float w = static_cast<float>(kMapW - 2 * kMapPad);
  const float h = static_cast<float>(kMapH - 2 * kMapPad);
  ui->k = std::min(w / (xmax - xmin), h / (ymax - ymin));
  ui->x1 = xmax;
  ui->y1 = ymax;
  ui->ox = kMapPad + (w - (xmax - xmin) * ui->k) / 2.0f;
  ui->oy = kMapPad + (h - (ymax - ymin) * ui->k) / 2.0f;
  ui->fill.clear();
  std::vector<float> xs;
  std::vector<int32_t> prev; // the previous row's spans, to merge equal rows
  for (int32_t row = 0; row < kMapH; row++) {
    const Mm at = map_mm(0, row);
    const float y = at.y + 0.5f / ui->k + kCadHome.y; // the row's centre, M3 frame
    xs.clear();
    for (size_t i = 0, j = std::size(kRegion) - 1; i < std::size(kRegion); j = i++) {
      const Point &a = kRegion[i];
      const Point &b = kRegion[j];
      if ((a.y > y) != (b.y > y)) {
        xs.push_back((b.x - a.x) * (y - a.y) / (b.y - a.y) + a.x - kCadHome.x);
      }
    }
    std::sort(xs.begin(), xs.end());
    std::vector<int32_t> spans;
    std::vector<std::pair<int32_t, int32_t>> runs; // px, left to right (x falls to the right)
    for (size_t i = 0; i + 1 < xs.size(); i += 2) {
      runs.push_back({static_cast<int32_t>(std::lround(map_px({xs[i + 1], 0.0f}).x)),
                      static_cast<int32_t>(std::lround(map_px({xs[i], 0.0f}).x)) - 1});
    }
    std::sort(runs.begin(), runs.end());
    for (const auto &r : runs) {
      spans.push_back(r.first);
      spans.push_back(r.second);
    }
    if (spans == prev && !spans.empty()) {
      for (size_t i = 0; i < spans.size() / 2; i++) {
        ui->fill[ui->fill.size() - spans.size() / 2 + i].y2 = row;
      }
      continue;
    }
    for (size_t i = 0; i + 1 < spans.size(); i += 2) {
      ui->fill.push_back({spans[i], row, spans[i + 1], row});
    }
    prev = spans;
  }
}

// The panel is grey; the region the seat can reach is white with a black edge, under a light
// 50 mm grid; the reference box is dashed grey and HOME a small grey cross (as the chair
// console's seat pad, 2026-12-08).
void map_draw_cb(lv_event_t *e) {
  lv_layer_t *layer = lv_event_get_layer(e);
  lv_obj_t *obj = lv_event_get_target_obj(e);
  lv_area_t c;
  lv_obj_get_coords(obj, &c);
  lv_draw_line_dsc_t grid;
  lv_draw_line_dsc_init(&grid);
  grid.color = kMapGrid;
  grid.width = 1;
  for (int mm = -100; mm <= 400; mm += 50) {
    const lv_point_precise_t v = map_px({static_cast<float>(mm), static_cast<float>(mm)});
    if (v.x > 2 && v.x < kMapW - 2) {
      grid.p1 = {c.x1 + v.x, static_cast<lv_value_precise_t>(c.y1 + 2)};
      grid.p2 = {c.x1 + v.x, static_cast<lv_value_precise_t>(c.y2 - 2)};
      lv_draw_line(layer, &grid);
    }
    if (v.y > 2 && v.y < kMapH - 2) {
      grid.p1 = {static_cast<lv_value_precise_t>(c.x1 + 2), c.y1 + v.y};
      grid.p2 = {static_cast<lv_value_precise_t>(c.x2 - 2), c.y1 + v.y};
      lv_draw_line(layer, &grid);
    }
  }
  lv_draw_rect_dsc_t fill;
  lv_draw_rect_dsc_init(&fill);
  fill.bg_color = kWhite;
  fill.bg_opa = LV_OPA_COVER;
  for (const lv_area_t &r : ui->fill) {
    const lv_area_t a{c.x1 + r.x1, c.y1 + r.y1, c.x1 + r.x2, c.y1 + r.y2};
    lv_draw_rect(layer, &fill, &a);
  }
  lv_draw_line_dsc_t edge;
  lv_draw_line_dsc_init(&edge);
  edge.color = kInk;
  edge.width = 3;
  edge.round_start = 1;
  edge.round_end = 1;
  for (size_t i = 0, j = std::size(kRegion) - 1; i < std::size(kRegion); j = i++) {
    const lv_point_precise_t a = map_px({kRegion[i].x - kCadHome.x, kRegion[i].y - kCadHome.y});
    const lv_point_precise_t b = map_px({kRegion[j].x - kCadHome.x, kRegion[j].y - kCadHome.y});
    edge.p1 = {c.x1 + a.x, c.y1 + a.y};
    edge.p2 = {c.x1 + b.x, c.y1 + b.y};
    lv_draw_line(layer, &edge);
  }
  // the reference box, dashed
  {
    lv_draw_line_dsc_t ref;
    lv_draw_line_dsc_init(&ref);
    ref.color = kMapHome;
    ref.width = 2;
    ref.dash_width = 6;
    ref.dash_gap = 5;
    const lv_point_precise_t lo = map_px({kRefBoxLo.x, kRefBoxLo.y});
    const lv_point_precise_t hi = map_px({kRefBoxHi.x, kRefBoxHi.y});
    const lv_point_precise_t corner[] = {{lo.x, lo.y}, {hi.x, lo.y}, {hi.x, hi.y}, {lo.x, hi.y}};
    for (size_t i = 0; i < 4; i++) {
      const lv_point_precise_t &a = corner[i];
      const lv_point_precise_t &b = corner[(i + 1) % 4];
      ref.p1 = {c.x1 + a.x, c.y1 + a.y};
      ref.p2 = {c.x1 + b.x, c.y1 + b.y};
      lv_draw_line(layer, &ref);
    }
  }
  // HOME (M3 (120, 290) since Rev E; the CAD home, the wire's origin, is outside the region now)
  const lv_point_precise_t h = map_px(kSeatHome);
  edge.color = kMapHome;
  edge.width = 2;
  for (int d : {0, 1}) {
    edge.p1 = {c.x1 + h.x - (d ? 0 : 8), c.y1 + h.y - (d ? 8 : 0)};
    edge.p2 = {c.x1 + h.x + (d ? 0 : 8), c.y1 + h.y + (d ? 8 : 0)};
    lv_draw_line(layer, &edge);
  }
}

void place_dot(lv_obj_t *d, Mm p) {
  const lv_point_precise_t q = map_px(p);
  lv_obj_set_pos(d, static_cast<int32_t>(q.x) - lv_obj_get_width(d) / 2,
                 static_cast<int32_t>(q.y) - lv_obj_get_height(d) / 2);
}

// "Home" and the fwd / up readout are about HOME (kSeatHome), not the wire's origin: until
// 2026-12-08 they were about the CAD home, which Rev E moved outside the region.
bool near_home(Mm p) {
  return std::fabs(p.x - kSeatHome.x) < 3.0f && std::fabs(p.y - kSeatHome.y) < 3.0f;
}

void fmt_mm(char *out, size_t n, Mm p) {
  if (near_home(p)) {
    lv_snprintf(out, n, "Home");
  } else {
    lv_snprintf(out, n, "%+d fwd, %+d up", static_cast<int>(std::lround(p.x - kSeatHome.x)),
                static_cast<int>(std::lround(p.y - kSeatHome.y)));
  }
}

void target_set(Mm p) {
  ui->target = {std::round(p.x), std::round(p.y)};
  ui->target_set = true;
  lv_obj_remove_flag(ui->map_target, LV_OBJ_FLAG_HIDDEN);
  place_dot(ui->map_target, ui->target);
  char p2[40];
  fmt_mm(p2, sizeof(p2), ui->target);
  char t[56];
  lv_snprintf(t, sizeof(t), "Target: %s", p2);
  set_text(ui->seat_target_text, t);
}

// Touching the map only moves the target: Go to target moves the seat. Not while it moves.
void map_touch_cb(lv_event_t *e) {
  lv_indev_t *indev = lv_indev_active();
  if (indev == nullptr || ui->latched == kSeat) {
    return;
  }
  lv_point_t p;
  lv_indev_get_point(indev, &p);
  lv_area_t c;
  lv_obj_get_coords(lv_event_get_target_obj(e), &c);
  target_set(seat_pull_in(map_mm(p.x - c.x1, p.y - c.y1)));
}

/////////////////////////////////////////////////////////////////////////////
// Events
/////////////////////////////////////////////////////////////////////////////

// A move keeps running on the other page: the card says so, and Stop is on both.
void show_page(Page p) {
  ui->page = p;
  for (int i = 0; i < 2; i++) {
    lv_obj_set_state(ui->tabs[i], LV_STATE_CHECKED, static_cast<int>(p) == i);
    lv_obj_set_flag(ui->pages[i], LV_OBJ_FLAG_HIDDEN, static_cast<int>(p) != i);
  }
}

void tab_cb(lv_event_t *e) {
  show_page(lv_event_get_target_obj(e) == ui->tabs[0] ? Page::Base : Page::Seat);
}

int32_t swivel_ddeg(); // the slider's target, + = left (below)

// ---- press and hold to confirm, then the move runs on its own ----
//
// Pressing a pose or height tile, Go to target, Turn seat or Drive starts its fill; held for
// kConfirmMs it is confirmed: Drive asks to drive, a move starts and keeps going without the
// finger (the screen resends it every tick, so the base's 300 ms dead-man still guards the link).
// Let go early and nothing happens. A running move ends when the base reports it reached,
// stopped or refused, or on a stop: the move's own button pressed again, Stop, the stick's top
// button, the menu key, the stick pushed (base moves), or the conditions going (link, brakes).

lv_obj_t *obj_of(int id) {
  if (id >= 0 && id < kBaseTileCount) return ui->base_tiles[id];
  if (id == kSeat) return ui->go_seat;
  if (id == kSwivel) return ui->go_swivel;
  if (id == kEnable) return ui->enable;
  return nullptr;
}

void redraw(int id) {
  if (lv_obj_t *o = obj_of(id)) lv_obj_invalidate(o);
}

// The blue fill, drawn over the control's ground and under its text: how far the hold has got,
// or full while its move runs (and while Drive waits for the answer).
void fill_draw_cb(lv_event_t *e) {
  if (ui == nullptr) {
    return;
  }
  const int id = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  int32_t permille = 0;
  if (ui->arming == id) {
    permille = ui->arm_permille;
  } else if (ui->latched == id || (id == kEnable && ui->drive_asked_at != 0)) {
    permille = 1000;
  }
  if (permille <= 0) {
    return;
  }
  lv_obj_t *o = lv_event_get_target_obj(e);
  lv_layer_t *layer = lv_event_get_layer(e);
  lv_area_t a;
  lv_obj_get_coords(o, &a);
  const int32_t bw = lv_obj_get_style_border_width(o, LV_PART_MAIN);
  lv_area_increase(&a, -bw, -bw); // inside the outline
  lv_draw_rect_dsc_t d;
  lv_draw_rect_dsc_init(&d);
  d.bg_color = kBlue;
  d.bg_opa = LV_OPA_COVER;
  d.radius = std::max<int32_t>(0, lv_obj_get_style_radius(o, LV_PART_MAIN) - bw);
  lv_area_t part = a; // the rounded shape, cut at the fill's edge
  part.x2 = a.x1 + lv_area_get_width(&a) * permille / 1000 - 1;
  const lv_area_t &now = layer->_clip_area;
  const lv_area_t clip{std::max(part.x1, now.x1), std::max(part.y1, now.y1), std::min(part.x2, now.x2),
                       std::min(part.y2, now.y2)};
  if (clip.x1 > clip.x2 || clip.y1 > clip.y2) {
    return;
  }
  const lv_area_t keep = layer->_clip_area;
  layer->_clip_area = clip; // read when the draw task is added (lv_draw.h)
  lv_draw_rect(layer, &d, &a);
  layer->_clip_area = keep;
}

void note_ended(const char *why) {
  lv_snprintf(ui->ended, sizeof(ui->ended), "%s", why);
  ui->ended_at = lv_tick_get();
}

// The move running now ends; `stop`: tell the base (NONE / STOP), else it has ended there.
void latch_end(bool stop, const char *why) {
  const int id = ui->latched;
  if (id == kNone) {
    return;
  }
  if (stop) {
    if (id < kBaseTileCount) {
      if (ui->hooks.publish_base_pose) ui->hooks.publish_base_pose(rammp::BasePose::NONE, 0, ui->base_seq);
    } else if (ui->hooks.publish_seat_move) {
      rammp::SeatMoveCommand c{};
      c.kind = rammp::SeatMoveKind::STOP;
      c.seq = ui->seat_seq;
      ui->hooks.publish_seat_move(c);
    }
  }
  if (why != nullptr) {
    note_ended(why);
  }
  ui->latched = kNone;
  redraw(id);
}

// Sends the running move (every tick, and once as it starts).
void latch_send() {
  const int id = ui->latched;
  if (id >= 0 && id < kBaseTileCount) {
    const BaseTile &t = kBaseTiles[id];
    if (ui->hooks.publish_base_pose) ui->hooks.publish_base_pose(t.pose, t.height_in, ui->base_seq);
  } else if ((id == kSeat || id == kSwivel) && ui->hooks.publish_seat_move) {
    ui->hooks.publish_seat_move(ui->seat_cmd);
  }
}

void arm_cancel() {
  const int id = ui->arming;
  if (id == kNone) {
    return;
  }
  lv_anim_delete(ui, nullptr);
  ui->arming = kNone;
  ui->arm_permille = 0;
  redraw(id);
}

// The hold has lasted kConfirmMs: start it, if it may still start.
void confirm(int id) {
  ui->arming = kNone;
  ui->arm_permille = 0;
  lv_obj_t *b = obj_of(id);
  if (b == nullptr || lv_obj_has_state(b, kUnavailable) || !lv_obj_has_state(b, LV_STATE_PRESSED)) {
    if (b != nullptr && lv_obj_has_state(b, kUnavailable) && ui->hooks.refused) ui->hooks.refused();
    redraw(id);
    return;
  }
  if (ui->hooks.confirmed) ui->hooks.confirmed();
  ui->ended[0] = 0;
  if (id == kEnable) {
    ui->drive_asked_at = lv_tick_get() | 1u; // never 0
    if (ui->hooks.enable) ui->hooks.enable();
    redraw(id);
    return;
  }
  ui->latched = id;
  ui->latched_at = lv_tick_get();
  ui->latch_seen = false;
  if (id < kBaseTileCount) {
    ui->base_seq++;
  } else {
    ui->seat_seq++;
    ui->seat_cmd = {};
    ui->seat_cmd.seq = ui->seat_seq;
    if (id == kSeat) {
      ui->seat_cmd.kind = rammp::SeatMoveKind::POINT;
      ui->seat_cmd.x_mm = static_cast<int16_t>(ui->target.x);
      ui->seat_cmd.y_mm = static_cast<int16_t>(ui->target.y);
    } else {
      ui->seat_cmd.kind = rammp::SeatMoveKind::SWIVEL;
      ui->seat_cmd.swivel_ddeg = static_cast<int16_t>(swivel_ddeg());
    }
  }
  latch_send(); // now, not at the next tick
  redraw(id);
}

void arm_exec_cb(void *, int32_t v) {
  ui->arm_permille = v;
  redraw(ui->arming);
}
void arm_done_cb(lv_anim_t *) {
  if (ui->arming != kNone) confirm(ui->arming);
}

// PRESSED on a control that starts something.
void hold_pressed_cb(lv_event_t *e) {
  const int id = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  lv_obj_t *b = obj_of(id);
  if (ui->latched == id) { // its own move running: this press stops it, now
    latch_end(true, nullptr);
    if (ui->hooks.confirmed) ui->hooks.confirmed();
    return;
  }
  if (id == kEnable && lv_obj_has_state(b, LV_STATE_CHECKED)) { // Driving: tap to stop driving
    if (ui->hooks.drive_off) ui->hooks.drive_off();
    return;
  }
  if (id == kEnable && ui->drive_asked_at != 0) { // asked: waiting for the answer
    return;
  }
  if (lv_obj_has_state(b, kUnavailable)) {
    if (ui->hooks.refused) ui->hooks.refused();
    return;
  }
  arm_cancel();
  ui->arming = id;
  ui->arm_permille = 0;
  lv_anim_t a;
  lv_anim_init(&a);
  lv_anim_set_var(&a, ui);
  lv_anim_set_values(&a, 0, 1000);
  lv_anim_set_duration(&a, kConfirmMs);
  lv_anim_set_exec_cb(&a, arm_exec_cb);
  lv_anim_set_completed_cb(&a, arm_done_cb);
  lv_anim_start(&a);
}

// RELEASED / PRESS_LOST: let go before it filled: nothing happens.
void hold_released_cb(lv_event_t *e) {
  const int id = static_cast<int>(reinterpret_cast<intptr_t>(lv_event_get_user_data(e)));
  if (ui->arming == id) {
    arm_cancel();
  }
}

void make_holdable(lv_obj_t *b, int id) {
  void *ud = reinterpret_cast<void *>(static_cast<intptr_t>(id));
  lv_obj_add_event_cb(b, fill_draw_cb, LV_EVENT_DRAW_MAIN_END, ud);
  lv_obj_add_event_cb(b, hold_pressed_cb, LV_EVENT_PRESSED, ud);
  lv_obj_add_event_cb(b, hold_released_cb, LV_EVENT_RELEASED, ud);
  lv_obj_add_event_cb(b, hold_released_cb, LV_EVENT_PRESS_LOST, ud);
}

// PRESSED, not CLICKED: a brake must not wait for the finger to lift.
void brake_cb(lv_event_t *) {
  release_all();
  if (ui->hooks.brake) ui->hooks.brake();
}

void preset_cb(lv_event_t *e) {
  lv_obj_t *b = lv_event_get_target_obj(e);
  if (ui->latched == kSeat) { // the target stays as it is while the seat goes there
    if (ui->hooks.refused) ui->hooks.refused();
    return;
  }
  for (int i = 0; i < 4; i++) {
    if (b == ui->presets[i]) {
      target_set(seat_preset(kPresets[i]));
    }
  }
}

int32_t swivel_ddeg() { return -lv_slider_get_value(ui->swivel) * 10; } // + = left

void swivel_text_refresh(int32_t now_ddeg, bool now_valid) {
  const auto deg = [](int32_t ddeg, char *out, size_t n) {
    const int d = static_cast<int>(std::lround(std::fabs(ddeg / 10.0f)));
    if (d == 0) {
      lv_snprintf(out, n, "0\xC2\xB0");
    } else {
      lv_snprintf(out, n, "%d\xC2\xB0 %s", d, ddeg > 0 ? "L" : "R");
    }
  };
  char now[16] = "--";
  char tgt[16];
  if (now_valid) {
    deg(now_ddeg, now, sizeof(now));
  }
  deg(swivel_ddeg(), tgt, sizeof(tgt));
  char t[64];
  lv_snprintf(t, sizeof(t), "now %s \xC2\xB7 target %s", now, tgt);
  set_text(ui->swivel_text, t);
}

// One shot to the seat: the base does it once per seq, however often it arrives.
void seat_shot(rammp::SeatMoveKind kind, int16_t ddeg) {
  if (!ui->seat_may || ui->hooks.publish_seat_move == nullptr) {
    if (ui->hooks.refused) ui->hooks.refused();
    return;
  }
  ui->seat_seq++;
  ui->shot = {};
  ui->shot.kind = kind;
  ui->shot.seq = ui->seat_seq;
  ui->shot.swivel_ddeg = ddeg;
  ui->shot_left = 2;
  if (ui->hooks.confirmed) ui->hooks.confirmed();
  ui->hooks.publish_seat_move(ui->shot); // now, and on the next two ticks
}

// PRESSED (a target tile must not wait for a clean lift of the finger), and LONG_PRESSED for
// the zero.
void swivel_preset_cb(lv_event_t *e) {
  lv_obj_t *b = lv_event_get_target_obj(e);
  const lv_event_code_t code = lv_event_get_code(e);
  if (!ui->swivel_zeroed) {
    if (b == ui->swivel_presets[1]) {
      if (code == LV_EVENT_LONG_PRESSED) seat_shot(rammp::SeatMoveKind::SWIVEL_ZERO, 0);
    } else if (code == LV_EVENT_PRESSED) {
      seat_shot(rammp::SeatMoveKind::SWIVEL_JOG, b == ui->swivel_presets[0] ? 10 : -10); // + = left
    }
    return;
  }
  if (code != LV_EVENT_PRESSED) {
    return;
  }
  if (ui->latched == kSwivel) {
    if (ui->hooks.refused) ui->hooks.refused();
    return;
  }
  const int32_t v = b == ui->swivel_presets[0] ? -90 : b == ui->swivel_presets[2] ? 90 : 0;
  lv_slider_set_value(ui->swivel, v, LV_ANIM_OFF);
  lv_obj_send_event(ui->swivel, LV_EVENT_VALUE_CHANGED, nullptr);
}

/////////////////////////////////////////////////////////////////////////////
// Building
/////////////////////////////////////////////////////////////////////////////

// The top line: the clock, the link, the battery (the TopBar's placeholder, as it is there).
void build_top(lv_obj_t *scr) {
  ui->s.clock = text(scr, &pb_jakarta_600_22, kInk, "--:--", kX, 17);
  lv_obj_t *right = flex(scr, LV_FLEX_FLOW_ROW, 10);
  lv_obj_align(right, LV_ALIGN_TOP_RIGHT, -kX, 17);
  ui->link_dot = dot(right, 12, kBlue);
  lv_obj_set_style_border_color(ui->link_dot, kInk, kMain);
  lv_obj_set_style_border_width(ui->link_dot, 2, kMain);
  ui->link_text = text(right, &pb_jakarta_600_22, kInk2, "No link", 0, 0);
  lv_obj_set_style_margin_right(ui->link_text, 8, kMain);
  text(right, &pb_jakarta_600_22, kInk, "78%", 0, 0);
}

// The status card: what the chair is doing in one word, the speed, the range.
void build_card(lv_obj_t *scr) {
  lv_obj_t *card = solid(scr, kX, kCardY, kW, kCardH, kInk, 28);
  lv_obj_t *chip = flex(card, LV_FLEX_FLOW_ROW, 10);
  lv_obj_set_pos(chip, 28, 22);
  ui->chip_dot = dot(chip, 10, kBlue);
  ui->chip_text = text(chip, &pb_jakarta_700_20, kBlue, "", 0, 0);
  lv_label_set_long_mode(ui->chip_text, LV_LABEL_LONG_MODE_DOTS);
  lv_obj_set_style_max_width(ui->chip_text, 380, kMain);
  ui->word = text(card, &pb_jakarta_800_56, kWhite, "Ready", 28, 50);
  // the speed, right-aligned on the word's baseline: "0.0 mph"
  lv_obj_t *speed = flex(card, LV_FLEX_FLOW_ROW, 8);
  lv_obj_set_flex_align(speed, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_END);
  // on the word's baseline (the fonts' boxes hold only their glyphs: line heights differ)
  const int32_t word_base = 50 + pb_jakarta_800_56.line_height - pb_jakarta_800_56.base_line;
  lv_obj_align(speed, LV_ALIGN_TOP_RIGHT, -28,
               word_base - (pb_jakarta_700_76.line_height - pb_jakarta_700_76.base_line));
  ui->s.speed_value = text(speed, &pb_jakarta_700_76, kWhite, "0.0", 0, 0);
  lv_obj_set_style_text_letter_space(ui->s.speed_value, -3, kMain);
  lv_obj_t *mph = text(speed, &pb_jakarta_600_22, kCardMuted, "mph", 0, 0);
  lv_obj_set_style_translate_y(mph, pb_jakarta_600_22.base_line - pb_jakarta_700_76.base_line, kMain);
  // the range: the Drive screen's placeholder (19 mi, 73 %), as it is there
  ui->range_value = text(card, &pb_jakarta_600_22, kWhite, "19 mi", 28, 136);
  lv_obj_t *meter = lv_bar_create(card);
  lv_obj_remove_style_all(meter);
  lv_obj_set_pos(meter, 112, 145);
  lv_obj_set_size(meter, kW - 112 - 28, 10);
  lv_obj_set_style_radius(meter, 5, kMain);
  lv_obj_set_style_bg_color(meter, kCardTrack, kMain);
  lv_obj_set_style_bg_opa(meter, LV_OPA_COVER, kMain);
  lv_obj_set_style_radius(meter, 5, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_obj_set_style_bg_color(meter, kBlue, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_obj_set_style_bg_opa(meter, LV_OPA_COVER, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_bar_set_range(meter, 0, 100);
  lv_bar_set_value(meter, 73, LV_ANIM_OFF);
}

void build_controls(lv_obj_t *scr) {
  // Slow / Fast in a grey track: the drive speed (DriveProfile LOW = 50 % / HIGH = 100 % of the
  // base's caps; Jon, 2026-12-04: NORMAL is not offered). main.cpp binds them: tap = ask,
  // blue = in use. Greyed while a move runs (a tap re-sends the drive request, which stops it).
  solid(scr, kX, kModeY, kW, kModeH, kFill, 20);
  const char *modes[] = {"Slow", "Fast"};
  constexpr int32_t mw = (kW - 12 - 6) / 2;
  for (int i = 0; i < 2; i++) {
    ui->s.mode_buttons[i] = segment(scr, kX + 6 + i * (mw + 6), kModeY + 6, mw, kModeH - 12, modes[i]);
  }

  // Drive: white with a black outline, held to fill blue; Driving: blue (a tap stops driving,
  // the brakes stay off)
  constexpr int32_t ew = (kW - 14) / 2;
  ui->enable = control(scr, kX, kCtrlY, ew, kCtrlH, 24);
  paint(ui->enable, LV_STATE_DEFAULT, kWhite, kInk);
  paint(ui->enable, LV_STATE_PRESSED, kFill, kInk);
  paint(ui->enable, LV_STATE_CHECKED, kBlue, kInk);
  paint(ui->enable, static_cast<lv_state_t>(LV_STATE_CHECKED | LV_STATE_PRESSED), kSoftPress, kInk);
  lv_obj_set_style_border_color(ui->enable, kInk, kMain);
  lv_obj_set_style_border_width(ui->enable, 2, kMain);
  lv_obj_set_style_border_color(ui->enable, kBlue, on(LV_STATE_CHECKED));
  {
    lv_obj_t *row = flex(ui->enable, LV_FLEX_FLOW_ROW, 14);
    lv_obj_center(row);
    icon(row, Icon::Play);
    lv_obj_t *col = flex(row, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    ui->enable_title = inner_text(col, &pb_jakarta_800_34, "Drive");
    ui->enable_sub = inner_text(col, &pb_jakarta_600_18, "hold to enable");
    lv_obj_set_style_text_color(ui->enable_sub, kInk2, kMain);
  }
  make_holdable(ui->enable, kEnable);

  // The brake: always there, always red.
  ui->brake = control(scr, kX + ew + 14, kCtrlY, kW - ew - 14, kCtrlH, 24);
  paint(ui->brake, LV_STATE_DEFAULT, kRed, kWhite);
  paint(ui->brake, LV_STATE_PRESSED, kRedPressed, kWhite);
  {
    lv_obj_t *row = flex(ui->brake, LV_FLEX_FLOW_ROW, 14);
    lv_obj_center(row);
    icon(row, Icon::Stop);
    lv_obj_t *col = flex(row, LV_FLEX_FLOW_COLUMN, 0);
    lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START);
    inner_text(col, &pb_jakarta_800_34, "Stop");
    inner_text(col, &pb_jakarta_600_18, "brakes on");
  }
  lv_obj_add_event_cb(ui->brake, brake_cb, LV_EVENT_PRESSED, nullptr);

  // Base | Seat: pills, black for the page shown
  const char *names[] = {"Base", "Seat"};
  constexpr int32_t tw = (kW - 10) / 2;
  for (int i = 0; i < 2; i++) {
    lv_obj_t *t = control(scr, kX + i * (tw + 10), kTabsY, tw, kTabsH, kTabsH / 2);
    paint(t, LV_STATE_DEFAULT, kWhite, kInk2);
    paint(t, LV_STATE_PRESSED, kFill, kInk);
    paint(t, LV_STATE_CHECKED, kInk, kWhite);
    lv_obj_set_style_border_color(t, kLine, kMain);
    lv_obj_set_style_border_width(t, 2, kMain);
    lv_obj_set_style_border_color(t, kInk, on(LV_STATE_CHECKED));
    lv_obj_center(inner_text(t, &pb_jakarta_700_27, names[i]));
    lv_obj_add_event_cb(t, tab_cb, LV_EVENT_PRESSED, nullptr);
    ui->tabs[i] = t;
  }
}

lv_obj_t *section(lv_obj_t *parent, const char *t, int32_t x, int32_t y) {
  return text(parent, &pb_jakarta_700_20, kInk2, t, x, y);
}

// A status line, wrapped; its colour (kInk2 or kAlert) follows what it says.
lv_obj_t *status_text(lv_obj_t *parent, const lv_font_t *font, int32_t x, int32_t y, int32_t w) {
  lv_obj_t *l = text(parent, font, kInk2, "", x, y);
  lv_obj_set_width(l, w);
  lv_label_set_long_mode(l, LV_LABEL_LONG_MODE_WRAP);
  lv_obj_set_style_text_line_space(l, 6, kMain);
  return l;
}

void build_base_page(lv_obj_t *page) {
  section(page, "Drive pose", kX, 0);
  constexpr int32_t pw = (kW - 2 * 12) / 3;
  for (int i = 0; i < 3; i++) {
    ui->base_tiles[i] = tile(page, kX + i * (pw + 12), 34, pw, 104, 20, kBaseTiles[i].title, &pb_jakarta_700_27);
    ui->base_tile_subs[i] = tile_sub(ui->base_tiles[i], 13);
  }
  section(page, "Ride height, in", kX, 158);
  constexpr int32_t hw = (kW - 5 * 10) / 6;
  for (int i = 3; i < kBaseTileCount; i++) {
    ui->base_tiles[i] = tile(page, kX + (i - 3) * (hw + 10), 192, hw, 90, 18, kBaseTiles[i].title, &pb_jakarta_700_32);
    ui->base_tile_subs[i] = tile_sub(ui->base_tiles[i], 11);
    lv_obj_align(ui->base_tile_subs[i], LV_ALIGN_BOTTOM_MID, 0, -6);
  }
  for (int i = 0; i < kBaseTileCount; i++) {
    make_holdable(ui->base_tiles[i], i);
  }
  ui->base_where = text(page, &pb_jakarta_700_27, kInk, "--", kX + 4, 306);
  ui->base_bar = lv_bar_create(page);
  lv_obj_remove_style_all(ui->base_bar);
  lv_obj_set_pos(ui->base_bar, 360, 318);
  lv_obj_set_size(ui->base_bar, kX + kW - 360, 10);
  lv_obj_set_style_radius(ui->base_bar, 5, kMain);
  lv_obj_set_style_bg_color(ui->base_bar, kFill, kMain);
  lv_obj_set_style_bg_opa(ui->base_bar, LV_OPA_COVER, kMain);
  lv_obj_set_style_radius(ui->base_bar, 5, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_obj_set_style_bg_color(ui->base_bar, kBlue, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_obj_set_style_bg_opa(ui->base_bar, LV_OPA_COVER, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_bar_set_range(ui->base_bar, 0, 100);
  lv_obj_add_flag(ui->base_bar, LV_OBJ_FLAG_HIDDEN);
  ui->base_line = status_text(page, &pb_jakarta_600_22, kX + 4, 344, kW - 8);
}

// A Go button, as Drive: white with a black outline, held to fill blue (then blue while it runs);
// a title and, under it, what a press does now or how far the move has got.
lv_obj_t *go_button(lv_obj_t *parent, int32_t x, int32_t y, int32_t w, int32_t h, const char *title,
                    lv_obj_t **sub, int id) {
  lv_obj_t *b = control(parent, x, y, w, h, 22);
  paint(b, LV_STATE_DEFAULT, kWhite, kInk);
  paint(b, LV_STATE_PRESSED, kFill, kInk);
  lv_obj_set_style_border_color(b, kInk, kMain);
  lv_obj_set_style_border_width(b, 2, kMain);
  lv_obj_t *col = flex(b, LV_FLEX_FLOW_COLUMN, 0);
  lv_obj_set_flex_align(col, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
  lv_obj_center(col);
  inner_text(col, &pb_jakarta_800_34, title);
  *sub = inner_text(col, &pb_jakarta_600_18, "hold to start");
  make_holdable(b, id);
  return b;
}

void build_seat_page(lv_obj_t *page) {
  // the map: touch sets the target, nothing more
  ui->map = solid(page, kMapX, kMapY, kMapW, kMapH, kFill, 22);
  lv_obj_add_flag(ui->map, LV_OBJ_FLAG_CLICKABLE);
  lv_obj_set_style_clip_corner(ui->map, true, kMain);
  map_layout();
  lv_obj_add_event_cb(ui->map, map_draw_cb, LV_EVENT_DRAW_MAIN_END, nullptr);
  lv_obj_add_event_cb(ui->map, map_touch_cb, LV_EVENT_PRESSED, nullptr);
  lv_obj_add_event_cb(ui->map, map_touch_cb, LV_EVENT_PRESSING, nullptr);
  // forward is to the LEFT (map_px): "Forward" bottom left, "Up" top right
  lv_obj_t *up = text(ui->map, &pb_jakarta_600_18, kInk2, "\xE2\x86\x91 Up", 0, 0); // U+2191
  lv_obj_align(up, LV_ALIGN_TOP_RIGHT, -10, 8);
  lv_obj_set_style_bg_color(up, kFill, kMain); // off the region's edge it may sit on
  lv_obj_set_style_bg_opa(up, LV_OPA_COVER, kMain);
  lv_obj_set_style_pad_hor(up, 4, kMain);
  lv_obj_set_style_radius(up, 6, kMain);
  lv_obj_t *fwd = flex(ui->map, LV_FLEX_FLOW_ROW, 6);
  lv_obj_align(fwd, LV_ALIGN_BOTTOM_LEFT, 14, -10);
  text(fwd, &lv_font_montserrat_14, kInk2, LV_SYMBOL_LEFT, 0, 0);
  text(fwd, &pb_jakarta_600_18, kInk2, "Forward", 0, 0);
  ui->map_path = lv_line_create(ui->map);
  lv_obj_remove_style_all(ui->map_path);
  lv_obj_set_style_line_width(ui->map_path, 3, kMain);
  lv_obj_set_style_line_dash_width(ui->map_path, 8, kMain);
  lv_obj_set_style_line_dash_gap(ui->map_path, 8, kMain);
  lv_obj_set_style_line_color(ui->map_path, kInk, kMain);
  lv_obj_set_style_line_rounded(ui->map_path, true, kMain);
  lv_obj_add_flag(ui->map_path, LV_OBJ_FLAG_HIDDEN);
  ui->map_target = dot(ui->map, 34, kBlue);
  lv_obj_set_style_border_color(ui->map_target, kInk, kMain);
  lv_obj_set_style_border_width(ui->map_target, 3, kMain);
  lv_obj_center(dot(ui->map_target, 8, kInk));
  lv_obj_add_flag(ui->map_target, LV_OBJ_FLAG_HIDDEN);
  ui->map_now = dot(ui->map, 22, kInk);
  lv_obj_set_style_border_color(ui->map_now, kWhite, kMain);
  lv_obj_set_style_border_width(ui->map_now, 3, kMain);
  lv_obj_add_flag(ui->map_now, LV_OBJ_FLAG_HIDDEN);

  // under the map: where it is, where it would go, and what the seat says
  constexpr int32_t uy = kMapY + kMapH + 10;
  lv_obj_set_pos(dot(page, 12, kInk), kMapX + 4, uy + 9);
  ui->seat_now_text = text(page, &pb_jakarta_600_22, kInk, "Now: --", kMapX + 24, uy);
  lv_obj_t *td = dot(page, 12, kBlue);
  lv_obj_set_style_border_color(td, kInk, kMain);
  lv_obj_set_style_border_width(td, 2, kMain);
  lv_obj_set_pos(td, kMapX + 4, uy + 41);
  ui->seat_target_text = text(page, &pb_jakarta_600_22, kInk, "Touch the map for a target", kMapX + 24, uy + 32);
  ui->seat_line = status_text(page, &pb_jakarta_600_18, kMapX + 4, uy + 68, kMapW - 4);

  // right column: the seat's presets and Go to target, then the swivel and Turn seat
  section(page, "Seat position", kColX, 0);
  constexpr int32_t pw = (kColW - 10) / 2;
  for (int i = 0; i < 4; i++) {
    ui->presets[i] = tile(page, kColX + (i % 2) * (pw + 10), 34 + (i / 2) * 70, pw, 60, 18,
                          kPresetTitle[i], &pb_jakarta_700_24);
    lv_obj_add_event_cb(ui->presets[i], preset_cb, LV_EVENT_PRESSED, nullptr); // as the tabs: no clean lift needed
  }
  ui->go_seat = go_button(page, kColX, 178, kColW, 84, "Go to target", &ui->go_seat_sub, kSeat);

  constexpr int32_t sy = 284; // the swivel
  section(page, "Swivel", kColX, sy);
  ui->swivel_text = text(page, &pb_jakarta_600_18, kInk2, "", 0, sy + 2);
  lv_obj_set_width(ui->swivel_text, kColW - 80);
  lv_obj_set_x(ui->swivel_text, kColX + 80);
  lv_obj_set_style_text_align(ui->swivel_text, LV_TEXT_ALIGN_RIGHT, kMain);
  text(page, &pb_jakarta_700_20, kInk2, "L", kColX + 2, sy + 40);
  lv_obj_t *r = text(page, &pb_jakarta_700_20, kInk2, "R", 0, sy + 40);
  lv_obj_set_x(r, kColX + kColW - 14);
  constexpr int32_t slx = kColX + 44; // the knob (36 px) clear of L and R at either end
  constexpr int32_t slw = kColW - 88;
  solid(page, slx + slw / 2 - 1, sy + 38, 2, 22, kTick); // 0 deg, behind the track
  ui->swivel = lv_slider_create(page);
  lv_obj_remove_style_all(ui->swivel);
  lv_obj_set_pos(ui->swivel, slx, sy + 44);
  lv_obj_set_size(ui->swivel, slw, 10);
  lv_slider_set_mode(ui->swivel, LV_SLIDER_MODE_SYMMETRICAL); // blue from 0 to the target
  lv_slider_set_range(ui->swivel, -90, 90);
  lv_obj_set_style_radius(ui->swivel, 5, kMain);
  lv_obj_set_style_bg_color(ui->swivel, kFill, kMain);
  lv_obj_set_style_bg_opa(ui->swivel, LV_OPA_COVER, kMain);
  lv_obj_set_style_bg_color(ui->swivel, kBlue, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  lv_obj_set_style_bg_opa(ui->swivel, LV_OPA_COVER, sel(LV_PART_INDICATOR, LV_STATE_DEFAULT));
  const lv_style_selector_t knob = sel(LV_PART_KNOB, LV_STATE_DEFAULT);
  lv_obj_set_style_radius(ui->swivel, LV_RADIUS_CIRCLE, knob);
  lv_obj_set_style_bg_color(ui->swivel, kInk, knob);
  lv_obj_set_style_bg_opa(ui->swivel, LV_OPA_COVER, knob);
  lv_obj_set_style_border_color(ui->swivel, kBlue, knob);
  lv_obj_set_style_border_width(ui->swivel, 6, knob);
  lv_obj_set_style_pad_all(ui->swivel, 13, knob);
  lv_obj_set_ext_click_area(ui->swivel, 30);
  lv_obj_add_event_cb(ui->swivel, [](lv_event_t *) { swivel_text_refresh(0, false); },
                      LV_EVENT_VALUE_CHANGED, nullptr);
  const char *sp[] = {"Left", "0\xC2\xB0", "Right"};
  constexpr int32_t bw = (kColW - 2 * 9) / 3;
  for (int i = 0; i < 3; i++) {
    ui->swivel_presets[i] = tile(page, kColX + i * (bw + 9), sy + 84, bw, 56, 16, sp[i], &pb_jakarta_700_24);
    lv_obj_add_event_cb(ui->swivel_presets[i], swivel_preset_cb, LV_EVENT_PRESSED, nullptr);
    lv_obj_add_event_cb(ui->swivel_presets[i], swivel_preset_cb, LV_EVENT_LONG_PRESSED, nullptr);
  }
  ui->go_swivel = go_button(page, kColX, sy + 154, kColW, 84, "Turn seat", &ui->go_swivel_sub, kSwivel);
  swivel_text_refresh(0, false);
}

// The SquareLine MenuKey, kept (main.cpp's navigation needs it) and restyled: a white pill
// with a black outline and a black burger; black with a white burger while pressed. Its
// colours are themeable, so a theme switch puts the theme's back: tick() restyles it then.
void style_key(lv_obj_t *key) {
  lv_obj_set_style_bg_opa(key, LV_OPA_TRANSP, kMain); // the export's grey rule along the top
  lv_obj_t *ground = ui_comp_get_child(key, UI_COMP_MENUKEY_GROUND);
  lv_obj_set_size(ground, 120, 64);
  lv_obj_set_pos(ground, 300, 48);
  lv_obj_set_style_radius(ground, 32, kMain);
  lv_obj_set_style_bg_color(ground, kWhite, kMain);
  lv_obj_set_style_bg_opa(ground, LV_OPA_COVER, kMain);
  lv_obj_set_style_border_color(ground, kInk, kMain);
  lv_obj_set_style_border_opa(ground, LV_OPA_COVER, kMain);
  lv_obj_set_style_border_width(ground, 2, kMain);
  for (lv_state_t st : {LV_STATE_PRESSED, LV_STATE_CHECKED}) {
    lv_obj_set_style_bg_color(ground, kInk, on(st));
    lv_obj_set_style_bg_opa(ground, LV_OPA_COVER, on(st));
  }
  const uint32_t bars[] = {UI_COMP_MENUKEY_GROUND_BAR1, UI_COMP_MENUKEY_GROUND_BAR2,
                           UI_COMP_MENUKEY_GROUND_BAR3};
  for (int i = 0; i < 3; i++) {
    lv_obj_t *b = ui_comp_get_child(key, bars[i]);
    lv_obj_set_size(b, 34, 4);
    lv_obj_set_pos(b, 41, 17 + i * 10);
    lv_obj_set_style_radius(b, 2, kMain);
    lv_obj_set_style_bg_color(b, kInk, kMain);
    lv_obj_set_style_bg_opa(b, LV_OPA_COVER, kMain);
    lv_obj_set_style_border_width(b, 0, kMain);
    for (lv_state_t st : {LV_STATE_PRESSED, LV_STATE_CHECKED}) {
      lv_obj_set_style_bg_color(b, kWhite, on(st));
      lv_obj_set_style_bg_opa(b, LV_OPA_COVER, on(st));
    }
  }
  ui->theme = ui_theme_idx;
}

/////////////////////////////////////////////////////////////////////////////
// Refresh
/////////////////////////////////////////////////////////////////////////////

void pose_name(rammp::BasePose pose, uint8_t in, char *out, size_t n) {
  switch (pose) {
  case rammp::BasePose::HOLONOMIC: lv_snprintf(out, n, "Holonomic"); return;
  case rammp::BasePose::FORWARD: lv_snprintf(out, n, "Forward"); return;
  case rammp::BasePose::HOME: lv_snprintf(out, n, "Home \xC2\xB7 3 in"); return;
  case rammp::BasePose::HEIGHT: lv_snprintf(out, n, "%u in", static_cast<unsigned>(in)); return;
  default: lv_snprintf(out, n, "--"); return;
  }
}

void set_alert(lv_obj_t *label, bool alert) { set_color(label, alert ? kAlert : kInk2); }

bool terminal(rammp::BaseMoveState m) {
  return m == rammp::BaseMoveState::REACHED || m == rammp::BaseMoveState::STOPPED ||
         m == rammp::BaseMoveState::REFUSED;
}
bool base_status_is(const rammp::BaseStatus &st, int tile) {
  const BaseTile &t = kBaseTiles[tile];
  return st.target == t.pose && (t.height_in == 0 || st.target_height_in == t.height_in);
}
bool ended_recent() { return ui->ended[0] != 0 && lv_tick_elaps(ui->ended_at) < kEndedShowMs; }

// The running move ends when its status says it has (reached, stopped, refused), or with a
// stop when it may no longer run. A young status may still show the last move's end.
void latch_update(const Inputs &in) {
  const int id = ui->latched;
  if (id == kNone) {
    return;
  }
  const uint32_t age = lv_tick_elaps(ui->latched_at);
  if (age > kLatchMaxMs) {
    latch_end(true, "Stopped: it ran far longer than any move does");
    return;
  }
  if (id < kBaseTileCount) {
    if (in.phase != Phase::Active || !in.can_move) {
      latch_end(true, nullptr); // the page says why (blocked, braking, driving)
      return;
    }
    if (in.stick_moved) {
      latch_end(true, "Stopped: the stick moved");
      return;
    }
    if (!in.base_fresh || in.base == nullptr) {
      latch_end(true, "Stopped: no status from the base");
      return;
    }
    const rammp::BaseStatus &st = *in.base;
    const bool mine = base_status_is(st, id);
    if (mine && st.move == rammp::BaseMoveState::MOVING) {
      ui->latch_seen = true;
    }
    if (mine && terminal(st.move) && (ui->latch_seen || age > kLatchGraceMs)) {
      latch_end(false, nullptr); // ended there: the line says how
      return;
    }
  } else {
    if (!in.can_seat) {
      latch_end(true, in.phase == Phase::Driving && !in.seat_while_driving
                          ? "Seat stopped: driving (Skunk Works > Seat while driving is off)"
                          : nullptr);
      return;
    }
    if (!in.seat_fresh || in.seat == nullptr) {
      latch_end(true, "Stopped: no status from the seat");
      return;
    }
    const rammp::SeatMoveStatus &st = *in.seat;
    const bool mine = st.kind == ui->seat_cmd.kind;
    if (mine && st.move == rammp::BaseMoveState::MOVING) {
      ui->latch_seen = true;
    }
    if (mine && terminal(st.move) && (ui->latch_seen || age > kLatchGraceMs)) {
      latch_end(false, nullptr);
      return;
    }
  }
  if (!ui->latch_seen && age > kLatchAckMs) {
    latch_end(true, "Stopped: the base did not start the move");
  }
}

// The top line's link, and the card: one word for what the chair is doing, a chip over it.
void refresh_card(const Inputs &in) {
  set_text(ui->link_text, in.linked ? "Linked" : "No link");
  set_bg(ui->link_dot, in.linked ? kBlue : kRed);
  const bool driving = in.phase == Phase::Driving;
  const bool braking = in.blocked != nullptr && strcmp(in.blocked, "Braking") == 0;
  const char *word = "Ready";
  char chip[96] = "Brakes off";
  bool trouble = false;
  const bool seat_running = ui->latched == kSeat || ui->latched == kSwivel;
  const unsigned seat_pct = in.seat_fresh && in.seat != nullptr ? in.seat->progress_pct : 0;
  if (driving) {
    word = "Driving";
    const auto mode = in.base_fresh && in.base != nullptr ? in.base->drive_mode : rammp::BaseDriveMode::NONE;
    lv_snprintf(chip, sizeof(chip), "%s%s",
                mode == rammp::BaseDriveMode::HOLONOMIC ? "Holonomic drive"
                : mode == rammp::BaseDriveMode::FORWARD ? "Forward drive"
                                                        : "Drive on",
                !seat_running ? "" : ui->latched == kSeat ? " \xC2\xB7 seat moving" : " \xC2\xB7 seat turning");
  } else if (braking) {
    word = "Braking";
    lv_snprintf(chip, sizeof(chip), "Brakes going on");
    trouble = true;
  } else if (!in.can_move && in.blocked != nullptr) {
    word = "Not ready";
    lv_snprintf(chip, sizeof(chip), "%s", in.blocked);
    trouble = true;
  } else if (ui->latched != kNone) {
    word = "Moving";
    if (ui->latched < kBaseTileCount) {
      char name[32];
      const BaseTile &t = kBaseTiles[ui->latched];
      lv_snprintf(name, sizeof(name), "%s", t.height_in > 3 ? "" : t.title);
      if (t.height_in > 3) lv_snprintf(name, sizeof(name), "%u in", static_cast<unsigned>(t.height_in));
      const bool going = in.base_fresh && in.base != nullptr && base_status_is(*in.base, ui->latched) &&
                         in.base->move == rammp::BaseMoveState::MOVING;
      lv_snprintf(chip, sizeof(chip), "Base to %s \xC2\xB7 %u%%", name,
                  going ? static_cast<unsigned>(in.base->progress_pct) : 0u);
    } else {
      lv_snprintf(chip, sizeof(chip), "%s \xC2\xB7 %u%%", ui->latched == kSeat ? "Seat to target" : "Seat turning",
                  seat_pct);
    }
  }
  set_text(ui->word, word);
  set_text(ui->chip_text, chip);
  set_color(ui->chip_text, trouble ? kCardAlert : kBlue);
  set_bg(ui->chip_dot, trouble ? kCardAlert : kBlue);
}

void refresh_controls(const Inputs &in) {
  const bool driving = in.phase == Phase::Driving;
  if (driving && ui->drive_asked_at != 0) {
    ui->drive_asked_at = 0; // granted
    redraw(kEnable);
  } else if (ui->drive_asked_at != 0 && lv_tick_elaps(ui->drive_asked_at) > kDriveAskMs) {
    ui->drive_asked_at = 0; // not granted: main.cpp says why ("Drive not granted: ...")
    redraw(kEnable);
  }
  lv_obj_set_state(ui->enable, LV_STATE_CHECKED, driving);
  set_text(ui->enable_title, driving ? "Driving" : "Drive");
  set_text(ui->enable_sub, driving                       ? "tap to stop"
                           : ui->arming == kEnable       ? "keep holding"
                           : ui->drive_asked_at != 0     ? "starting\xE2\x80\xA6"
                                                         : "hold to enable");
  // ENABLE needs what a move needs, and no base move running (a seat move only if the seat
  // may move while driving); DRIVE OFF never needs anything
  const bool base_running = ui->latched >= 0 && ui->latched < kBaseTileCount;
  const bool seat_running = ui->latched == kSeat || ui->latched == kSwivel;
  lv_obj_set_state(ui->enable, kUnavailable,
                   !driving && (!in.can_move || base_running || (seat_running && !in.seat_while_driving)));
  // Slow / Fast: a tap re-sends the drive request (DISABLE when not driving), which stops a move
  for (lv_obj_t *b : ui->s.mode_buttons) {
    if (b != nullptr) lv_obj_set_state(b, LV_STATE_DISABLED, ui->latched != kNone && !driving);
  }
}

void refresh_base(const Inputs &in) {
  const bool fresh = in.base_fresh && in.base != nullptr;
  const rammp::BaseStatus st = fresh ? *in.base : rammp::BaseStatus{};
  const bool may = in.phase == Phase::Active && in.can_move && fresh && ui->latched == kNone;
  for (int i = 0; i < kBaseTileCount; i++) {
    const BaseTile &t = kBaseTiles[i];
    lv_obj_t *b = ui->base_tiles[i];
    const bool running = ui->latched == i;
    lv_obj_set_state(b, kUnavailable, !running && !(may && (st.allowed & t.bit) != 0));
    const bool here = fresh && st.pose == t.pose && (t.height_in == 0 || st.height_in == t.height_in);
    const bool going = fresh && st.move == rammp::BaseMoveState::MOVING && base_status_is(st, i);
    lv_obj_set_state(b, LV_STATE_CHECKED, here && !going && !running);
    char sub[24] = "";
    if (running) {
      lv_snprintf(sub, sizeof(sub), i < 3 ? "%u%% \xC2\xB7 tap to stop" : "%u%%",
                  going ? static_cast<unsigned>(st.progress_pct) : 0u);
    } else if (ui->arming == i) {
      lv_snprintf(sub, sizeof(sub), "%s", i < 3 ? "keep holding" : "hold");
    } else if (going) {
      lv_snprintf(sub, sizeof(sub), "%u%%", static_cast<unsigned>(st.progress_pct));
    } else if (here) {
      lv_snprintf(sub, sizeof(sub), "%s", i < 3 ? "you are here" : "here");
    }
    set_sub(ui->base_tile_subs[i], sub);
  }
  char where[32];
  char line[128] = "";
  bool alert = false;
  bool bar = false;
  if (!fresh) {
    lv_snprintf(where, sizeof(where), "No status");
    lv_snprintf(line, sizeof(line), "Nothing from the base: the link, or the base firmware");
    alert = true;
  } else {
    if (st.pose != rammp::BasePose::NONE) {
      pose_name(st.pose, st.height_in, where, sizeof(where));
    } else if (st.height_in != 0) {
      lv_snprintf(where, sizeof(where), "Level \xC2\xB7 %u in", static_cast<unsigned>(st.height_in));
    } else {
      lv_snprintf(where, sizeof(where), "Between poses");
    }
    char target[32];
    pose_name(st.target, st.target_height_in, target, sizeof(target));
    switch (st.move) {
    case rammp::BaseMoveState::MOVING:
      lv_snprintf(line, sizeof(line), "Moving to %s  %u%%. Tap it again or Stop to stop.", target,
                  static_cast<unsigned>(st.progress_pct));
      bar = true;
      break;
    case rammp::BaseMoveState::REFUSED:
      lv_snprintf(line, sizeof(line), "%s refused: %s", target, st.reason.c_str());
      alert = true;
      break;
    case rammp::BaseMoveState::STOPPED:
      lv_snprintf(line, sizeof(line), "%s stopped: %s", target, st.reason.c_str());
      alert = true;
      break;
    case rammp::BaseMoveState::REACHED:
      lv_snprintf(line, sizeof(line), "Reached %s", target);
      break;
    default: break;
    }
  }
  if (in.notice != nullptr) {
    lv_snprintf(line, sizeof(line), "%s", in.notice);
    alert = true;
  } else if (!bar && ended_recent()) {
    lv_snprintf(line, sizeof(line), "%s", ui->ended);
    alert = true;
  } else if (line[0] == 0 || st.move == rammp::BaseMoveState::REACHED) {
    if (in.phase == Phase::Driving) {
      lv_snprintf(line, sizeof(line), "Driving. Tap Driving to stop, then move.");
      alert = false;
    } else if (!in.can_move && in.blocked != nullptr) {
      lv_snprintf(line, sizeof(line), "%s", in.blocked);
      alert = true;
    } else if (line[0] == 0) {
      lv_snprintf(line, sizeof(line), "Hold a button until it fills: the base then goes there by itself.");
    }
  }
  set_text(ui->base_where, where);
  set_text(ui->base_line, line);
  set_alert(ui->base_line, alert);
  lv_obj_set_flag(ui->base_bar, LV_OBJ_FLAG_HIDDEN, !bar);
  if (bar) {
    lv_bar_set_value(ui->base_bar, st.progress_pct, LV_ANIM_OFF);
  }
}

void refresh_seat(const Inputs &in) {
  const bool fresh = in.seat_fresh && in.seat != nullptr;
  const rammp::SeatMoveStatus st = fresh ? *in.seat : rammp::SeatMoveStatus{};
  const bool pose_ok = fresh && (st.flags & rammp::kSeatPoseValid) != 0;
  const bool swivel_ok = fresh && (st.flags & rammp::kSwivelValid) != 0;
  const bool may = in.can_seat && fresh && ui->latched == kNone;
  const Mm now{static_cast<float>(st.x_mm), static_cast<float>(st.y_mm)};
  lv_obj_set_flag(ui->map_now, LV_OBJ_FLAG_HIDDEN, !pose_ok);
  char t[56];
  if (pose_ok) {
    place_dot(ui->map_now, now);
    char p[40];
    fmt_mm(p, sizeof(p), now);
    lv_snprintf(t, sizeof(t), "Now: %s", p);
  } else {
    lv_snprintf(t, sizeof(t), "Now: --");
  }
  set_text(ui->seat_now_text, t);
  const bool path = pose_ok && ui->target_set &&
                    (std::fabs(now.x - ui->target.x) > 2.0f || std::fabs(now.y - ui->target.y) > 2.0f);
  lv_obj_set_flag(ui->map_path, LV_OBJ_FLAG_HIDDEN, !path);
  if (path) {
    ui->path_points[0] = map_px(now);
    ui->path_points[1] = map_px(ui->target);
    lv_line_set_points(ui->map_path, ui->path_points, 2);
  }
  const bool seat_going = fresh && st.move == rammp::BaseMoveState::MOVING && st.kind == rammp::SeatMoveKind::POINT;
  const bool swivel_going = fresh && st.move == rammp::BaseMoveState::MOVING && st.kind == rammp::SeatMoveKind::SWIVEL;
  // the seat's own position is not needed to start: it plans from where it is (a position the
  // base could not read only leaves the map without its dot)
  lv_obj_set_state(ui->go_seat, kUnavailable, ui->latched != kSeat && !(may && ui->target_set));
  lv_obj_set_state(ui->go_swivel, kUnavailable, ui->latched != kSwivel && !(may && swivel_ok));
  // no zero yet (every power-on): the three tiles jog and zero it instead, from this screen
  const bool unzeroed = fresh && !swivel_ok;
  ui->swivel_zeroed = !unzeroed;
  ui->seat_may = may;
  set_text(title_of(ui->swivel_presets[0]), unzeroed ? "L 1\xC2\xB0" : "Left");
  set_text(title_of(ui->swivel_presets[1]), unzeroed ? "Set 0\xC2\xB0" : "0\xC2\xB0");
  set_text(title_of(ui->swivel_presets[2]), unzeroed ? "R 1\xC2\xB0" : "Right");
  lv_obj_set_state(ui->swivel, LV_STATE_DISABLED, ui->latched == kSwivel || unzeroed); // the target as it goes
  const auto go_sub = [&](lv_obj_t *label, int id, bool going, const char *verb) {
    char sub[32] = "hold to start";
    if (ui->latched == id) {
      lv_snprintf(sub, sizeof(sub), "%s %u%% \xC2\xB7 tap to stop", verb,
                  going ? static_cast<unsigned>(st.progress_pct) : 0u);
    } else if (ui->arming == id) {
      lv_snprintf(sub, sizeof(sub), "keep holding");
    }
    set_text(label, sub);
  };
  go_sub(ui->go_seat_sub, kSeat, seat_going, "moving");
  go_sub(ui->go_swivel_sub, kSwivel, swivel_going, "turning");
  if (unzeroed) {
    set_text(ui->swivel_text, "no zero: face forward, hold Set 0\xC2\xB0");
  } else {
    swivel_text_refresh(st.swivel_ddeg, swivel_ok);
  }
  char line[128] = "";
  bool alert = false;
  const bool running = ui->latched == kSeat || ui->latched == kSwivel;
  if (in.notice != nullptr) {
    lv_snprintf(line, sizeof(line), "%s", in.notice);
    alert = true;
  } else if (!fresh) {
    lv_snprintf(line, sizeof(line), "Nothing from the seat: the link, or the base firmware");
    alert = true;
  } else if (!running && ended_recent()) {
    lv_snprintf(line, sizeof(line), "%s", ui->ended);
    alert = true;
  } else if (!running && (st.move == rammp::BaseMoveState::REFUSED || st.move == rammp::BaseMoveState::STOPPED)) {
    lv_snprintf(line, sizeof(line), "%s %s: %s", st.kind >= rammp::SeatMoveKind::SWIVEL ? "Swivel" : "Seat",
                st.move == rammp::BaseMoveState::REFUSED ? "refused" : "stopped", st.reason.c_str());
    alert = true;
  } else if (running) {
    lv_snprintf(line, sizeof(line), "%s. Tap it again or Stop to stop.",
                ui->latched == kSeat ? "Seat moving" : "Seat turning");
  } else if (in.phase == Phase::Driving && !in.seat_while_driving) {
    lv_snprintf(line, sizeof(line), "Driving. Tap Driving to stop, then move.");
  } else if (!in.can_seat && in.blocked != nullptr) {
    lv_snprintf(line, sizeof(line), "%s", in.blocked);
    alert = true;
  } else if (!pose_ok) {
    lv_snprintf(line, sizeof(line), "Seat position not read: the buttons still work");
  } else {
    lv_snprintf(line, sizeof(line), "Hold Go until it fills: the seat then goes by itself.");
  }
  set_text(ui->seat_line, line);
  set_alert(ui->seat_line, alert);
}

} // namespace

Screen create(const Hooks &hooks) {
  if (ui != nullptr) {
    return ui->s;
  }
  ui = new Ui{};
  ui->hooks = hooks;
  lv_obj_t *scr = lv_obj_create(nullptr);
  lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
  lv_obj_set_style_bg_color(scr, kWhite, kMain);
  lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, kMain);
  ui->s.screen = scr;
  build_top(scr);
  build_card(scr);
  build_controls(scr);
  for (int i = 0; i < 2; i++) {
    ui->pages[i] = box(scr, 0, kPageY, 720, kPageH);
  }
  build_base_page(ui->pages[0]);
  build_seat_page(ui->pages[1]);
  show_page(Page::Base);
  // the chrome: no TopBar or DriveBand (the top line and the card stand in), the ErrorBanner
  // (never shown: it would cover the brake) and the menu key and overlay, where the
  // SquareLine screens put them
  ui->s.top_bar = nullptr;
  ui->s.band = nullptr;
  ui->s.banner = ui_ErrorBanner_create(scr);
  lv_obj_set_size(ui->s.banner, 720, 400);
  lv_obj_set_pos(ui->s.banner, 0, kPageY);
  lv_obj_add_flag(ui->s.banner, LV_OBJ_FLAG_HIDDEN);
  ui->s.key = ui_MenuKey_create(scr);
  lv_obj_set_size(ui->s.key, 720, 1280 - kKeyY);
  lv_obj_set_pos(ui->s.key, 0, kKeyY);
  style_key(ui->s.key);
  ui->s.overlay = ui_MenuOverlay_create(scr);
  lv_obj_set_size(ui->s.overlay, 720, kKeyY - 195);
  lv_obj_set_pos(ui->s.overlay, 0, 195);
  return ui->s;
}

void destroy() {
  if (ui == nullptr) {
    return;
  }
  lv_anim_delete(ui, nullptr); // a fill under way
  if (ui->s.screen != nullptr) {
    lv_obj_delete(ui->s.screen);
  }
  delete ui;
  ui = nullptr;
}

lv_obj_t *screen() { return ui != nullptr ? ui->s.screen : nullptr; }

void tick(const Inputs &in) {
  if (ui == nullptr) {
    return;
  }
  if (ui->theme != ui_theme_idx) {
    style_key(ui->s.key); // a theme switch put the theme's colours back on it
  }
  latch_update(in);
  refresh_card(in);
  refresh_controls(in);
  refresh_base(in);
  refresh_seat(in);
  latch_send(); // the running move, again: the base stops it 300 ms after the last one
  if (ui->shot_left > 0 && ui->hooks.publish_seat_move) {
    ui->shot_left--;
    ui->hooks.publish_seat_move(ui->shot);
  }
}

bool holding() { return ui != nullptr && (ui->latched != kNone || ui->arming != kNone); }

void release_all() {
  if (ui == nullptr) {
    return;
  }
  arm_cancel();
  latch_end(true, nullptr); // a stop now, not at the next tick
  if (ui->drive_asked_at != 0) {
    ui->drive_asked_at = 0;
    redraw(kEnable);
  }
}

} // namespace protobob

#ifdef PROTOBOB_RENDER_TEST
// The renderer's backdoor: drive the page and the target without a touch screen.
void pb_test_show_seat() { protobob::show_page(protobob::Page::Seat); }
void pb_test_show_base() { protobob::show_page(protobob::Page::Base); }
void pb_test_target(float x, float y, int swivel_slider) {
  protobob::target_set({x, y});
  lv_slider_set_value(protobob::ui->swivel, swivel_slider, LV_ANIM_OFF);
}
#endif
