// RefusalView: the banners that say why driving, or the seat, is not permitted.

#include "hmi_ui/refusal_view.hpp"

#include "ui.h"

#include "components/ui_comp_errorbanner.h"
#include "hmi_ui/estop_cause.hpp"
#include "hmi_ui/hold_gesture.hpp"
#include "hmi_ui/overdraw.hpp"

static_assert(sizeof(rammp::kHmiEthFailedText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiLinkDownText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiWifiFailedText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiWifiDownText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiNoIpText) <= rammp::kErrorTextLen &&
                  sizeof(rammp::kHmiNoPeerText) <= rammp::kErrorTextLen,
              "refusal body outgrows the banner it shares with MCB faults");
static_assert(sizeof(rammp::kHmiEthFailedFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiLinkDownFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiWifiFailedFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiWifiDownFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiNoIpFooter) <= rammp::kErrorFooterLen &&
                  sizeof(rammp::kHmiNoPeerFooter) <= rammp::kErrorFooterLen,
              "refusal footer outgrows the banner it shares with MCB faults");

void hmi::ui::RefusalView::init_texts() {
  lv_subject_init_string(&error_text_, error_text_buf_.data(), error_text_prev_buf_.data(),
                         error_text_buf_.size(), "");
  lv_subject_init_string(&error_footer_, error_footer_buf_.data(), error_footer_prev_buf_.data(),
                         error_footer_buf_.size(), "");
}

void hmi::ui::RefusalView::init() {
  lv_subject_init_int(&refused_, static_cast<int32_t>(Refused::NONE));
  timer_ = lv_timer_create(timer_cb, SHOW_MS, this);
  lv_timer_pause(timer_);
}

void hmi::ui::RefusalView::set_error(const char *text, const char *footer) {
  lv_subject_copy_string(&error_text_, text);
  lv_subject_copy_string(&error_footer_, footer);
}

hmi::ui::Refused hmi::ui::RefusalView::refused() {
  return static_cast<Refused>(lv_subject_get_int(&refused_));
}

hmi::ui::RefusalView::Lines hmi::ui::RefusalView::link_text(LinkState link) const {
  const bool wifi = config_.wifi();
  switch (link) {
  case LinkState::NET_FAILED:
    return wifi ? Lines{rammp::kHmiWifiFailedText, rammp::kHmiWifiFailedFooter}
                : Lines{rammp::kHmiEthFailedText, rammp::kHmiEthFailedFooter};
  case LinkState::LINK_DOWN:
    return wifi ? Lines{rammp::kHmiWifiDownText, rammp::kHmiWifiDownFooter}
                : Lines{rammp::kHmiLinkDownText, rammp::kHmiLinkDownFooter};
  case LinkState::NO_IP:
    return {rammp::kHmiNoIpText, rammp::kHmiNoIpFooter};
  case LinkState::NO_PEER:
    return {rammp::kHmiNoPeerText, rammp::kHmiNoPeerFooter};
  case LinkState::CONNECTED:
    break;
  }
  return {"", ""}; // only asked when not CONNECTED
}

// Fills an ErrorBanner with why driving is not permitted right now. The
// titles are the caller's, because the same cause reads differently as a
// refused push and as a drive cut short; so is visibility.
void hmi::ui::RefusalView::fill_drive_blocked(lv_obj_t *panel, const char *link_title,
                                              const char *mcb_title) {
  lv_obj_t *title = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERTITLE);
  lv_obj_t *body = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERMESSAGE);
  lv_obj_t *footer = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERFOOTER);

  // The e-stop outranks everything, as in mcb_ready(): whatever else is wrong,
  // that is what stops the chair, and it needs the MIB to clear.
  if (const auto estop = static_cast<EStopCause>(lv_subject_get_int(config_.estop));
      estop != EStopCause::NONE) {
    const char *text = estop == EStopCause::LOCAL    ? rammp::kHmiEStopLocalText
                       : estop == EStopCause::REMOTE ? config_.estop_remote_text
                       : estop == EStopCause::FAULT  ? rammp::kHmiEStopFaultText
                                                     : rammp::kHmiEStopLinkText;
    lv_label_set_text(title, estop == EStopCause::NO_LINK ? rammp::kHmiEStopLinkTitle
                                                          : rammp::kHmiEStopTitle);
    lv_label_set_text(body, text);
    lv_label_set_text(footer, estop == EStopCause::FAULT     ? rammp::kHmiEStopFaultFooter
                              : estop == EStopCause::NO_LINK ? rammp::kHmiEStopLinkFooter
                                                             : rammp::kHmiEStopFooter);
    return;
  }

  // The link comes first, as in mcb_ready(): with no live link the state
  // subject is only the last thing the MCB said, not what it is saying now.
  const auto link = static_cast<LinkState>(lv_subject_get_int(config_.shared->rtps_link));
  if (link != LinkState::CONNECTED) {
    const Lines text = link_text(link);
    lv_label_set_text(title, link_title);
    lv_label_set_text(body, text.body);
    lv_label_set_text(footer, text.footer);
  } else {
    const auto state =
        static_cast<rammp::MibSystemState>(lv_subject_get_int(config_.shared->mib_state));
    const char *error_text = lv_subject_get_string(&error_text_);
    lv_label_set_text(title, mcb_title);
    if (error_text[0] != '\0') {
      lv_label_set_text(body, error_text);
    } else {
      lv_label_set_text_fmt(body, rammp::kHmiMcbNoTextFmt, static_cast<unsigned>(state),
                            rammp::to_string(state));
    }
    lv_label_set_text(footer, lv_subject_get_string(&error_footer_));
  }
}

