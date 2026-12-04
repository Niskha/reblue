/**
 * @file    engine/menus/boot_to_save.h
 * @brief   Straight into a save at boot: the title's own way through Load, walked for the player.
 *
 * @license   BSD 3-Clause License
 *            See LICENSE file in the project root for full license text.
 *
 * The decisions alone, free of the engine, so they test natively (tests/reblue-web in the re:Blue Web
 * repository); title_menu.cpp reads the title's screen and makes the presses.
 */
#pragma once

namespace bd::engine::boot {

// The homepage's START with a save (bd.boot_slot) walks the way a player would: past "press START",
// onto Load, the slot's row, confirm it, then Yes on "load this data?". The Load screen is the
// original game's, so the walk presses its keys rather than calling it: what loads is exactly what
// the player's own presses would load. The row is set on the Load list itself (its cursor starts on a
// row the saves decide, not the first), and confirmed with a press. Each step waits for the screen it
// is meant for, and the walk gives up (the player carries on by hand) if a screen doesn't come.
enum class Screen {
  PressStart,  // the title before its menu
  Menu,        // the title's rows
  Load,        // the title's child screen: Load, after the Load row
  Other,       // anything else (disc settings, the voice pick, an update prompt)
};

enum class Press {
  None,
  Confirm,  // A
  SelectRow,  // put the Load list's cursor on the slot's row (Walk::Slot() - 1)
  LoadRow,  // put the title's cursor on Load (row 0), then A
};

class Walk {
 public:
  // Rows are 1-based, as the homepage and the Load screen number them; out of range is no walk.
  static constexpr int kMaxSlot = 30;
  // Seconds: between "press START" presses; after the menu shows before choosing Load; after the
  // Load screen shows before choosing the row (its rows slide in); before confirming the row; before
  // Yes; and the most the whole walk may take.
  static constexpr double kPressStartEvery = 0.5;
  static constexpr double kMenuSettle = 0.3;
  static constexpr double kLoadSettle = 1.0;
  static constexpr double kConfirmAfter = 0.4;
  static constexpr double kYesAfter = 0.8;
  static constexpr double kGiveUpAfter = 30.0;

  explicit Walk(int slot) : slot_(slot), step_((slot >= 1 && slot <= kMaxSlot) ? Step::PressStart : Step::Done) {}

  // What to press now, for the title on screen at now (seconds, steady). hasSaves: the title found
  // save data (else it has no Load row).
  Press Next(Screen screen, bool hasSaves, double now) {
    if (step_ == Step::Done)
      return Press::None;
    if (!started_) {
      started_ = true;
      begun_ = now;
      since_ = now;
    }
    if (now - begun_ > kGiveUpAfter)
      return Stop();
    switch (step_) {
      case Step::PressStart:
        if (screen == Screen::Menu)
          return Advance(Step::ChooseLoad, now);
        if (screen == Screen::PressStart && now - since_ >= kPressStartEvery) {
          since_ = now;
          return Press::Confirm;
        }
        return Press::None;
      case Step::ChooseLoad:
        if (!hasSaves)
          return Stop();
        if (screen != Screen::Menu)
          return Press::None;
        if (now - since_ < kMenuSettle)
          return Press::None;
        Advance(Step::WaitLoad, now);
        return Press::LoadRow;
      case Step::WaitLoad:
        if (screen == Screen::Load)
          return Advance(Step::Rows, now);
        return Press::None;
      case Step::Rows:
        if (screen != Screen::Load)
          return Stop();  // backed out, or something else came up
        if (now - since_ < kLoadSettle)
          return Press::None;
        Advance(Step::ConfirmRow, now);
        return Press::SelectRow;
      case Step::ConfirmRow:
        if (screen != Screen::Load)
          return Stop();
        if (now - since_ < kConfirmAfter)
          return Press::None;
        Advance(Step::Yes, now);
        return Press::Confirm;
      case Step::Yes:
        if (now - since_ < kYesAfter)
          return Press::None;
        Stop();
        return Press::Confirm;
      case Step::Done:
        break;
    }
    return Press::None;
  }

  bool Done() const { return step_ == Step::Done; }
  int Slot() const { return slot_; }

 private:
  enum class Step { PressStart, ChooseLoad, WaitLoad, Rows, ConfirmRow, Yes, Done };

  Press Advance(Step step, double now) {
    step_ = step;
    since_ = now;
    return Press::None;
  }
  Press Stop() {
    step_ = Step::Done;
    return Press::None;
  }

  int slot_;
  Step step_;
  bool started_ = false;
  double begun_ = 0;
  double since_ = 0;
};

}  // namespace bd::engine::boot
