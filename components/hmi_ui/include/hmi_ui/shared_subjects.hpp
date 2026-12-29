#pragma once
// The subjects that main still defines and several views read. main fills the table once.

#include "lvgl.h"

namespace hmi::ui {

/// Pointers to subjects owned by main, shared by several views. Nothing here owns a subject:
/// main initialises each before any view binds to it.
struct SharedSubjects {
  lv_subject_t *locked;     ///< int: 1 = locked, 0 = unlocked (set_locked)
  lv_subject_t *mib_state;  ///< int: rammp::MibSystemState, as the MIB last reported it
  lv_subject_t *rtps_link;  ///< int: LinkState (link_state.hpp)
  lv_subject_t *rtps_blink; ///< int: 0/1 blink phase, flipped by main's poll timer
  lv_subject_t *drive_text; ///< string: the MIB's wording for the DRIVE cell; empty = none
  lv_subject_t *state_text; ///< string: the MIB's wording for the STATE cell; empty = none
};

} // namespace hmi::ui