// Fills a panel with a reason that is the MIB's own: its error_message when it sent
// one, and the given fallback when it did not. Used for the refusals that happen with
// the link up, where fill_drive_blocked's "what is wrong with the link" half has
// nothing to say.
void hmi::ui::RefusalView::fill_mib_reason(lv_obj_t *panel, const char *title,
                                           const char *fallback_body, const char *fallback_footer) {
  lv_obj_t *title_label = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERTITLE);
  lv_obj_t *body = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERMESSAGE);
  lv_obj_t *footer = ui_comp_get_child(panel, UI_COMP_ERRORBANNER_BANNERBOX_BANNERFOOTER);
  const char *error_text = lv_subject_get_string(&error_text_);
  const char *error_footer = lv_subject_get_string(&error_footer_);

  lv_label_set_text(title_label, title);
  lv_label_set_text(body, error_text[0] != '\0' ? error_text : fallback_body);
  lv_label_set_text(footer, error_footer[0] != '\0' ? error_footer : fallback_footer);
}

// Fills a panel with the MIB mode in force (mib_mode), if any. Returns whether
// there was one, so the caller shows the panel.
bool hmi::ui::RefusalView::fill_mib_mode(lv_obj_t *panel) {
  const auto mode = config_.mib_mode();
  if (!mode) {
    return false;
  }
  // While the latch's own messages arrive they are the e-stop's word: estop_subject has
  // already shown it, and cleared it on release. MibStatus is slower (2 Hz), so for up to
  // 500 ms after a release it still says ESTOP; without this, its banner flashes up just
  // as the stop clears. With no e-stop messages, MibStatus is all there is, so it shows.
  if (*mode == rammp::MibSystemState::ESTOP && lv_subject_get_int(config_.estop_fresh) != 0) {
    return false;
  }
  switch (*mode) {
  case rammp::MibSystemState::ESTOP:
    fill_mib_reason(panel, rammp::kHmiEStopTitle, rammp::kHmiMibEStopText, rammp::kHmiEStopFooter);
    break;
  case rammp::MibSystemState::PUSH_ASSIST:
    // The footer names what ends it, which is whatever "Start driving" picks.
    fill_mib_reason(panel, rammp::kHmiPushAssistTitle, rammp::kHmiPushAssistText,
                    config_.start_is_stick() ? rammp::kHmiPushAssistStickFooter
                                             : rammp::kHmiPushAssistButtonFooter);
    break;
  default:
    fill_mib_reason(panel, rammp::kHmiAutonomousTitle, rammp::kHmiAutonomousText,
                    rammp::kHmiAutonomousFooter);
    break;
  }
  return true;
}

void hmi::ui::RefusalView::bind_to_cause(lv_obj_t *target, lv_observer_cb_t cb, void *user_data) {
  keep_overlay_fill(target);
  const std::array subjects{
      config_.estop, config_.estop_fresh, config_.shared->rtps_link, config_.shared->mib_state,
      &error_text_,  &error_footer_};
  for (lv_subject_t *subject : subjects) {
    lv_subject_add_observer_obj(subject, cb, target, user_data);
  }
}

void hmi::ui::RefusalView::fill_lost(lv_obj_t *panel) {
  fill_drive_blocked(panel, rammp::kHmiLinkLostTitle, rammp::kHmiMcbFaultTitle);
}

// Shows or hides a banner, sounding the refusal when one comes up on the
// screen in front: a warning or an error arriving is heard as well as read.
// Only on the rise, because every cause subject re-runs the observers.
void hmi::ui::RefusalView::show(lv_obj_t *panel, bool up) const {
  const bool was_up = !lv_obj_is_hidden(panel);
  lv_obj_set_hidden(panel, !up);
  if (up && !was_up && lv_obj_get_screen(panel) == lv_screen_active()) {
    config_.play_warning();
  }
}

// Locked, and the screens a menu refusal lands on. Says which request was
// refused, and hides itself the moment
// the MCB is ready again, so it never claims a fault that has already cleared.
void hmi::ui::RefusalView::refused_observer(lv_observer_t *observer, lv_subject_t *) {
  auto *view = static_cast<RefusalView *>(lv_observer_get_user_data(observer));
  lv_obj_t *panel = lv_observer_get_target_obj(observer);
  // Every show and hide goes through here. On the Locked screen the banner
  // takes the top of the body, which is where the padlock is, and half a
  // padlock under a fault reads as a drawing glitch -- so the padlock and its
  // ring step aside while the banner is up.
  auto shown = [view, panel](bool up) {
    view->show(panel, up);
    if (panel == ui_ErrorBanner2) {
      for (lv_obj_t *art : {ui_LockRing, ui_Shackle, ui_LockBody, ui_LockKeyhole}) {
        lv_obj_set_hidden(art, up);
      }
      // Nothing drives from the push assist screen, so it does not say how to.
      lv_obj_set_hidden(ui_DriveHint,
                        up && view->config_.mib_mode() == rammp::MibSystemState::PUSH_ASSIST);
    }
  };
  // An engaged e-stop is up for as long as it holds, asked or not: it is the one
  // warning that must never wait for a push to be seen.
  if (lv_subject_get_int(view->config_.estop) != static_cast<int32_t>(EStopCause::NONE)) {
    view->fill_drive_blocked(panel, rammp::kHmiLinkRefusedTitle, rammp::kHmiMcbRefusedTitle);
    shown(true);
    return;
  }
  // The MIB's own modes, the same way: up while the MIB reports them, and they
  // say why any refusal behind them happened.
  if (view->fill_mib_mode(panel)) {
    shown(true);
    return;
  }
  const Refused refused = view->refused();
  if (refused == Refused::NONE || refused == Refused::EXIT) {
    // Refused::EXIT belongs to the DriveScreen's own panel, not this one.
    shown(false);
    return;
  }
  // The MIB's own refusals: shown for their window whatever the state says now,
  // because "driving stopped" is worth reading precisely when all is well again.
  if (refused == Refused::DRIVE_NOT_GRANTED || refused == Refused::DRIVE_STOPPED) {
    const bool stopped = refused == Refused::DRIVE_STOPPED;
    // "Again" means whichever hold "Start driving" picks.
    const char *const stopped_footer = view->config_.start_is_stick()
                                           ? rammp::kHmiDriveStoppedPushFooter
                                           : rammp::kHmiDriveStoppedFooter;
    view->fill_mib_reason(panel,
                          stopped ? rammp::kHmiDriveStoppedTitle : rammp::kHmiDriveNotGrantedTitle,
                          stopped ? rammp::kHmiDriveStoppedText : rammp::kHmiDriveNotGrantedText,
                          stopped ? stopped_footer : rammp::kHmiDriveNotGrantedFooter);
    shown(true);
    return;
  }
  if (refused == Refused::PUSH_ASSIST) {
    view->fill_mib_reason(panel, rammp::kHmiPushAssistRefusedTitle,
                          rammp::kHmiPushAssistRefusedText, rammp::kHmiDriveNotGrantedFooter);
    shown(true);
    return;
  }
  if (view->config_.mcb_ready()) {
    shown(false);
    return;
  }
  if (refused == Refused::SEAT) {
    view->fill_drive_blocked(panel, rammp::kHmiSeatLinkRefusedTitle,
                             rammp::kHmiSeatMcbRefusedTitle);
  } else if (refused == Refused::DRIVE_LOST) {
    view->fill_drive_blocked(panel, rammp::kHmiDriveLostLinkTitle, rammp::kHmiDriveLostMcbTitle);
  } else {
    view->fill_drive_blocked(panel, rammp::kHmiLinkRefusedTitle, rammp::kHmiMcbRefusedTitle);
  }
  shown(true);
}

void hmi::ui::RefusalView::bind_refused_panel(lv_obj_t *panel) {
  keep_overlay_fill(panel);
  if (panel == nullptr) {
    return;
  }
  lv_subject_add_observer_obj(&refused_, refused_observer, panel, this);
  bind_to_cause(panel, refused_observer, this);
}

// DriveScreen and SeatScreen. No push to wait for here: entry already required a live
// link and an OK state, so anything else means it was lost mid-drive. The banner stays up for as
// long as that lasts rather than timing out, and clears by itself when the link and state recover.
// A state neither board knows counts as not OK (mcb_ready compares against OK), so it raises the
// banner rather than silently hiding it.
void hmi::ui::RefusalView::lost_observer(lv_observer_t *observer, lv_subject_t *) {
  auto *view = static_cast<RefusalView *>(lv_observer_get_user_data(observer));
  lv_obj_t *panel = lv_observer_get_target_obj(observer);
  // The e-stop before a refused exit: it is the reason the chair is stopping.
  if (lv_subject_get_int(view->config_.estop) != static_cast<int32_t>(EStopCause::NONE)) {
    view->fill_lost(panel);
    view->show(panel, true);
    return;
  }
  // A MIB mode is not a fault: say which, for the moment before Locked takes over.
  if (view->fill_mib_mode(panel)) {
    view->show(panel, true);
    return;
  }
  // A refused exit: the MIB is still driving, so the screen stays and says why.
  if (view->refused() == Refused::EXIT && lv_screen_active() == ui_DriveScreen) {
    view->fill_mib_reason(panel, rammp::kHmiExitRefusedTitle, rammp::kHmiExitRefusedText,
                          rammp::kHmiExitRefusedFooter);
    view->show(panel, true);
    return;
  }
  if (view->config_.mcb_ready()) {
    view->show(panel, false);
    return;
  }
  view->fill_lost(panel);
  view->show(panel, true);
}

void hmi::ui::RefusalView::bind_lost_panel(lv_obj_t *panel) {
  keep_overlay_fill(panel);
  if (panel == nullptr) {
    return;
  }
  // Also on the refusal subject: a refused exit is raised with the link and state
  // unchanged, so nothing else would bring this panel back.
  lv_subject_add_observer_obj(&refused_, lost_observer, panel, this);
  bind_to_cause(panel, lost_observer, this);
}

void hmi::ui::RefusalView::clear() {
  lv_timer_pause(timer_);
  lv_subject_set_int(&refused_, static_cast<int32_t>(Refused::NONE));
}

void hmi::ui::RefusalView::timer_cb(lv_timer_t *timer) {
  static_cast<RefusalView *>(lv_timer_get_user_data(timer))->clear();
}

// The timer is shared and a refused exit stays up for less time than a refused entry, so the
// period is set on every raise, not once.
void hmi::ui::RefusalView::raise_banner(Refused which, uint32_t show_ms) {
  lv_subject_set_int(&refused_, static_cast<int32_t>(which));
  lv_timer_set_period(timer_, show_ms);
  lv_timer_reset(timer_);
  lv_timer_resume(timer_);
}

void hmi::ui::RefusalView::poll() {
  // Holding the stick forward (or the button, per "Start driving") on the Locked
  // screen is the unlock gesture, so a hold there with the MCB not ready is a
  // refused attempt to drive. A hold, not a press: under HOLD_GRACE_MS the button
  // is a tap, which only selects, and the stick a flick, which only moves focus.
  // Once per press, timed here rather than read off the armed flags, which the
  // gestures own and which cannot tell a fresh press from a held one.
  const int64_t now = config_.now_us();
  if (!config_.start_held()) {
    pressed_at_us_ = 0;
    refused_this_press_ = false;
  } else if (pressed_at_us_ == 0) {
    pressed_at_us_ = now;
  }
  const bool pushed = pressed_at_us_ != 0 && !refused_this_press_ &&
                      now - pressed_at_us_ >= static_cast<int64_t>(HOLD_GRACE_MS) * 1000;

  const bool attempt = lv_screen_active() == ui_LockedScreen && !config_.menu_open() &&
                       lv_subject_get_int(config_.shared->locked) != 0;
  const Refused page = attempt ? Refused::DRIVE : Refused::NONE;
  const Refused refused = this->refused();
  if (pushed && page != Refused::NONE && !config_.mcb_ready()) {
    // Through the helper, so this always gets its own dwell back after a refusal
    // that asked for a shorter one.
    refused_this_press_ = true;
    raise_banner(page);
    // Distinct from the STRONG_CLICK a completed hold gives, so a refusal can
    // be felt as well as read.
    config_.refuse();
  } else if ((refused == Refused::DRIVE && (refused != page || config_.mcb_ready())) ||
             ((refused == Refused::SEAT || refused == Refused::DRIVE_LOST ||
               refused == Refused::DRIVE_MENU) &&
              config_.mcb_ready())) {
    // A refused drive is tied to the push on the Locked screen, so it goes
    // with it. A refused seat comes from the menu -- no push to hold it up --
    // so it stays its window (timer_) unless the cause clears.
    // Clear rather than merely hide, so a cause that clears and then recurs
    // inside the window does not bring the panel back without a new push.
    clear();
  }
}
